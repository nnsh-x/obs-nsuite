// Spout Capture: an input source showing the video of a Spout sender.
// User guide: docs/spout.md. Development notes: docs/dev/spout.md.
//
// Spout (https://spout.zeal.co) shares video between processes as D3D11
// shared textures. A sender publishes, under its name in shared memory, the
// legacy shared handle of its texture, the size and the format
// (spout-sdk.hpp). Receivers open that handle on their own device and copy
// from the texture while holding the sender's access lock.
//
// Terms:
//   target sender   The sender this source wants: the one named in the
//                   settings, or, with no name set, Spout's active sender.
//                   Following the active sender sticks to the sender found
//                   until it stops (as the SDK's receivers do), so a newly
//                   started sender does not take over the source. The mode
//                   belongs to the connection: switching the setting between
//                   a name and "active" while the same sender stays connected
//                   switches the mode of that connection (named A -> active
//                   while A is active: stays on A until A stops; active A ->
//                   named A -> active: takes the active sender at that time).
//   connection      The target sender's texture opened from its share handle
//                   (`shared`), our copy of it (`copy`), and its sync objects.
//                   It belongs to one (name, share handle): a sender that
//                   changes size or format publishes a new handle, and the
//                   source reconnects.
//
// Per video tick, on the video thread, only while the source is showing (a
// hidden source does no work and keeps its connection as it is):
//   1. Find the target sender's info. None: disconnect and draw nothing.
//      Lock busy (another process is updating it, maybe about to replace the
//      texture): keep everything as it is, size and last frame included, and
//      copy nothing this tick.
//   2. New (name, handle): disconnect, then open the handle with libobs
//      (gs_texture_open_shared), get the sender's access lock (the texture's
//      keyed mutex, or the named mutex; without either there is no safe way
//      to read, so that is a failed connection) and only then create `copy`
//      in the generalized format (gs_generalize_format: *_UNORM -> typeless,
//      so 8-bit textures can be sampled through an sRGB view). After a
//      failure the same pair is retried with growing pauses (spout-retry.hpp),
//      entering the graphics context only for the attempts themselves; the
//      pair counts as recovered only once a frame was copied through it.
//   3. If the access lock is free, copy `shared` to `copy` if the sender has
//      a new frame (or nothing was copied yet), then flush so the copy is
//      submitted before the sender may write again. Lock busy: keep the last
//      frame and try again next tick. Keyed mutex lost: reconnect, as a
//      failure of the pair.
// Rendering only draws `copy`.
//
// Why the tick and not the render: OBS skips the render of a 0x0 source in a
// scene item that renders through a texture (crop, scale filter, blending
// other than the default; obs-scene.c), so a source that is not connected yet
// would never get to connect there.
// Why nothing waits: all of this runs on the video thread, and every wait
// delays all of OBS's video. The SDK's locks wait up to 67 ms, more than a
// frame; spout-sdk.hpp does the same locking without waiting.
// History: receiving ran in the first render after a tick, through the SDK's
// waiting locks, and a failed (name, handle) was never retried. Later: a busy
// info lookup still copied frames; a missing named mutex counted as locked;
// a successful open cleared the pair's failures even if the lock was lost
// again right after, so the pause never grew.
//
// Why not the SDK's spoutDX receiver: it sleeps 67 ms in ReleaseReceiver(),
// which runs whenever the sender changes size or stops. On the OBS graphics
// thread that would freeze all of OBS's video each time. libobs also already
// opens shared handles (and reopens them after a device loss), which game
// capture relies on.
//
// Colors: Spout textures hold display (sRGB-encoded) values, also in float
// formats. 8-bit textures are sampled through their sRGB view; other formats
// are decoded in the shader (DrawSrgbDecompress). Both draw with sRGB
// framebuffer writes enabled, like OBS's game capture. Alpha is straight by
// default; the "premultiplied" setting changes the blend for senders that
// premultiply.

#include "spout-capture.hpp"
#include "spout-retry.hpp"
#include "spout-sdk.hpp"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <atomic>
#include <mutex>
#include <string>

namespace nsuite::spout {
namespace {

constexpr const char *kSender = "sender"; // "" = follow the active sender
constexpr const char *kPremultiplied = "premultiplied";
constexpr const char *kRefresh = "refresh";
constexpr const char *kStatus = "status";

// Formats this source draws. 8-bit ones are sampled through an sRGB view.
bool is_8bit(gs_color_format f)
{
	return f == GS_BGRA || f == GS_BGRX || f == GS_RGBA;
}

const char *format_name(gs_color_format f)
{
	switch (gs_generalize_format(f)) {
	case GS_BGRA:
		return "BGRA8";
	case GS_BGRX:
		return "BGRX8";
	case GS_RGBA:
		return "RGBA8";
	case GS_R10G10B10A2:
		return "RGB10A2";
	case GS_RGBA16:
		return "RGBA16";
	case GS_RGBA16F:
		return "RGBA16F";
	case GS_RGBA32F:
		return "RGBA32F";
	default:
		return nullptr; // not supported
	}
}

struct Capture {
	obs_source_t *source = nullptr;

	// Settings: written by update, read on the graphics thread.
	std::mutex settings_mutex;
	std::string sender_setting;
	std::atomic<bool> premultiplied{false};

	// Set by the Refresh button, consumed by the next tick.
	std::atomic<bool> retry_requested{false};

	// Video thread (tick) only. `shared`, `copy` and `have_frame` change only
	// inside the graphics context, so render (also inside it) sees them
	// consistent.
	SenderSync sync;
	RetryPolicy retry;
	std::string connected_name; // empty when not connected
	uint32_t connected_handle = 0;
	bool connected_follows_active = false;
	gs_texture_t *shared = nullptr;
	gs_texture_t *copy = nullptr;
	bool have_frame = false;

	// Any thread.
	std::atomic<uint32_t> width{0};
	std::atomic<uint32_t> height{0};
	std::mutex status_mutex;
	std::string status;
};

const char *T(const char *key)
{
	return obs_module_text(key);
}

void set_status(Capture *c, std::string status)
{
	std::lock_guard<std::mutex> lock(c->status_mutex);
	c->status = std::move(status);
}

std::string get_status(Capture *c)
{
	std::lock_guard<std::mutex> lock(c->status_mutex);
	return c->status;
}

// Enters the graphics context itself (nesting is allowed) and only when there
// is something to release, so an idle source does not take the lock.
void disconnect(Capture *c)
{
	if (!c->shared && !c->copy && c->connected_name.empty())
		return;
	if (!c->connected_name.empty())
		obs_log(LOG_INFO, "%s: disconnected from Spout sender '%s'", obs_source_get_name(c->source),
			c->connected_name.c_str());
	c->sync.close();
	obs_enter_graphics();
	gs_texture_destroy(c->copy);
	gs_texture_destroy(c->shared);
	c->copy = nullptr;
	c->shared = nullptr;
	c->have_frame = false;
	obs_leave_graphics();
	c->connected_name.clear();
	c->connected_handle = 0;
	c->connected_follows_active = false;
	c->width = 0;
	c->height = 0;
}

// In the graphics context. Order: open the texture, check its format, get the
// access lock, then allocate `copy` (the large part, up to ~127 MiB for 4K
// RGBA32F), so a connection that cannot work allocates nothing on each retry.
// On failure sets the status and `why` (for the log; the caller logs only the
// first failure of a (name, handle), see step 2).
bool connect(Capture *c, const std::string &name, uint32_t handle, bool follows_active, std::string &why)
{
	const char *self = obs_source_get_name(c->source);
	gs_texture_t *shared = gs_texture_open_shared(handle);
	if (!shared) {
		why = "cannot open the texture of Spout sender '" + name + "'";
		set_status(c, std::string(T("Status.OpenFailed")) + " " + name);
		return false;
	}

	const gs_color_format format = gs_texture_get_color_format(shared);
	const char *fname = format_name(format);
	if (!fname) {
		why = "Spout sender '" + name + "' uses unsupported texture format " +
		      std::to_string(static_cast<int>(format)) + " (libobs)";
		set_status(c, std::string(T("Status.UnsupportedFormat")) + " " + name);
		gs_texture_destroy(shared);
		return false;
	}

	if (!c->sync.open(name, gs_texture_get_obj(shared))) {
		why = "cannot open the texture access lock of Spout sender '" + name + "'";
		set_status(c, std::string(T("Status.OpenFailed")) + " " + name);
		gs_texture_destroy(shared);
		return false;
	}

	const uint32_t w = gs_texture_get_width(shared);
	const uint32_t h = gs_texture_get_height(shared);
	gs_texture_t *copy = gs_texture_create(w, h, gs_generalize_format(format), 1, nullptr, 0);
	if (!copy) {
		why = "cannot create a " + std::to_string(w) + "x" + std::to_string(h) + " " + fname +
		      " texture for Spout sender '" + name + "'";
		set_status(c, std::string(T("Status.OpenFailed")) + " " + name);
		c->sync.close();
		gs_texture_destroy(shared);
		return false;
	}

	c->shared = shared;
	c->copy = copy;
	c->connected_name = name;
	c->connected_handle = handle;
	c->connected_follows_active = follows_active;
	c->have_frame = false;
	c->width = w;
	c->height = h;
	obs_log(LOG_INFO, "%s: connected to Spout sender '%s' (%ux%u %s)", self, name.c_str(), w, h, fname);
	set_status(c, std::string(T("Status.Connected")) + " " + name + " (" + std::to_string(w) + "x" +
			      std::to_string(h) + " " + fname + ")");
	return true;
}

// Step 3, if connected. A lost keyed mutex drops the connection and counts as
// a failure of its (name, handle), so reconnecting follows the retry pauses.
void copy_frame(Capture *c)
{
	if (!c->shared)
		return;
	obs_enter_graphics();
	void *texture = gs_texture_get_obj(c->shared);
	const SenderSync::Access access = c->sync.try_lock(texture);
	if (access == SenderSync::Access::Locked) {
		const bool fresh = c->sync.new_frame();
		if (fresh || !c->have_frame) {
			gs_copy_texture(c->copy, c->shared);
			gs_flush();
			if (!c->have_frame)
				c->retry.succeeded(); // the pair works (spout-retry.hpp)
			c->have_frame = true;
		}
		c->sync.unlock();
	}
	obs_leave_graphics();

	if (access == SenderSync::Access::Lost) {
		const std::string name = c->connected_name;
		const uint32_t handle = c->connected_handle;
		disconnect(c);
		if (c->retry.failed(name, handle, os_gettime_ns()))
			obs_log(LOG_WARNING, "%s: lost access to the texture of Spout sender '%s'; reconnecting",
				obs_source_get_name(c->source), name.c_str());
		set_status(c, std::string(T("Status.Lost")) + " " + name);
	}
}

// Steps 1-3. Called from video_tick, outside the graphics context.
void receive(Capture *c)
{
	std::string target;
	{
		std::lock_guard<std::mutex> lock(c->settings_mutex);
		target = c->sender_setting;
	}
	const bool follow_active = target.empty();
	if (follow_active && !(c->connected_follows_active && !c->connected_name.empty())) {
		switch (active_sender(target)) {
		case Lookup::Busy:
			return; // keep the connection and its last frame (step 1)
		case Lookup::Missing:
			disconnect(c);
			set_status(c, T("Status.NoSender"));
			return;
		case Lookup::Found:
			break;
		}
	} else if (follow_active) {
		target = c->connected_name; // stick to the sender found
	}

	uint32_t handle = 0;
	switch (sender_handle(target, handle)) {
	case Lookup::Busy:
		return; // keep the connection and its last frame (step 1)
	case Lookup::Missing:
		disconnect(c);
		set_status(c, std::string(T("Status.Waiting")) + " " + target);
		return;
	case Lookup::Found:
		break;
	}
	if (handle == 0) {
		disconnect(c);
		set_status(c, std::string(T("Status.CpuSharing")) + " " + target);
		return;
	}

	if (target == c->connected_name && handle == c->connected_handle) {
		// Same connection; the setting may have switched between a name and
		// "active" (see "target sender").
		c->connected_follows_active = follow_active;
	} else {
		disconnect(c);
		std::string why;
		// The graphics context only for an actual attempt, not for every
		// tick of a retry pause.
		const Attempt attempt = try_connect(c->retry, target, handle, os_gettime_ns(), [&] {
			obs_enter_graphics();
			const bool ok = connect(c, target, handle, follow_active, why);
			obs_leave_graphics();
			return ok;
		});
		if (attempt == Attempt::FailedFirst)
			obs_log(LOG_WARNING, "%s: %s (handle 0x%x); retrying with pauses",
				obs_source_get_name(c->source), why.c_str(), handle);
		if (attempt != Attempt::Connected)
			return;
	}
	copy_frame(c);
}

void draw(Capture *c)
{
	gs_texture_t *tex = c->copy;
	const bool srgb_view = is_8bit(gs_texture_get_color_format(tex));
	const char *tech = srgb_view ? "Draw" : "DrawSrgbDecompress";
	float multiplier = 1.0f;
	if (gs_get_color_space() == GS_CS_709_SCRGB) {
		tech = srgb_view ? "DrawMultiply" : "DrawSrgbDecompressMultiply";
		multiplier = obs_get_video_sdr_white_level() / 80.0f;
	}

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
	gs_eparam_t *mult = gs_effect_get_param_by_name(effect, "multiplier");

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function_separate(c->premultiplied ? GS_BLEND_ONE : GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA,
				   GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(effect, tech)) {
		// Set every draw: gs_technique_end clears effect parameters.
		if (srgb_view)
			gs_effect_set_texture_srgb(image, tex);
		else
			gs_effect_set_texture(image, tex);
		gs_effect_set_float(mult, multiplier);
		gs_draw_sprite(tex, 0, 0, 0);
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

// ---- obs_source_info callbacks ---------------------------------------------

const char *capture_get_name(void *)
{
	return T("SpoutCapture");
}

void capture_update(void *data, obs_data_t *settings)
{
	Capture *c = static_cast<Capture *>(data);
	{
		std::lock_guard<std::mutex> lock(c->settings_mutex);
		c->sender_setting = obs_data_get_string(settings, kSender);
	}
	c->premultiplied = obs_data_get_bool(settings, kPremultiplied);
}

void *capture_create(obs_data_t *settings, obs_source_t *source)
{
	Capture *c = new Capture;
	c->source = source;
	c->status = T("Status.NoSender");
	capture_update(c, settings);
	return c;
}

void capture_destroy(void *data)
{
	Capture *c = static_cast<Capture *>(data);
	obs_enter_graphics();
	disconnect(c);
	obs_leave_graphics();
	delete c;
}

void capture_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, kSender, "");
	obs_data_set_default_bool(settings, kPremultiplied, false);
}

// Running senders, plus the selected one if it is not running, so the
// setting is not lost by opening the properties.
void fill_sender_list(obs_property_t *list, const std::string &selected)
{
	obs_property_list_clear(list);
	obs_property_list_add_string(list, T("Sender.Active"), "");
	bool found = selected.empty();
	for (const std::string &name : sender_names()) {
		obs_property_list_add_string(list, name.c_str(), name.c_str());
		found = found || name == selected;
	}
	if (!found) {
		const std::string label = selected + " " + T("Sender.NotRunning");
		obs_property_list_add_string(list, label.c_str(), selected.c_str());
	}
}

std::string selected_sender(Capture *c)
{
	if (!c)
		return {};
	std::lock_guard<std::mutex> lock(c->settings_mutex);
	return c->sender_setting;
}

bool refresh_clicked(obs_properties_t *props, obs_property_t *, void *data)
{
	Capture *c = static_cast<Capture *>(data);
	fill_sender_list(obs_properties_get(props, kSender), selected_sender(c));
	if (c) {
		// Ends a retry pause; the next tick tries (spout-retry.hpp).
		c->retry_requested = true;
		obs_property_set_description(obs_properties_get(props, kStatus), get_status(c).c_str());
	}
	return true;
}

obs_properties_t *capture_properties(void *data)
{
	Capture *c = static_cast<Capture *>(data);
	obs_properties_t *props = obs_properties_create();

	obs_property_t *p =
		obs_properties_add_list(props, kSender, T("Sender"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_set_long_description(p, T("Sender.Description"));
	fill_sender_list(p, selected_sender(c));
	obs_properties_add_button(props, kRefresh, T("Refresh"), refresh_clicked);

	p = obs_properties_add_bool(props, kPremultiplied, T("Premultiplied"));
	obs_property_set_long_description(p, T("Premultiplied.Description"));

	obs_properties_add_text(props, kStatus, c ? get_status(c).c_str() : "", OBS_TEXT_INFO);
	return props;
}

void capture_tick(void *data, float)
{
	Capture *c = static_cast<Capture *>(data);
	if (c->retry_requested.exchange(false))
		c->retry.retry_now();
	if (obs_source_showing(c->source))
		receive(c);
}

void capture_render(void *data, gs_effect_t *)
{
	Capture *c = static_cast<Capture *>(data);
	if (c->copy && c->have_frame)
		draw(c);
}

uint32_t capture_width(void *data)
{
	return static_cast<Capture *>(data)->width;
}

uint32_t capture_height(void *data)
{
	return static_cast<Capture *>(data)->height;
}

} // namespace

void register_source()
{
	struct obs_source_info info = {};
	info.id = "nsuite_spout_capture";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_GAME_CAPTURE;
	info.get_name = capture_get_name;
	info.create = capture_create;
	info.destroy = capture_destroy;
	info.update = capture_update;
	info.get_defaults = capture_defaults;
	info.get_properties = capture_properties;
	info.video_tick = capture_tick;
	info.video_render = capture_render;
	info.get_width = capture_width;
	info.get_height = capture_height;
	obs_register_source(&info);
}

} // namespace nsuite::spout
