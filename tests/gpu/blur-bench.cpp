// GPU/CPU cost benchmark: NSuite Blur vs. Composite Blur.
//
// Renders a test source through each filter configuration once per libobs
// tick (like a real OBS frame) in headless libobs (D3D11) and reports
// per-frame GPU time from timestamp queries, plus CPU submission time.
// "Filter cost" subtracts the same source rendered with no filter.
//
// Run via tests/run-bench.bat. Usage:
//   blur-bench <nsuite.dll> <nsuite data> [<composite-blur.dll> <composite-blur data>]

#include "obs-harness.hpp"

#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace nsuite::test;

namespace {

constexpr int kWarmup = 30;
constexpr int kIterations = 300;

struct Stats {
	double gpu_median = 0, gpu_p95 = 0, cpu_median = 0;
	long long changed = 0; // output channel values that differ from the input image
	bool ok = false;
};

// The image the test source shows, to check that a filter actually ran.
const std::vector<uint8_t> *g_input = nullptr;

// Counts output channel values that differ from g_input (render target must be GS_RGBA, w x h).
long long count_changed(gs_texrender_t *tr, uint32_t w, uint32_t h)
{
	long long changed = 0;
	gs_stagesurf_t *stage = gs_stagesurface_create(w, h, GS_RGBA);
	gs_stage_texture(stage, gs_texrender_get_texture(tr));
	uint8_t *mapped = nullptr;
	uint32_t linesize = 0;
	if (g_input && gs_stagesurface_map(stage, &mapped, &linesize)) {
		for (uint32_t y = 0; y < h; ++y)
			for (uint32_t x = 0; x < w * 4; ++x)
				changed += mapped[static_cast<size_t>(y) * linesize + x] !=
					   (*g_input)[static_cast<size_t>(y) * w * 4 + x];
		gs_stagesurface_unmap(stage);
	}
	gs_stagesurface_destroy(stage);
	return changed;
}

double percentile(std::vector<double> v, double p)
{
	std::sort(v.begin(), v.end());
	const size_t i = std::min(v.size() - 1, static_cast<size_t>(p * (v.size() - 1) + 0.5));
	return v[i];
}

void render_once(obs_source_t *src, gs_texrender_t *tr, uint32_t w, uint32_t h)
{
	gs_texrender_reset(tr);
	if (gs_texrender_begin(tr, w, h)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
		obs_source_video_render(src);
		gs_texrender_end(tr);
	}
}

// Counts libobs ticks. Filters may cache their output until the next tick
// (Composite Blur does), so every measured frame waits for a new tick, like a
// real OBS frame.
std::atomic<uint64_t> g_ticks{0};

void on_tick(void *, float)
{
	g_ticks.fetch_add(1);
}

void wait_for_tick()
{
	const uint64_t start = g_ticks.load();
	while (g_ticks.load() == start)
		os_sleep_ms(0);
}

Stats measure(obs_source_t *src, uint32_t w, uint32_t h)
{
	Stats s;
	std::vector<gs_timer_t *> timers(kIterations);
	std::vector<double> cpu_ms(kIterations);

	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_timer_range_t *range = gs_timer_range_create();
	for (auto &t : timers)
		t = gs_timer_create();
	obs_leave_graphics();

	for (int i = 0; i < kWarmup; ++i) {
		wait_for_tick();
		obs_enter_graphics();
		render_once(src, tr, w, h);
		obs_leave_graphics();
	}

	obs_enter_graphics();
	gs_timer_range_begin(range);
	obs_leave_graphics();
	for (int i = 0; i < kIterations; ++i) {
		wait_for_tick();
		obs_enter_graphics();
		const uint64_t t0 = os_gettime_ns();
		gs_timer_begin(timers[i]);
		render_once(src, tr, w, h);
		gs_timer_end(timers[i]);
		cpu_ms[i] = (double)(os_gettime_ns() - t0) / 1e6;
		obs_leave_graphics();
	}
	obs_enter_graphics();
	gs_timer_range_end(range);
	gs_flush();
	s.changed = count_changed(tr, w, h);
	obs_leave_graphics();

	// Wait for the GPU to finish and the queries to resolve.
	bool disjoint = false;
	uint64_t frequency = 0;
	bool ready = false;
	for (int tries = 0; tries < 5000 && !ready; ++tries) {
		obs_enter_graphics();
		ready = gs_timer_range_get_data(range, &disjoint, &frequency);
		obs_leave_graphics();
		if (!ready)
			os_sleep_ms(1);
	}

	std::vector<double> gpu_ms;
	obs_enter_graphics();
	if (ready && !disjoint && frequency > 0) {
		for (gs_timer_t *t : timers) {
			uint64_t ticks = 0;
			if (gs_timer_get_data(t, &ticks))
				gpu_ms.push_back((double)ticks * 1000.0 / (double)frequency);
		}
	}
	for (gs_timer_t *t : timers)
		gs_timer_destroy(t);
	gs_timer_range_destroy(range);
	gs_texrender_destroy(tr);
	obs_leave_graphics();

	if (gpu_ms.size() < kIterations / 2) {
		std::printf("  (GPU timer data unavailable: ready=%d disjoint=%d)\n", ready, disjoint);
		return s;
	}
	s.gpu_median = percentile(gpu_ms, 0.5);
	s.gpu_p95 = percentile(gpu_ms, 0.95);
	s.cpu_median = percentile(cpu_ms, 0.5);
	s.ok = true;
	return s;
}

// Measures `filter_id` with settings from `fill` on the current test image.
// An empty filter id measures the bare source.
Stats run(uint32_t w, uint32_t h, const char *filter_id, const std::function<void(obs_data_t *)> &fill)
{
	obs_source_t *src = obs_source_create_private("nsuite_test_image", "image", nullptr);
	obs_source_t *filter = nullptr;
	if (filter_id && *filter_id) {
		obs_data_t *settings = obs_data_create();
		if (fill)
			fill(settings);
		filter = obs_source_create_private(filter_id, "filter", settings);
		obs_data_release(settings);
		if (!filter) {
			std::printf("  could not create filter %s\n", filter_id);
			obs_source_release(src);
			return Stats{};
		}
		obs_source_filter_add(src, filter);
		// Let the graphics thread tick the new filter a few times first; some
		// filters (Composite Blur) prepare their state in video_tick.
		os_sleep_ms(200);
	}

	const Stats s = measure(src, w, h);

	if (filter) {
		obs_source_filter_remove(src, filter);
		obs_source_release(filter);
	}
	obs_source_release(src);
	return s;
}

// ---- settings --------------------------------------------------------------

// The UID region from the user's Composite Blur crop settings, as fractions:
// left 91.8%, right 1.5%, top 98.3%, bottom 0%.
constexpr double kCropLeft = 91.8, kCropRight = 1.5, kCropTop = 98.3, kCropBottom = 0.0;

std::function<void(obs_data_t *)> nsuite_rects(int count, double width_pct, double height_pct, int blur_radius = 20)
{
	return [=](obs_data_t *s) {
		obs_data_set_int(s, "blur_radius", blur_radius);
		static const char *anchors[] = {"bottom_right", "bottom_left", "top_right", "top_left",
						"bottom",       "top",         "left",      "right"};
		obs_data_set_int(s, "rect_count", count);
		for (int i = 0; i < count; ++i) {
			const std::string k = "rect_" + std::to_string(i + 1) + "_";
			const std::string anchor = anchors[i % 8];
			const auto split = anchor.find('_');
			// "bottom_right" -> y "bottom", x "right"; single words are centered on the other axis.
			const std::string first = anchor.substr(0, split);
			const std::string second = split == std::string::npos ? "" : anchor.substr(split + 1);
			const bool first_is_y = first == "top" || first == "bottom";
			const std::string ay = first_is_y ? first : "center";
			const std::string ax = first_is_y ? (second.empty() ? "center" : second) : first;
			obs_data_set_string(s, (k + "anchor_x").c_str(), ax.c_str());
			obs_data_set_string(s, (k + "anchor_y").c_str(), ay.c_str());
			obs_data_set_string(s, (k + "unit").c_str(), "percent");
			obs_data_set_double(s, (k + "offset_x").c_str(), kCropRight);
			obs_data_set_double(s, (k + "offset_y").c_str(), kCropBottom);
			obs_data_set_double(s, (k + "width").c_str(), width_pct);
			obs_data_set_double(s, (k + "height").c_str(), height_pct);
		}
	};
}

// Composite Blur, area blur with a crop mask over the UID region.
// radius < 0 keeps the plugin default.
std::function<void(obs_data_t *)> composite(int algorithm, double radius, int kawase_passes)
{
	return [=](obs_data_t *s) {
		obs_data_set_int(s, "blur_algorithm", algorithm);
		obs_data_set_int(s, "blur_type", 1);
		obs_data_set_int(s, "effect_mask", 1);
		obs_data_set_double(s, "effect_mask_crop_left", kCropLeft);
		obs_data_set_double(s, "effect_mask_crop_right", kCropRight);
		obs_data_set_double(s, "effect_mask_crop_top", kCropTop);
		obs_data_set_double(s, "effect_mask_crop_bottom", kCropBottom);
		if (radius >= 0)
			obs_data_set_double(s, "radius", radius);
		if (kawase_passes > 0)
			obs_data_set_int(s, "kawase_passes", kawase_passes);
	};
}

void print_list(obs_properties_t *props, const char *key)
{
	obs_property_t *p = obs_properties_get(props, key);
	if (!p)
		return;
	std::printf("  %s:", key);
	const size_t n = obs_property_list_item_count(p);
	for (size_t i = 0; i < n; ++i)
		std::printf(" %lld=%s", obs_property_list_item_int(p, i), obs_property_list_item_name(p, i));
	std::printf("\n");
}

void describe_composite()
{
	obs_data_t *d = obs_get_source_defaults("obs_composite_blur");
	std::printf("Composite Blur defaults: blur_algorithm=%lld blur_type=%lld radius=%g kawase_passes=%lld\n",
		    obs_data_get_int(d, "blur_algorithm"), obs_data_get_int(d, "blur_type"),
		    obs_data_get_double(d, "radius"), obs_data_get_int(d, "kawase_passes"));
	obs_data_release(d);

	// Composite Blur's properties callback needs a live instance (it crashes
	// on obs_get_source_properties with no data), so ask a real filter.
	set_test_image(nullptr, 1920, 1080);
	obs_source_t *src = obs_source_create_private("nsuite_test_image", "image", nullptr);
	obs_source_t *filter = obs_source_create_private("obs_composite_blur", "probe", nullptr);
	obs_source_filter_add(src, filter);
	obs_properties_t *props = obs_source_properties(filter);
	print_list(props, "blur_algorithm");
	print_list(props, "blur_type");
	print_list(props, "effect_mask");
	obs_properties_destroy(props);
	obs_source_filter_remove(src, filter);
	obs_source_release(filter);
	obs_source_release(src);
	set_test_image(nullptr, 0, 0);
}

struct Scenario {
	std::string name;
	const char *filter_id;
	std::function<void(obs_data_t *)> fill;
};

void bench_resolution(uint32_t w, uint32_t h, bool have_composite)
{
	// Scene-like content: gradient plus noise.
	std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
	std::mt19937 rng(1);
	for (uint32_t y = 0; y < h; ++y)
		for (uint32_t x = 0; x < w; ++x) {
			uint8_t *p = &rgba[(static_cast<size_t>(y) * w + x) * 4];
			p[0] = static_cast<uint8_t>(x * 255 / w);
			p[1] = static_cast<uint8_t>(y * 255 / h);
			p[2] = static_cast<uint8_t>(128 + rng() % 64);
			p[3] = 255;
		}
	obs_enter_graphics();
	const uint8_t *data = rgba.data();
	gs_texture_t *tex = gs_texture_create(w, h, GS_RGBA, 1, &data, 0);
	set_test_image(tex, w, h);
	obs_leave_graphics();
	g_input = &rgba;

	const double rw = 100.0 - kCropLeft - kCropRight;
	const double rh = 100.0 - kCropTop - kCropBottom;
	std::printf("\n== %ux%u, UID region %.1f%% x %.1f%% = %.0f x %.0f px\n", w, h, rw, rh, w * rw / 100.0,
		    h * rh / 100.0);

	const char *redact = "nsuite_redact_blur";
	std::vector<Scenario> scenarios = {
		{"redact, UID, blur 20", redact, nsuite_rects(1, rw, rh, 20)},
		{"redact, UID, blur 60", redact, nsuite_rects(1, rw, rh, 60)},

		{"redact, UID, blur 0", redact, nsuite_rects(1, rw, rh, 0)},
		{"redact, 4 UID rects, blur 20", redact, nsuite_rects(4, rw, rh, 20)},
		{"redact, 8 UID rects, blur 20", redact, nsuite_rects(8, rw, rh, 20)},
		{"redact, 30% x 30%, blur 20", redact, nsuite_rects(1, 30.0, 30.0, 20)},
	};
	scenarios.push_back({"region blur, UID, blur 20", "nsuite_region_blur", nsuite_rects(1, rw, rh)});
	if (have_composite) {
		scenarios.push_back({"Composite, your settings (alg 1, default radius)", "obs_composite_blur",
				     composite(1, -1.0, 0)});
		scenarios.push_back({"Composite, alg 1, radius 60", "obs_composite_blur", composite(1, 60.0, 0)});
	}

	const Stats base = run(w, h, "", nullptr);
	std::printf("%-48s %9s %9s %9s %11s %9s\n", "configuration", "GPU med", "GPU p95", "CPU med", "filter GPU",
		    "changed");
	std::printf("%-48s %7.3fms %7.3fms %7.3fms %11s %9lld\n", "no filter (baseline)", base.gpu_median, base.gpu_p95,
		    base.cpu_median, "-", base.changed);
	for (const Scenario &sc : scenarios) {
		const Stats s = run(w, h, sc.filter_id, sc.fill);
		if (!s.ok) {
			std::printf("%-48s   (failed)\n", sc.name.c_str());
			continue;
		}
		std::printf("%-48s %7.3fms %7.3fms %7.3fms %9.3fms %9lld\n", sc.name.c_str(), s.gpu_median, s.gpu_p95,
			    s.cpu_median, s.gpu_median - base.gpu_median, s.changed);
	}

	g_input = nullptr;
	obs_enter_graphics();
	set_test_image(nullptr, 0, 0);
	gs_texture_destroy(tex);
	obs_leave_graphics();
}

} // namespace

int main(int argc, char **argv)
{
	if (argc < 3) {
		std::printf("usage: blur-bench <nsuite.dll> <nsuite data> [<composite.dll> <composite data>]\n");
		return EXIT_FAILURE;
	}
	// High tick rate so waiting for a fresh tick per measured frame is quick.
	if (!start_obs(240))
		return EXIT_FAILURE;
	obs_add_tick_callback(on_tick, nullptr);
	register_test_image_source();
	if (!load_plugin(argv[1], argv[2])) {
		stop_obs();
		return EXIT_FAILURE;
	}
	const bool have_composite = argc >= 5 && load_plugin(argv[3], argv[4]);
	if (have_composite)
		describe_composite();
	else
		std::printf("Composite Blur not loaded; measuring NSuite only.\n");

	std::printf("%d warm-up + %d measured frames per configuration\n", kWarmup, kIterations);
	bench_resolution(2560, 1440, have_composite);
	bench_resolution(3840, 1600, have_composite);

	obs_remove_tick_callback(on_tick, nullptr);
	stop_obs();
	return EXIT_SUCCESS;
}
