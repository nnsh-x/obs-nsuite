// GPU test for the rectangle blur filters (algorithm: src/filters/blur/blur-core.hpp).
//
// Boots libobs headless with the D3D11 renderer, loads the built plugin DLL,
// runs test images through the real filter and shaders, and compares the
// result with the CPU reference (blur-core).
//
// Run via tests/run-gpu-test.bat, which sets the working directory and PATH
// libobs needs. Usage: blur-gpu-test <plugin.dll> <plugin data dir>

#include "filters/blur/blur-core.hpp"
#include "obs-harness.hpp"

#include <obs.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <vector>

using namespace nsuite::blur;
using namespace nsuite::test;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                         \
	do {                                                     \
		if (!(cond)) {                                   \
			std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			std::printf(__VA_ARGS__);                \
			std::printf("\n");                       \
			++failures;                              \
		}                                                \
	} while (0)

// ---- helpers ---------------------------------------------------------------

Image solid(int w, int h, uint8_t v)
{
	Image img{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
	for (size_t i = 0; i < img.rgba.size(); i += 4) {
		img.rgba[i] = img.rgba[i + 1] = img.rgba[i + 2] = v;
		img.rgba[i + 3] = 255;
	}
	return img;
}

// Opaque noise. Alpha stays 255 because OBS stores premultiplied alpha.
Image noise(int w, int h, uint32_t seed)
{
	Image img = solid(w, h, 0);
	std::mt19937 rng(seed);
	for (size_t i = 0; i < img.rgba.size(); i += 4)
		for (int c = 0; c < 3; ++c)
			img.rgba[i + c] = static_cast<uint8_t>(rng());
	return img;
}

// Smooth gradient plus noise: closer to real screenshots than pure noise.
Image scene(int w, int h, uint32_t seed)
{
	Image img = solid(w, h, 0);
	std::mt19937 rng(seed);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			uint8_t *p = img.px(x, y);
			p[0] = static_cast<uint8_t>((x * 255) / w);
			p[1] = static_cast<uint8_t>((y * 255) / h);
			p[2] = static_cast<uint8_t>(128 + (rng() % 64));
		}
	return img;
}

// Horizontal / vertical alignment settings values, in Anchor column / row order.
const char *const kAnchorX[] = {"left", "center", "right"};
const char *const kAnchorY[] = {"top", "center", "bottom"};

Placement top_left_px(const Rect &r)
{
	Placement p;
	p.offset_x = r.x0;
	p.offset_y = r.y0;
	p.width = r.width();
	p.height = r.height();
	return p;
}

// Filter ID for the params: masking selects the redact filter, otherwise the
// plain region blur.
const char *filter_id_for(const Params &p)
{
	return p.masking ? "nsuite_redact_blur" : "nsuite_region_blur";
}

Image render_gpu_with(const Image &in, obs_data_t *settings, const char *filter_id);

// Filter settings for `placements` and `p`. The caller releases them.
obs_data_t *make_settings(const std::vector<Placement> &placements, const Params &p)
{
	obs_data_t *settings = obs_data_create();
	obs_data_set_int(settings, "rect_count", static_cast<long long>(placements.size()));
	for (size_t i = 0; i < placements.size(); ++i) {
		const Placement &pl = placements[i];
		const std::string k = "rect_" + std::to_string(i + 1) + "_";
		const int anchor = static_cast<int>(pl.anchor);
		obs_data_set_string(settings, (k + "anchor_x").c_str(), kAnchorX[anchor % 3]);
		obs_data_set_string(settings, (k + "anchor_y").c_str(), kAnchorY[anchor / 3]);
		obs_data_set_string(settings, (k + "unit").c_str(), pl.unit == Unit::Percent ? "percent" : "px");
		obs_data_set_double(settings, (k + "offset_x").c_str(), pl.offset_x);
		obs_data_set_double(settings, (k + "offset_y").c_str(), pl.offset_y);
		obs_data_set_double(settings, (k + "width").c_str(), pl.width);
		obs_data_set_double(settings, (k + "height").c_str(), pl.height);
	}
	obs_data_set_int(settings, "depth", p.depth);
	obs_data_set_int(settings, "blur_radius", p.blur_radius);
	obs_data_set_int(settings, "feather", p.feather);
	return settings;
}

Image render_gpu(const Image &in, const std::vector<Placement> &placements, const Params &p,
		 const char *filter_id = nullptr)
{
	obs_data_t *settings = make_settings(placements, p);
	const Image out = render_gpu_with(in, settings, filter_id ? filter_id : filter_id_for(p));
	obs_data_release(settings);
	return out;
}

Image render_source(obs_source_t *src, const Image &in);

// Renders `in` through filter `filter_id` created with `settings`.
Image render_gpu_with(const Image &in, obs_data_t *settings, const char *filter_id)
{
	obs_source_t *src = obs_source_create_private("nsuite_test_image", "image", nullptr);
	obs_source_t *filter = obs_source_create_private(filter_id, "blur", settings);
	obs_source_filter_add(src, filter);

	const Image out = render_source(src, in);

	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
	return out;
}

// Renders test image source `src` (with its filters) showing `in`.
Image render_source(obs_source_t *src, const Image &in)
{
	Image out{in.width, in.height, std::vector<uint8_t>(in.rgba.size())};
	const uint32_t w = static_cast<uint32_t>(in.width);
	const uint32_t h = static_cast<uint32_t>(in.height);

	obs_enter_graphics();
	const uint8_t *data = in.rgba.data();
	gs_texture_t *tex = gs_texture_create(w, h, GS_RGBA, 1, &data, 0);
	set_test_image(tex, w, h);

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
	set_test_image(nullptr, 0, 0);
	gs_texture_destroy(tex);
	obs_leave_graphics();
	return out;
}

// Pixel rectangles, passed to the filter as top-left anchored px placements.
Image render_gpu(const Image &in, const std::vector<Rect> &rects, const Params &p)
{
	std::vector<Placement> placements;
	for (const Rect &r : rects)
		placements.push_back(top_left_px(r));
	return render_gpu(in, placements, p);
}

Image render_cpu(Image img, const std::vector<Rect> &rects, const Params &p)
{
	apply(img, rects, p);
	return img;
}

struct Diff {
	int max = 0;
	int count = 0;
};

Diff diff(const Image &a, const Image &b)
{
	Diff d;
	for (size_t i = 0; i < a.rgba.size(); ++i) {
		const int v = std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
		d.max = std::max(d.max, v);
		d.count += v != 0;
	}
	return d;
}

// ---- tests -----------------------------------------------------------------

void test_white_block_vanishes()
{
	Image img = solid(120, 80, 0);
	for (int y = 30; y < 50; ++y)
		for (int x = 40; x < 80; ++x) {
			uint8_t *p = img.px(x, y);
			p[0] = p[1] = p[2] = 255;
		}
	const Image out = render_gpu(img, {Rect{38, 28, 82, 52}}, Params{});

	int max_r = 0;
	for (int y = 0; y < out.height; ++y)
		for (int x = 0; x < out.width; ++x)
			max_r = std::max(max_r, static_cast<int>(out.px(x, y)[0]));
	std::printf("  white block: max R = %d\n", max_r);
	CHECK(max_r < 8, "white block: max R = %d, expected < 8", max_r);
}

void test_matches_cpu(const char *name, const Image &img, const std::vector<Rect> &rects, const Params &p)
{
	const Image gpu = render_gpu(img, rects, p);
	const Image cpu = render_cpu(img, rects, p);
	const Diff d = diff(gpu, cpu);
	std::printf("  %s: max diff %d, %d of %zu channel values differ\n", name, d.max, d.count, img.rgba.size());
	CHECK(d.max <= 1, "%s: GPU differs from CPU reference by up to %d", name, d.max);
}

// One filter rendered with several rect sets in turn, so its shared work
// buffers are reassigned, grown and released between frames. Each frame must
// still match the CPU reference.
void test_buffers_follow_settings(const char *name, const Image &img, const std::vector<std::vector<Rect>> &steps,
				  const Params &p)
{
	auto settings_for = [&](const std::vector<Rect> &rects) {
		std::vector<Placement> placements;
		for (const Rect &r : rects)
			placements.push_back(top_left_px(r));
		return make_settings(placements, p);
	};
	obs_data_t *settings = settings_for(steps[0]);
	obs_source_t *src = obs_source_create_private("nsuite_test_image", "image", nullptr);
	obs_source_t *filter = obs_source_create_private(filter_id_for(p), "blur", settings);
	obs_data_release(settings);
	obs_source_filter_add(src, filter);

	for (size_t i = 0; i < steps.size(); ++i) {
		if (i > 0) {
			// libobs applies a video source's update on its next video tick
			// and then signals "update"; wait for that.
			struct Wait {
				std::mutex m;
				std::condition_variable cv;
				bool done = false;
			} wait;
			auto on_update = [](void *data, calldata_t *) {
				auto *w = static_cast<Wait *>(data);
				std::lock_guard<std::mutex> lock(w->m);
				w->done = true;
				w->cv.notify_all();
			};
			signal_handler_t *sh = obs_source_get_signal_handler(filter);
			signal_handler_connect(sh, "update", on_update, &wait);
			settings = settings_for(steps[i]);
			obs_source_update(filter, settings);
			obs_data_release(settings);
			bool applied;
			{
				std::unique_lock<std::mutex> lock(wait.m);
				applied = wait.cv.wait_for(lock, std::chrono::seconds(2), [&] { return wait.done; });
			}
			signal_handler_disconnect(sh, "update", on_update, &wait);
			CHECK(applied, "%s, step %zu: settings update was not applied", name, i + 1);
		}
		const Diff d = diff(render_source(src, img), render_cpu(img, steps[i], p));
		std::printf("  %s, step %zu: max diff %d, %d values differ\n", name, i + 1, d.max, d.count);
		CHECK(d.max <= 1, "%s, step %zu: GPU differs from CPU reference by up to %d", name, i + 1, d.max);
	}

	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
}

// Anchored placements: the filter must resolve them like blur-core's resolve().
void test_placements_match_cpu(const char *name, const Image &img, const std::vector<Placement> &placements)
{
	std::vector<Rect> rects;
	for (const Placement &pl : placements)
		rects.push_back(resolve(pl, img.width, img.height));
	const Image gpu = render_gpu(img, placements, Params{});
	const Image cpu = render_cpu(img, rects, Params{});
	const Diff d = diff(gpu, cpu);
	std::printf("  %s: max diff %d, %d of %zu channel values differ\n", name, d.max, d.count, img.rgba.size());
	CHECK(d.max <= 1, "%s: GPU differs from CPU reference by up to %d", name, d.max);
}

Placement anchored(Anchor a, Unit u, double ox, double oy, double w, double h)
{
	Placement p;
	p.anchor = a;
	p.unit = u;
	p.offset_x = ox;
	p.offset_y = oy;
	p.width = w;
	p.height = h;
	return p;
}

// Changing the unit in the properties dialog converts the stored values so the
// rectangle stays put. Drives the real property callback.
void test_unit_change_converts_values()
{
	set_test_image(nullptr, 1920, 1080);

	obs_data_t *settings = obs_data_create();
	obs_data_set_int(settings, "rect_count", 1);
	obs_data_set_string(settings, "rect_1_anchor_x", "right");
	obs_data_set_string(settings, "rect_1_anchor_y", "bottom");
	obs_data_set_double(settings, "rect_1_offset_x", 96);
	obs_data_set_double(settings, "rect_1_offset_y", 108);
	obs_data_set_double(settings, "rect_1_width", 192);
	obs_data_set_double(settings, "rect_1_height", 54);

	obs_source_t *src = obs_source_create_private("nsuite_test_image", "image", nullptr);
	obs_source_t *filter = obs_source_create_private("nsuite_redact_blur", "blur", settings);
	obs_source_filter_add(src, filter);

	obs_properties_t *props = obs_source_properties(filter);
	obs_property_t *unit = obs_properties_get(props, "rect_1_unit");
	obs_data_t *s = obs_source_get_settings(filter);

	auto expect = [&](const char *label, double ox, double oy, double w, double h) {
		const double got[4] = {obs_data_get_double(s, "rect_1_offset_x"),
				       obs_data_get_double(s, "rect_1_offset_y"),
				       obs_data_get_double(s, "rect_1_width"), obs_data_get_double(s, "rect_1_height")};
		const double want[4] = {ox, oy, w, h};
		bool ok = true;
		for (int i = 0; i < 4; ++i)
			ok &= std::abs(got[i] - want[i]) < 1e-6;
		std::printf("  unit change %s: (%g, %g, %g, %g)\n", label, got[0], got[1], got[2], got[3]);
		CHECK(ok, "unit change %s: got (%g, %g, %g, %g), want (%g, %g, %g, %g)", label, got[0], got[1], got[2],
		      got[3], ox, oy, w, h);
	};

	obs_data_set_string(s, "rect_1_unit", "percent");
	obs_property_modified(unit, s);
	expect("px -> %", 5, 10, 10, 5);

	obs_data_set_string(s, "rect_1_unit", "px");
	obs_property_modified(unit, s);
	expect("% -> px", 96, 108, 192, 54);

	// Re-running the callback without a unit change (dialog reopen) must not convert again.
	obs_property_modified(unit, s);
	expect("no change", 96, 108, 192, 54);

	obs_data_release(s);
	obs_properties_destroy(props);
	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
	obs_data_release(settings);
}

// Renders two images that differ only inside the rectangles (their union);
// returns how many output channel values differ (0 = hidden content does not
// reach the output).
int hidden_influence(const Image &base, const std::vector<Rect> &rects, const Params &p,
		     const char *filter_id = nullptr)
{
	Image other = base;
	const Image inside = noise(base.width, base.height, 999);
	std::vector<Placement> placements;
	for (const Rect &r : rects) {
		placements.push_back(top_left_px(r));
		for (int y = std::max(r.y0, 0); y < std::min(r.y1, base.height); ++y)
			for (int x = std::max(r.x0, 0); x < std::min(r.x1, base.width); ++x)
				for (int c = 0; c < 3; ++c)
					other.px(x, y)[c] = inside.px(x, y)[c];
	}

	return diff(render_gpu(base, placements, p, filter_id), render_gpu(other, placements, p, filter_id)).count;
}

int hidden_influence(const Image &base, const Rect &r, const Params &p, const char *filter_id = nullptr)
{
	return hidden_influence(base, std::vector<Rect>{r}, p, filter_id);
}

Params with_masking(bool on)
{
	Params p;
	p.masking = on;
	return p;
}

void test_masking_hides_inside_content(const char *name, const Image &base, const Rect &r)
{
	const int n = hidden_influence(base, r, with_masking(true));
	std::printf("  %s: %d channel values depend on hidden pixels\n", name, n);
	CHECK(n == 0, "%s: output depends on hidden pixels (%d values)", name, n);
}

// Several rectangles whose rings reach into each other: nothing inside any of
// them may reach the output.
void test_masking_hides_content_of_nearby_rects(const char *name, const Image &base, const std::vector<Rect> &rects)
{
	const int n = hidden_influence(base, rects, with_masking(true));
	std::printf("  %s: %d channel values depend on hidden pixels\n", name, n);
	CHECK(n == 0, "%s: output depends on hidden pixels (%d values)", name, n);
}

// Broken plugin data dirs for the fail-closed tests, made from the real one.
//   missing-pull-push   effects/pull-push.effect removed
//   no-fill-technique   region-blur.effect compiles but has no Fill technique
//   no-effect-version   region-blur.effect without effect_version, like a
//                       file from before the contract version existed
// The copy goes to <root>/<variant>; only known variant names are accepted,
// so nothing outside that subdirectory is ever removed. Returns the new data
// dir, or an empty string on error.
std::string make_broken_data(const std::string &data, const std::string &root, const std::string &variant)
{
	namespace fs = std::filesystem;
	struct Edit {
		const char *variant, *file, *from, *to;
	};
	const Edit edits[] = {
		{"missing-pull-push", "pull-push.effect", nullptr, nullptr},
		{"no-fill-technique", "region-blur.effect", "technique Fill", "technique FillRenamed"},
		{"no-effect-version", "region-blur.effect", "uniform int effect_version = 1;", ""},
	};
	const Edit *edit = nullptr;
	for (const Edit &e : edits)
		if (variant == e.variant)
			edit = &e;
	if (!edit || root.empty()) {
		std::printf("unknown variant %s or empty scratch dir\n", variant.c_str());
		return {};
	}

	const fs::path dir = fs::path(root) / variant;
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);
	fs::copy(data, dir, fs::copy_options::recursive, ec);
	if (ec) {
		std::printf("cannot copy %s to %s: %s\n", data.c_str(), dir.string().c_str(), ec.message().c_str());
		return {};
	}

	const fs::path file = dir / "effects" / edit->file;
	if (!edit->from)
		return fs::remove(file, ec) ? dir.generic_string() : std::string();
	std::ifstream in(file, std::ios::binary);
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	in.close();
	const std::string from = edit->from;
	const size_t at = text.find(from);
	if (at == std::string::npos) {
		std::printf("%s: \"%s\" not found\n", file.string().c_str(), edit->from);
		return {};
	}
	text.replace(at, from.size(), edit->to);
	std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
	return dir.generic_string();
}

// Fail closed: when Redact Blur cannot fill its rectangles (its data is
// broken as in `variant`), it must output opaque black, never the source.
void test_fail_closed(const std::string &variant)
{
	const Image img = scene(320, 180, 19);
	const Image out = render_gpu(img, {Rect{100, 60, 220, 100}}, Params{});
	int not_black = 0;
	for (int y = 0; y < out.height; ++y)
		for (int x = 0; x < out.width; ++x) {
			const uint8_t *p = out.px(x, y);
			not_black += p[0] != 0 || p[1] != 0 || p[2] != 0 || p[3] != 255;
		}
	std::printf("  redact, %s: %d pixels not opaque black\n", variant.c_str(), not_black);
	CHECK(not_black == 0, "redact, %s: %d pixels not opaque black", variant.c_str(), not_black);

	if (variant == "missing-pull-push") {
		// Blur does not use the effect and still works.
		test_matches_cpu("region blur, missing-pull-push", img, {Rect{100, 60, 220, 100}}, with_masking(false));
	} else {
		// Blur's own effect is broken: it passes the source through.
		const Diff d = diff(render_gpu(img, {Rect{100, 60, 220, 100}}, with_masking(false)), img);
		std::printf("  region blur, %s: %d values differ from the source (expected 0)\n", variant.c_str(),
			    d.count);
		CHECK(d.count == 0, "region blur, %s: source not passed through", variant.c_str());
	}
}

// Control: without masking the hidden content must reach the output.
void test_no_masking_keeps_inside_content(const char *name, const Image &base, const Rect &r)
{
	const int n = hidden_influence(base, r, with_masking(false));
	std::printf("  %s: %d channel values depend on hidden pixels (expected > 0)\n", name, n);
	CHECK(n > 0, "%s: hidden pixels had no effect with masking off", name);
}

} // namespace

int main(int argc, char **argv)
{
	// Exactly the normal form or the full --fail-closed form; anything else is
	// an error, so a mistyped call never passes as the other test.
	const bool fail_closed = argc == 6 && std::strcmp(argv[3], "--fail-closed") == 0;
	if (argc != 3 && !fail_closed) {
		std::printf("usage: blur-gpu-test <plugin.dll> <plugin data dir>"
			    " [--fail-closed <variant> <scratch dir>]\n");
		return EXIT_FAILURE;
	}

	// --fail-closed: load the plugin with a broken copy of its data instead
	// (one variant per process: a module loads once).
	std::string data_dir = argv[2];
	if (fail_closed) {
		data_dir = make_broken_data(argv[2], argv[5], argv[4]);
		if (data_dir.empty()) {
			std::printf("FAIL: cannot make broken data dir %s\n", argv[4]);
			return EXIT_FAILURE;
		}
	}

	if (!start_obs())
		return EXIT_FAILURE;
	register_test_image_source();
	if (!load_plugin(argv[1], data_dir.c_str())) {
		stop_obs();
		return EXIT_FAILURE;
	}

	if (fail_closed) {
		std::printf("running GPU fail-closed tests: %s\n", argv[4]);
		test_fail_closed(argv[4]);
		stop_obs();
		if (failures == 0)
			std::printf("all blur GPU fail-closed tests passed\n");
		return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	std::printf("running GPU tests\n");
	test_white_block_vanishes();

	const Params defaults;
	test_matches_cpu("noise, center rect", noise(200, 120, 1), {Rect{50, 40, 130, 70}}, defaults);
	test_matches_cpu("scene, center rect", scene(320, 180, 2), {Rect{100, 60, 220, 100}}, defaults);
	test_matches_cpu("scene, corner rect", scene(320, 180, 3), {Rect{0, 0, 90, 30}}, defaults);
	test_matches_cpu("scene, UID-like rect", scene(640, 360, 21), {Rect{580, 340, 625, 352}}, defaults);
	test_matches_cpu("scene, full frame", scene(64, 40, 25), {Rect{0, 0, 64, 40}}, defaults);
	// Pyramid cut-off edge cases: odd sizes touching the frame edges, tall and
	// 1-pixel rectangles, a rectangle spanning the full width.
	test_matches_cpu("scene, odd size at bottom-right edge", scene(321, 181, 30), {Rect{250, 150, 321, 181}},
			 defaults);
	test_matches_cpu("scene, odd size at top-left edge", scene(321, 181, 31), {Rect{0, 0, 77, 33}}, defaults);
	test_matches_cpu("scene, tall rect", scene(320, 180, 32), {Rect{150, 10, 163, 170}}, defaults);
	test_matches_cpu("scene, 1 px rect", scene(320, 180, 33), {Rect{100, 90, 101, 91}}, defaults);
	test_matches_cpu("scene, full-width band", scene(320, 180, 34), {Rect{0, 70, 320, 101}}, defaults);
	test_matches_cpu("scene, partly offscreen", scene(320, 180, 4), {Rect{280, 150, 400, 220}}, defaults);
	test_matches_cpu("scene, overlapping rects", scene(320, 180, 5),
			 {Rect{40, 40, 140, 70}, Rect{120, 60, 260, 120}, Rect{10, 140, 60, 170}}, defaults);
	// The middle rect's grid is covered by the others (no ring): it becomes
	// black before the blur, and its centre rows stay that way under the fills.
	const std::vector<Rect> enclosed = {Rect{100, 60, 140, 70}, Rect{96, 50, 144, 62}, Rect{96, 68, 144, 80},
					    Rect{96, 50, 100, 80}, Rect{140, 50, 144, 80}};
	test_matches_cpu("scene, rect enclosed by others (no ring)", scene(320, 180, 17), enclosed, defaults);
	// All 8 slots of the shader's rect array, some close to each other.
	const std::vector<Rect> eight = {Rect{10, 10, 60, 25},   Rect{62, 10, 110, 25},  Rect{10, 27, 60, 40},
					 Rect{150, 20, 200, 40}, Rect{190, 35, 260, 60}, Rect{30, 120, 90, 140},
					 Rect{88, 125, 150, 150}, Rect{250, 140, 310, 170}};
	test_matches_cpu("scene, 8 rects", scene(320, 180, 18), eight, defaults);
	// Work buffers shared by size: a full-width band and a full-height band
	// (one buffer set each), blocks that fit in a larger one, and blocks of
	// both shapes mixed.
	const std::vector<Rect> bands = {Rect{0, 80, 320, 92}, Rect{150, 0, 162, 180}};
	test_matches_cpu("scene, full-width and full-height bands", scene(320, 180, 20), bands, defaults);
	const std::vector<Rect> nested_sizes = {Rect{20, 20, 140, 60}, Rect{200, 30, 240, 45}, Rect{30, 120, 90, 150},
						Rect{250, 100, 262, 170}, Rect{180, 150, 300, 160}};
	test_matches_cpu("scene, mixed block sizes", scene(320, 180, 22), nested_sizes, defaults);
	test_matches_cpu("region blur, mixed block sizes", scene(320, 180, 22), nested_sizes, with_masking(false));
	test_buffers_follow_settings("redact, settings changes", scene(320, 180, 23),
				     {bands, {Rect{100, 60, 220, 100}}, nested_sizes, bands}, defaults);
	test_buffers_follow_settings("region blur, settings changes", scene(320, 180, 24),
				     {nested_sizes, bands, {Rect{100, 60, 220, 100}}}, with_masking(false));
	Params custom;
	custom.depth = 5;
	custom.blur_radius = 7;
	custom.feather = 3;
	test_matches_cpu("scene, custom params", scene(320, 180, 6), {Rect{60, 50, 200, 90}}, custom);
	Params no_blur;
	no_blur.blur_radius = 0;
	test_matches_cpu("scene, no blur", scene(320, 180, 7), {Rect{60, 50, 200, 90}}, no_blur);

	const Params off = with_masking(false);
	test_matches_cpu("region blur, center rect", scene(320, 180, 10), {Rect{100, 60, 220, 100}}, off);
	test_matches_cpu("region blur, overlapping rects", scene(320, 180, 11),
			 {Rect{40, 40, 140, 70}, Rect{120, 60, 260, 120}}, off);
	Params off_no_blur = off;
	off_no_blur.blur_radius = 0;
	test_matches_cpu("region blur, no blur", scene(320, 180, 12), {Rect{60, 50, 200, 90}}, off_no_blur);

	test_placements_match_cpu("anchored px (bottom-left, top-right, center)", scene(320, 180, 13),
				  {anchored(Anchor::BottomLeft, Unit::Px, 20, 15, 80, 20),
				   anchored(Anchor::TopRight, Unit::Px, 10, 10, 60, 25),
				   anchored(Anchor::Center, Unit::Px, 5, -5, 40, 16)});
	test_placements_match_cpu("anchored percent (bottom-right, middle-left)", scene(320, 180, 14),
				  {anchored(Anchor::BottomRight, Unit::Percent, 5, 10, 25, 12.5),
				   anchored(Anchor::Left, Unit::Percent, 2.5, 0, 20, 10)});

	test_unit_change_converts_values();

	test_masking_hides_inside_content("leak, center rect", scene(320, 180, 8), Rect{100, 60, 220, 100});
	test_masking_hides_inside_content("leak, edge rect", scene(320, 180, 9), Rect{0, 0, 120, 40});
	test_masking_hides_content_of_nearby_rects("leak, overlapping rects", scene(320, 180, 15),
						   {Rect{40, 40, 140, 70}, Rect{120, 60, 260, 120}});
	test_masking_hides_content_of_nearby_rects("leak, overlapping rects reversed", scene(320, 180, 15),
						   {Rect{120, 60, 260, 120}, Rect{40, 40, 140, 70}});
	// Not overlapping, but the gap (2 px) is narrower than the ring (3 px).
	test_masking_hides_content_of_nearby_rects("leak, rects 2 px apart", scene(320, 180, 16),
						   {Rect{40, 80, 140, 100}, Rect{142, 80, 240, 100}});
	test_masking_hides_content_of_nearby_rects("leak, rect enclosed by others", scene(320, 180, 17), enclosed);
	test_masking_hides_content_of_nearby_rects("leak, 8 rects", scene(320, 180, 18), eight);
	test_no_masking_keeps_inside_content("control, region blur", scene(320, 180, 8), Rect{100, 60, 220, 100});

	stop_obs();

	if (failures == 0)
		std::printf("all blur GPU tests passed\n");
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
