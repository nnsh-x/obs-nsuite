// GPU test for Spout Capture (src/inputs/spout/spout-capture.cpp).
//
// Boots libobs headless with the D3D11 renderer and loads the built plugin.
// The test itself acts as a Spout sender through the real Spout2 SDK: it
// creates shared textures with libobs, registers them with spoutSenderNames
// and writes them under the SDK's access lock, as a sender application does.
// The plugin's source then receives them in the same process (Spout's named
// objects and shared handles work the same within one process), and the
// rendered output is compared with what was sent. One case starts a sender
// in another process (spout-test-sender.cpp, own D3D11 device) instead.
//
// Side effect: the test registers senders named "nsuite-test-<pid>-..." in
// the session's Spout sender list and changes the active sender while it
// runs; it restores the previous active sender at the end.
//
// Run via tests/run-gpu-test.bat.
// Usage: spout-gpu-test <plugin.dll> <plugin data dir> <spout-test-sender.exe>

#include "obs-harness.hpp"
#include "spout-pattern.hpp"

#include <obs.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <SpoutFrameCount.h>
#include <SpoutSenderNames.h>
#include <d3d11.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace nsuite::test;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                                 \
	do {                                                             \
		if (!(cond)) {                                           \
			std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			std::printf(__VA_ARGS__);                        \
			std::printf("\n");                               \
			++failures;                                      \
		}                                                        \
	} while (0)

constexpr const char *kSourceId = "nsuite_spout_capture";

struct Image {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba; // straight from the render target, RGBA order
	const uint8_t *px(int x, int y) const { return &rgba[(static_cast<size_t>(y) * width + x) * 4]; }
};

std::string sender_name(const char *suffix)
{
	return "nsuite-test-" + std::to_string(GetCurrentProcessId()) + "-" + suffix;
}

// Opaque random RGBA pixels.
std::vector<uint8_t> random_rgba(int w, int h, uint32_t seed)
{
	std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
	std::mt19937 rng(seed);
	for (size_t i = 0; i < px.size(); i += 4) {
		px[i] = static_cast<uint8_t>(rng());
		px[i + 1] = static_cast<uint8_t>(rng());
		px[i + 2] = static_cast<uint8_t>(rng());
		px[i + 3] = 255;
	}
	return px;
}

std::vector<uint8_t> swap_rb(std::vector<uint8_t> px)
{
	for (size_t i = 0; i < px.size(); i += 4)
		std::swap(px[i], px[i + 2]);
	return px;
}

uint16_t to_half(float f)
{
	uint32_t x;
	std::memcpy(&x, &f, sizeof(x));
	const uint32_t sign = (x >> 16) & 0x8000;
	const int exp = static_cast<int>((x >> 23) & 0xff) - 127 + 15;
	uint32_t mant = x & 0x7fffff;
	if (exp <= 0) {
		if (exp < -10)
			return static_cast<uint16_t>(sign);
		mant |= 0x800000;
		return static_cast<uint16_t>(sign | (mant >> (14 - exp)));
	}
	if (exp >= 31)
		return static_cast<uint16_t>(sign | 0x7c00);
	// Rounding may carry into the exponent, which is the correct result.
	return static_cast<uint16_t>(sign | ((static_cast<uint32_t>(exp) << 10) + ((mant + 0x1000) >> 13)));
}

double srgb_to_linear(double v)
{
	return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double linear_to_srgb(double v)
{
	return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
}

// A Spout sender, implemented like a sender application on the SDK.
class TestSender {
public:
	explicit TestSender(std::string name, uint32_t flags = GS_SHARED_TEX) : name_(std::move(name)), flags_(flags) {}
	~TestSender() { stop(); }

	// Creates a new shared texture (a new share handle) holding `data` and
	// publishes it: registers the sender the first time, updates its info
	// after that (what a sender does when its size or format changes).
	bool publish(uint32_t w, uint32_t h, gs_color_format format, const void *data)
	{
		obs_enter_graphics();
		gs_texture_t *old = tex_;
		const uint8_t *planes[1] = {static_cast<const uint8_t *>(data)};
		tex_ = gs_texture_create(w, h, format, 1, planes, flags_);
		uint32_t handle = 0;
		DWORD dxgi = 0;
		if (tex_) {
			handle = gs_texture_get_shared_handle(tex_);
			D3D11_TEXTURE2D_DESC desc = {};
			static_cast<ID3D11Texture2D *>(gs_texture_get_obj(tex_))->GetDesc(&desc);
			dxgi = desc.Format;
			// libobs acquires key 0 of a keyed-mutex texture it creates;
			// hand it over so receivers can take it.
			if (flags_ & GS_SHARED_KM_TEX)
				gs_texture_release_sync(tex_, 0);
		}
		obs_leave_graphics();
		if (!tex_) {
			std::printf("FAIL: cannot create shared texture for %s\n", name_.c_str());
			++failures;
			tex_ = old;
			return false;
		}
		const bool ok = publish_info(w, h, handle, dxgi);
		if (old) {
			obs_enter_graphics();
			gs_texture_destroy(old);
			obs_leave_graphics();
		}
		return ok;
	}

	// Publishes arbitrary info (e.g. a handle that cannot be opened).
	bool publish_info(uint32_t w, uint32_t h, uint32_t handle, uint32_t dxgi_format)
	{
		HANDLE hnd = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle));
		if (!registered_) {
			char buf[256] = {};
			std::snprintf(buf, sizeof(buf), "%s", name_.c_str());
			if (!names_.CreateSender(buf, w, h, hnd, dxgi_format) || name_ != buf) {
				std::printf("FAIL: cannot register sender %s\n", name_.c_str());
				++failures;
				return false;
			}
			frame_.CreateAccessMutex(name_.c_str());
			frame_.EnableFrameCount(name_.c_str());
			registered_ = true;
			return true;
		}
		return names_.UpdateSender(name_.c_str(), w, h, hnd, dxgi_format);
	}

	// Writes a new frame into the current texture under the access lock.
	void write(uint32_t w, uint32_t h, gs_color_format format, const void *data)
	{
		obs_enter_graphics();
		const uint8_t *planes[1] = {static_cast<const uint8_t *>(data)};
		gs_texture_t *src = gs_texture_create(w, h, format, 1, planes, 0);
		ID3D11Texture2D *obj = static_cast<ID3D11Texture2D *>(gs_texture_get_obj(tex_));
		if (frame_.CheckTextureAccess(obj)) {
			gs_copy_texture(tex_, src);
			gs_flush();
			frame_.AllowTextureAccess(obj);
			frame_.SetNewFrame();
		} else {
			std::printf("FAIL: sender %s could not lock its texture\n", name_.c_str());
			++failures;
		}
		gs_texture_destroy(src);
		obs_leave_graphics();
	}

	void stop()
	{
		if (registered_) {
			names_.ReleaseSenderName(name_.c_str());
			frame_.CleanupFrameCount();
			registered_ = false;
		}
		if (tex_) {
			obs_enter_graphics();
			gs_texture_destroy(tex_);
			obs_leave_graphics();
			tex_ = nullptr;
		}
	}

	const std::string &name() const { return name_; }
	void make_active() { names_.SetActiveSender(name_.c_str()); }

	// Takes the texture access lock and keeps it until release_texture_lock(),
	// as a sender that is slow to finish a frame would. On this thread, so
	// the source (video thread) sees it taken.
	void hold_texture_lock()
	{
		if (flags_ & GS_SHARED_KM_TEX) {
			obs_enter_graphics();
			gs_texture_acquire_sync(tex_, 0, INFINITE);
			obs_leave_graphics();
			return;
		}
		access_ = OpenMutexA(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (name_ + "_SpoutAccessMutex").c_str());
		if (access_)
			WaitForSingleObject(access_, INFINITE);
		else
			CHECK(false, "cannot open the access mutex of %s", name_.c_str());
	}

	void release_texture_lock()
	{
		if (flags_ & GS_SHARED_KM_TEX) {
			obs_enter_graphics();
			gs_texture_release_sync(tex_, 0);
			obs_leave_graphics();
		} else if (access_) {
			ReleaseMutex(access_);
			CloseHandle(access_);
			access_ = nullptr;
		}
	}

private:
	std::string name_;
	uint32_t flags_;
	spoutSenderNames names_;
	spoutFrameCount frame_;
	gs_texture_t *tex_ = nullptr;
	bool registered_ = false;
	HANDLE access_ = nullptr;
};

// The source receives only while it is showing (in a view, e.g. an output
// channel). `shown`: count the test as a view, as a projector would.
obs_source_t *make_source(const std::string &sender, bool premultiplied = false, bool shown = true)
{
	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "sender", sender.c_str());
	obs_data_set_bool(settings, "premultiplied", premultiplied);
	obs_source_t *src = obs_source_create_private(kSourceId, "spout", settings);
	obs_data_release(settings);
	if (shown)
		obs_source_inc_showing(src);
	return src;
}

void release_source(obs_source_t *src)
{
	obs_source_dec_showing(src);
	obs_source_release(src);
}

void set_sender(obs_source_t *src, const std::string &sender)
{
	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "sender", sender.c_str());
	obs_source_update(src, settings);
	obs_data_release(settings);
}

// Renders `src` into a w x h target cleared to transparent and reads it back.
Image read_render(obs_source_t *src, uint32_t w, uint32_t h)
{
	Image out;
	out.width = static_cast<int>(w);
	out.height = static_cast<int>(h);
	out.rgba.assign(static_cast<size_t>(w) * h * 4, 0);

	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (gs_texrender_begin(tr, w, h)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		obs_source_video_render(src);
		gs_texrender_end(tr);
	}
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
	gs_stage_texture(stage, gs_texrender_get_texture(tr));
	uint8_t *mapped = nullptr;
	uint32_t linesize = 0;
	if (gs_stagesurface_map(stage, &mapped, &linesize)) {
		for (uint32_t y = 0; y < h; ++y)
			std::memcpy(&out.rgba[static_cast<size_t>(y) * w * 4],
				    mapped + static_cast<size_t>(y) * linesize, static_cast<size_t>(w) * 4);
		gs_stagesurface_unmap(stage);
	} else {
		std::printf("FAIL: could not map staging surface\n");
		++failures;
	}
	gs_stagesurface_destroy(stage);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

// Renders the source at its current size. Empty image if the size is 0.
Image render_once(obs_source_t *src)
{
	const uint32_t w = obs_source_get_width(src);
	const uint32_t h = obs_source_get_height(src);
	if (w == 0 || h == 0)
		return {};
	return read_render(src, w, h);
}

void wait_ticks(int ms = 200)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Lets several video ticks pass (the source receives in its tick), then
// renders.
Image capture(obs_source_t *src)
{
	wait_ticks();
	return render_once(src);
}

// Max channel difference between `img` and RGBA `expected` of size w x h.
int max_diff(const Image &img, int w, int h, const std::vector<uint8_t> &expected)
{
	if (img.width != w || img.height != h)
		return 256;
	int worst = 0;
	for (size_t i = 0; i < expected.size(); ++i)
		worst = std::max(worst, std::abs(static_cast<int>(img.rgba[i]) - static_cast<int>(expected[i])));
	return worst;
}

void expect_image(const char *name, const Image &img, int w, int h, const std::vector<uint8_t> &expected, int tolerance)
{
	const int d = max_diff(img, w, h, expected);
	CHECK(d <= tolerance, "%s: got %dx%d, max channel diff %d (allowed %d) vs %dx%d sent", name, img.width,
	      img.height, d, tolerance, w, h);
}

void expect_empty(const char *name, obs_source_t *src)
{
	const Image img = capture(src);
	CHECK(img.width == 0 && img.height == 0, "%s: expected no output, got %dx%d", name, img.width, img.height);
}

// ---- tests -----------------------------------------------------------------

// 8-bit formats arrive unchanged (sRGB view decode + sRGB write round-trips).
void test_8bit(const char *name, gs_color_format format, bool bgra_order, uint32_t flags = GS_SHARED_TEX)
{
	const int w = 67, h = 41; // odd sizes
	const std::vector<uint8_t> rgba = random_rgba(w, h, 7);
	const std::vector<uint8_t> sent = bgra_order ? swap_rb(rgba) : rgba;
	TestSender sender(sender_name(name), flags);
	if (!sender.publish(w, h, format, sent.data()))
		return;
	obs_source_t *src = make_source(sender.name());
	expect_image(name, capture(src), w, h, rgba, 0);
	release_source(src);
}

// Float formats carry sRGB-encoded values like the 8-bit ones.
void test_float(const char *name, gs_color_format format)
{
	const int w = 40, h = 24;
	const std::vector<uint8_t> rgba = random_rgba(w, h, 11);
	std::vector<float> f32(rgba.size());
	for (size_t i = 0; i < rgba.size(); ++i)
		f32[i] = rgba[i] / 255.0f;
	std::vector<uint16_t> f16(rgba.size());
	for (size_t i = 0; i < rgba.size(); ++i)
		f16[i] = to_half(f32[i]);
	const void *data = format == GS_RGBA16F ? static_cast<const void *>(f16.data()) : f32.data();

	TestSender sender(sender_name(name));
	if (!sender.publish(w, h, format, data))
		return;
	obs_source_t *src = make_source(sender.name());
	expect_image(name, capture(src), w, h, rgba, 1);
	release_source(src);
}

// New frames written into the same texture show up.
void test_new_frames()
{
	const int w = 32, h = 20;
	const std::vector<uint8_t> a = random_rgba(w, h, 21), b = random_rgba(w, h, 22);
	TestSender sender(sender_name("frames"));
	if (!sender.publish(w, h, GS_RGBA_UNORM, a.data()))
		return;
	obs_source_t *src = make_source(sender.name());
	expect_image("new frames: first", capture(src), w, h, a, 0);
	sender.write(w, h, GS_RGBA_UNORM, b.data());
	expect_image("new frames: second", capture(src), w, h, b, 0);
	release_source(src);
}

// A size or format change (new handle) reconnects; stopping clears the output.
void test_resize_and_stop()
{
	const std::vector<uint8_t> a = random_rgba(48, 30, 31), b = random_rgba(80, 18, 32);
	TestSender sender(sender_name("resize"));
	if (!sender.publish(48, 30, GS_BGRA_UNORM, swap_rb(a).data()))
		return;
	obs_source_t *src = make_source(sender.name());
	expect_image("resize: before", capture(src), 48, 30, a, 0);
	sender.publish(80, 18, GS_RGBA_UNORM, b.data());
	expect_image("resize: after size and format change", capture(src), 80, 18, b, 0);
	sender.stop();
	expect_empty("resize: sender stopped", src);
	release_source(src);
}

// A source set to a sender that starts later connects when it starts.
void test_sender_starts_later()
{
	TestSender sender(sender_name("later"));
	obs_source_t *src = make_source(sender.name());
	expect_empty("later: before the sender starts", src);
	const std::vector<uint8_t> a = random_rgba(16, 16, 41);
	if (sender.publish(16, 16, GS_RGBA_UNORM, a.data()))
		expect_image("later: after the sender starts", capture(src), 16, 16, a, 0);
	release_source(src);
}

// With no sender name, the source follows the active sender and sticks to it
// until it stops.
void test_active_sender()
{
	const std::vector<uint8_t> a = random_rgba(20, 10, 51), b = random_rgba(12, 22, 52);
	TestSender sa(sender_name("active-a")), sb(sender_name("active-b"));
	if (!sa.publish(20, 10, GS_RGBA_UNORM, a.data()) || !sb.publish(12, 22, GS_RGBA_UNORM, b.data()))
		return;
	sb.make_active();
	obs_source_t *src = make_source("");
	expect_image("active: follows the active sender", capture(src), 12, 22, b, 0);
	sa.make_active();
	expect_image("active: sticks while its sender runs", capture(src), 12, 22, b, 0);
	sb.stop();
	expect_image("active: moves on when its sender stops", capture(src), 20, 10, a, 0);
	release_source(src);
}

// A named source ignores the active sender.
void test_named_ignores_active()
{
	const std::vector<uint8_t> a = random_rgba(20, 10, 61), b = random_rgba(12, 22, 62);
	TestSender sa(sender_name("named-a")), sb(sender_name("named-b"));
	if (!sa.publish(20, 10, GS_RGBA_UNORM, a.data()) || !sb.publish(12, 22, GS_RGBA_UNORM, b.data()))
		return;
	sb.make_active();
	obs_source_t *src = make_source(sa.name());
	expect_image("named: shows its sender, not the active one", capture(src), 20, 10, a, 0);
	release_source(src);
}

// Handles that cannot be used give no output (and no crash); a valid handle
// published afterwards connects.
void test_unusable_handles()
{
	TestSender sender(sender_name("bad"));
	if (!sender.publish_info(16, 16, 0, DXGI_FORMAT_B8G8R8A8_UNORM))
		return;
	obs_source_t *src = make_source(sender.name());
	expect_empty("bad: CPU sharing sender (handle 0)", src);
	sender.publish_info(16, 16, 0x7ff0, DXGI_FORMAT_B8G8R8A8_UNORM);
	expect_empty("bad: handle that does not open", src);
	const std::vector<uint8_t> a = random_rgba(16, 16, 71);
	sender.publish(16, 16, GS_RGBA_UNORM, a.data());
	expect_image("bad: valid handle afterwards", capture(src), 16, 16, a, 0);
	release_source(src);
}

// Straight alpha blends the color by alpha; premultiplied does not.
void test_alpha()
{
	const uint8_t px[4] = {200, 100, 50, 128};
	std::vector<uint8_t> sent(4 * 4 * 4);
	for (size_t i = 0; i < sent.size(); i += 4)
		std::memcpy(&sent[i], px, 4);
	TestSender sender(sender_name("alpha"));
	if (!sender.publish(4, 4, GS_RGBA_UNORM, sent.data()))
		return;

	// Over a transparent target: color = c * a (in linear light), alpha = a.
	const double a = px[3] / 255.0;
	std::vector<uint8_t> straight(sent.size()), premul(sent.size());
	for (size_t i = 0; i < sent.size(); i += 4) {
		for (int ch = 0; ch < 3; ++ch) {
			const double lin = srgb_to_linear(px[ch] / 255.0) * a;
			straight[i + ch] = static_cast<uint8_t>(std::lround(linear_to_srgb(lin) * 255.0));
			premul[i + ch] = px[ch];
		}
		straight[i + 3] = premul[i + 3] = px[3];
	}

	obs_source_t *s1 = make_source(sender.name(), false);
	expect_image("alpha: straight", capture(s1), 4, 4, straight, 1);
	release_source(s1);
	obs_source_t *s2 = make_source(sender.name(), true);
	expect_image("alpha: premultiplied", capture(s2), 4, 4, premul, 1);
	release_source(s2);
}

// A sender in another process (spout-test-sender, own D3D11 device): its
// picture arrives unchanged, and stopping it clears the output.
void test_other_process(const char *sender_exe)
{
	const std::string name = sender_name("process");
	const int w = 96, h = 54;
	std::string cmd = std::string("\"") + sender_exe + "\" --name " + name + " --width " + std::to_string(w) +
			  " --height " + std::to_string(h) + " --static";
	STARTUPINFOA si = {sizeof(si)};
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si,
			    &pi)) {
		CHECK(false, "other process: cannot start %s (error %lu)", sender_exe, GetLastError());
		return;
	}

	// Wait for the sender to register (up to 10 s).
	spoutSenderNames names;
	SharedTextureInfo info = {};
	bool up = false;
	for (int i = 0; i < 200 && !up; ++i) {
		up = names.getSharedInfo(name.c_str(), &info);
		if (!up && WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
			break; // the sender exited
	}
	CHECK(up, "other process: sender %s did not start", name.c_str());

	obs_source_t *src = make_source(name);
	if (up)
		expect_image("other process: picture", capture(src), w, h, spout_pattern(w, h, 0), 0);

	HANDLE stop = OpenEventA(EVENT_MODIFY_STATE, FALSE, (name + "-stop").c_str());
	if (stop) {
		SetEvent(stop);
		CloseHandle(stop);
	}
	const bool exited = WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0;
	CHECK(exited, "other process: sender did not stop");
	if (!exited)
		TerminateProcess(pi.hProcess, 1);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	if (up)
		expect_empty("other process: sender stopped", src);
	release_source(src);
}

// ---- receiving in the tick, without waiting ------------------------------

// Counts libobs's "gs_texture_open_shared ... Failed" errors: one per open
// attempt that fails, independent of the plugin's own (once only) warning.
std::atomic<int> g_open_failures{0};
log_handler_t g_prev_log = nullptr;
void *g_prev_log_param = nullptr;

void counting_log(int lvl, const char *msg, va_list args, void *)
{
	va_list copy;
	va_copy(copy, args);
	char buf[4096];
	std::vsnprintf(buf, sizeof(buf), msg, copy);
	va_end(copy);
	if (std::strstr(buf, "gs_texture_open_shared"))
		++g_open_failures;
	if (g_prev_log)
		g_prev_log(lvl, msg, args, g_prev_log_param);
}

// Renders the scene `scene_src` at the canvas size (640x360, obs-harness).
Image render_scene(obs_source_t *scene_src)
{
	return read_render(scene_src, 640, 360);
}

// The w x h top-left part of RGBA pixels `px` that are `stride` pixels wide.
std::vector<uint8_t> top_left_of(const std::vector<uint8_t> &px, int stride, int w, int h)
{
	std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
	for (int y = 0; y < h; ++y)
		std::memcpy(&out[static_cast<size_t>(y) * w * 4], &px[static_cast<size_t>(y) * stride * 4],
			    static_cast<size_t>(w) * 4);
	return out;
}

// The w x h top-left part of `img`.
Image top_left(const Image &img, int w, int h)
{
	Image out;
	if (img.width < w || img.height < h)
		return out;
	out.width = w;
	out.height = h;
	out.rgba = top_left_of(img.rgba, img.width, w, h);
	return out;
}

// A scene item that renders through a texture (here: crop) skips the render
// of a 0x0 source. The source must still connect when its sender starts
// after the scene is shown, and again after the sender restarts.
void test_cropped_scene_item()
{
	const int w = 64, h = 48;
	const std::vector<uint8_t> a = spout_pattern(w, h, 0), b = spout_pattern(w, h, 5);
	TestSender sender(sender_name("scene"));
	obs_scene_t *scene = obs_scene_create_private("spout test scene");
	obs_source_t *src = make_source(sender.name(), false, false); // shown through the scene
	obs_sceneitem_t *item = obs_scene_add(scene, src);
	const struct obs_sceneitem_crop crop = {0, 0, 1, 0}; // 1 px off the right
	obs_sceneitem_set_crop(item, &crop);
	obs_set_output_source(0, obs_scene_get_source(scene));

	wait_ticks();
	CHECK(obs_source_get_width(src) == 0, "scene: no sender yet, width %u", obs_source_get_width(src));
	if (sender.publish(w, h, GS_RGBA_UNORM, a.data())) {
		wait_ticks();
		CHECK(obs_source_get_width(src) == w, "scene: sender started after the scene, width %u",
		      obs_source_get_width(src));
		expect_image("scene: first connection", top_left(render_scene(obs_scene_get_source(scene)), w - 1, h),
			     w - 1, h, top_left_of(a, w, w - 1, h), 1);
	}

	sender.stop();
	wait_ticks();
	CHECK(obs_source_get_width(src) == 0, "scene: sender stopped, width %u", obs_source_get_width(src));
	if (sender.publish(w, h, GS_RGBA_UNORM, b.data())) {
		wait_ticks();
		CHECK(obs_source_get_width(src) == w, "scene: sender restarted, width %u", obs_source_get_width(src));
		expect_image("scene: reconnection", top_left(render_scene(obs_scene_get_source(scene)), w - 1, h),
			     w - 1, h, top_left_of(b, w, w - 1, h), 1);
	}

	obs_set_output_source(0, nullptr);
	obs_scene_release(scene);
	obs_source_release(src);
}

// A source that is not showing anywhere does no work: it does not even
// connect until it is shown.
void test_hidden_source_is_idle()
{
	const std::vector<uint8_t> a = random_rgba(16, 16, 81);
	TestSender sender(sender_name("hidden"));
	if (!sender.publish(16, 16, GS_RGBA_UNORM, a.data()))
		return;
	obs_source_t *src = make_source(sender.name(), false, false);
	wait_ticks();
	CHECK(obs_source_get_width(src) == 0, "hidden: connected while not showing (width %u)",
	      obs_source_get_width(src));
	obs_source_inc_showing(src);
	expect_image("hidden: shown", capture(src), 16, 16, a, 0);
	release_source(src);
}

// While another process holds one of the sender's locks for 1 s, OBS keeps
// rendering at full rate, the source keeps its last frame and size, and new
// frames arrive again once the lock is released.
// `write_while_held`: the sender writes the new frame while the lock is held
// (through the texture lock, as a sender does), so the source must keep the
// last frame although the texture already changed. Not possible while the
// test itself holds a keyed mutex (key 0 cannot be taken twice); then the
// frame is written after the release.
template<class Hold, class Release>
void check_lock_held(const char *name, TestSender &sender, obs_source_t *src, int w, int h,
		     const std::vector<uint8_t> &before, const std::vector<uint8_t> &after, bool write_while_held,
		     Hold hold, Release release)
{
	expect_image((std::string(name) + ": before").c_str(), capture(src), w, h, before, 0);
	hold();
	if (write_while_held)
		sender.write(w, h, GS_RGBA_UNORM, after.data());
	// Video loop passes (ticks): total_frames would also count lagged frames.
	std::atomic<int> loops{0};
	auto count_loop = [](void *param, float) {
		++*static_cast<std::atomic<int> *>(param);
	};
	obs_add_tick_callback(count_loop, &loops);
	const uint32_t lagged0 = obs_get_lagged_frames();
	std::this_thread::sleep_for(std::chrono::seconds(1));
	const uint32_t lagged = obs_get_lagged_frames() - lagged0;
	obs_remove_tick_callback(count_loop, &loops);
	const int passes = loops;
	const Image during = render_once(src);
	release();
	CHECK(lagged <= 1, "%s: %u frames lagged while the lock was held", name, lagged);
	CHECK(passes >= 50, "%s: only %d video loop passes in 1 s at 60 fps", name, passes);
	expect_image((std::string(name) + ": while held (last frame)").c_str(), during, w, h, before, 0);
	if (!write_while_held)
		sender.write(w, h, GS_RGBA_UNORM, after.data());
	expect_image((std::string(name) + ": after release").c_str(), capture(src), w, h, after, 0);
}

void test_texture_lock_held(const char *name, uint32_t flags)
{
	const int w = 64, h = 48;
	const std::vector<uint8_t> a = spout_pattern(w, h, 0), b = spout_pattern(w, h, 7);
	TestSender sender(sender_name(name), flags);
	if (!sender.publish(w, h, GS_RGBA_UNORM, a.data()))
		return;
	obs_source_t *src = make_source(sender.name());
	// A named mutex is reentrant for its owner, so the sender (this thread)
	// can write while the test holds it.
	const bool write_while_held = !(flags & GS_SHARED_KM_TEX);
	check_lock_held(
		name, sender, src, w, h, a, b, write_while_held, [&] { sender.hold_texture_lock(); },
		[&] { sender.release_texture_lock(); });
	release_source(src);
}

// The lock of the sender's info in shared memory ("<name>_mutex").
void test_info_lock_held()
{
	const int w = 64, h = 48;
	const std::vector<uint8_t> a = spout_pattern(w, h, 0), b = spout_pattern(w, h, 9);
	TestSender sender(sender_name("info-lock"));
	if (!sender.publish(w, h, GS_RGBA_UNORM, a.data()))
		return;
	obs_source_t *src = make_source(sender.name());
	HANDLE mutex = nullptr;
	check_lock_held(
		"info lock", sender, src, w, h, a, b, true,
		[&] {
			mutex = OpenMutexA(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (sender.name() + "_mutex").c_str());
			CHECK(mutex != nullptr, "info lock: cannot open %s_mutex", sender.name().c_str());
			if (mutex)
				WaitForSingleObject(mutex, INFINITE);
		},
		[&] {
			if (mutex) {
				ReleaseMutex(mutex);
				CloseHandle(mutex);
			}
		});
	release_source(src);
}

// Without its access lock the source must not read the texture: when the
// named mutex cannot be created (here an event already has its name), it
// does not connect; once the name is free again, it connects on its own.
void test_access_lock_unavailable()
{
	const int w = 32, h = 24;
	const std::vector<uint8_t> a = spout_pattern(w, h, 3);
	const std::string name = sender_name("no-lock");
	HANDLE squatter = CreateEventA(nullptr, TRUE, FALSE, (name + "_SpoutAccessMutex").c_str());
	CHECK(squatter != nullptr, "no lock: cannot create the event");
	TestSender sender(name); // its own CreateAccessMutex fails too; it writes once, at creation
	if (!sender.publish(w, h, GS_RGBA_UNORM, a.data())) {
		CloseHandle(squatter);
		return;
	}
	obs_source_t *src = make_source(name);
	wait_ticks(400);
	CHECK(obs_source_get_width(src) == 0, "no lock: connected without an access lock (width %u)",
	      obs_source_get_width(src));
	CloseHandle(squatter);
	wait_ticks(1500); // the retry after the first failure comes at 1 s
	expect_image("no lock: connects once the lock exists", render_once(src), w, h, a, 0);
	release_source(src);
}

// A handle that keeps failing is retried with pauses (1 s, 2 s, ...), not
// every frame and not never; Refresh ends the pause; a new handle connects
// at once.
void test_retry_pacing()
{
	TestSender sender(sender_name("retry"));
	if (!sender.publish_info(16, 16, 0x7ff4, DXGI_FORMAT_B8G8R8A8_UNORM))
		return;
	const int start = g_open_failures;
	obs_source_t *src = make_source(sender.name());
	std::this_thread::sleep_for(std::chrono::milliseconds(3500)); // attempts at about 0, 1 and 3 s
	const int attempts = g_open_failures - start;
	CHECK(attempts >= 3 && attempts <= 4, "retry: %d open attempts in 3.5 s, expected 3", attempts);

	// Now waiting until about 7 s. Refresh ends the wait.
	obs_properties_t *props = obs_source_properties(src);
	obs_property_button_clicked(obs_properties_get(props, "refresh"), src);
	obs_properties_destroy(props);
	wait_ticks();
	CHECK(g_open_failures - start == attempts + 1, "retry: Refresh made %d attempts, expected 1",
	      g_open_failures - start - attempts);

	// A valid texture has another handle: connected at once, not after the pause.
	const std::vector<uint8_t> a = random_rgba(16, 16, 91);
	sender.publish(16, 16, GS_RGBA_UNORM, a.data());
	expect_image("retry: new handle connects at once", capture(src), 16, 16, a, 0);
	release_source(src);
}

// Switching the setting between a name and "active" while the same sender
// stays connected switches the mode of that connection.
void test_mode_switches()
{
	const std::vector<uint8_t> a = random_rgba(20, 10, 101), b = random_rgba(12, 22, 102);
	{
		TestSender sa(sender_name("mode1-a")), sb(sender_name("mode1-b"));
		if (!sa.publish(20, 10, GS_RGBA_UNORM, a.data()) || !sb.publish(12, 22, GS_RGBA_UNORM, b.data()))
			return;
		sa.make_active();
		obs_source_t *src = make_source(sa.name());
		expect_image("named A -> active: named", capture(src), 20, 10, a, 0);
		set_sender(src, "");
		expect_image("named A -> active: active (A)", capture(src), 20, 10, a, 0);
		sb.make_active();
		expect_image("named A -> active: stays on A while it runs", capture(src), 20, 10, a, 0);
		sa.stop();
		expect_image("named A -> active: B after A stops", capture(src), 12, 22, b, 0);
		release_source(src);
	}
	{
		TestSender sa(sender_name("mode2-a")), sb(sender_name("mode2-b"));
		if (!sa.publish(20, 10, GS_RGBA_UNORM, a.data()) || !sb.publish(12, 22, GS_RGBA_UNORM, b.data()))
			return;
		sa.make_active();
		obs_source_t *src = make_source("");
		expect_image("active A -> named A: active", capture(src), 20, 10, a, 0);
		set_sender(src, sa.name());
		expect_image("active A -> named A: named", capture(src), 20, 10, a, 0);
		sb.make_active();
		expect_image("active A -> named A: named ignores B", capture(src), 20, 10, a, 0);
		set_sender(src, "");
		expect_image("active A -> named A -> active: takes B", capture(src), 12, 22, b, 0);
		release_source(src);
	}
}

} // namespace

int main(int argc, char **argv)
{
	if (argc != 4) {
		std::printf("usage: spout-gpu-test <plugin.dll> <plugin data dir> <spout-test-sender.exe>\n");
		return EXIT_FAILURE;
	}
	// 60 fps: a frame lasts 16.7 ms, less than one of the SDK's 67 ms waits.
	if (!start_obs(60))
		return EXIT_FAILURE;
	base_get_log_handler(&g_prev_log, &g_prev_log_param);
	base_set_log_handler(counting_log, nullptr);
	if (!load_plugin(argv[1], argv[2])) {
		stop_obs();
		return EXIT_FAILURE;
	}

	spoutSenderNames names;
	char previous_active[256] = {};
	const bool had_active = names.GetActiveSender(previous_active);

	std::printf("running Spout GPU tests\n");
	test_8bit("bgra8-unorm", GS_BGRA_UNORM, true);
	test_8bit("rgba8-unorm", GS_RGBA_UNORM, false);
	test_8bit("bgra8-typeless", GS_BGRA, true);
	test_8bit("bgra8-keyed-mutex", GS_BGRA_UNORM, true, GS_SHARED_KM_TEX);
	test_float("rgba16f", GS_RGBA16F);
	test_float("rgba32f", GS_RGBA32F);
	test_new_frames();
	test_resize_and_stop();
	test_sender_starts_later();
	test_active_sender();
	test_named_ignores_active();
	test_unusable_handles();
	test_alpha();
	test_other_process(argv[3]);
	test_cropped_scene_item();
	test_hidden_source_is_idle();
	test_texture_lock_held("texture lock (named mutex)", GS_SHARED_TEX);
	test_texture_lock_held("texture lock (keyed mutex)", GS_SHARED_KM_TEX);
	test_info_lock_held();
	test_access_lock_unavailable();
	test_retry_pacing();
	test_mode_switches();

	if (had_active)
		names.SetActiveSender(previous_active);
	stop_obs();
	if (failures == 0)
		std::printf("all Spout GPU tests passed\n");
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
