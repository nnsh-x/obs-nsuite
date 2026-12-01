// Rectangle blur filters. Algorithm and terms: blur-core.hpp. User guide: docs/blur.md.
//
//   nsuite_redact_blur  "Redact Blur": always masks. Each rectangle is first
//                       repainted from pixels just outside it, so nothing
//                       inside can be recovered. No way to turn that off.
//   nsuite_region_blur  "Blur": ordinary region blur, no masking.
//
// Pipeline per frame (GPU), stages as in blur-core.hpp. The source is
// rendered into `frame` once; then
//   1. masking only, every rectangle first:
//      frame --pull-push over the ring (outside all rects)--> grid
//      --Fill--> frame, drawn over the rectangle only
//   then per rectangle in order:
//   2. frame --Copy--> tex[0]
//   3. tex[0] --Gaussian H--> tex[1] --V--> tex[2]
//   4. Blend(tex[2], tex[0]) --> frame, drawn over the block only
// tex[] are the rectangle's blur buffers (BlockBuffers) and the grid's
// pull-push levels its PyramidBuffers, both shared between rectangles whose
// sizes fit (assign_buffers).
// After stage 1 no pixel inside any rectangle holds original content, and
// stages 2-4 read only the frame after it; that is what makes the result
// independent of the hidden content, also for overlapping or nearby rects.
//
// Fill and Blend write only their rectangle / block, so `frame` stays the
// latest full frame and the next rectangle reads the result of the previous
// ones (as in the CPU reference). Blend cannot read `frame` while drawing into
// it; the frame pixels it needs (the feather band) are in tex[0], a copy.
// History: Blend used to draw the full frame into a second frame buffer for
// every rectangle (ping-pong), copying every pixel outside the block once per
// rectangle. All rectangles used to share one set of work buffers as wide as
// the widest block and as tall as the tallest, so a full-width band plus a
// full-height band took frame-sized RGBA32F buffers (~600 MiB at 4K).

#include "blur-filter.hpp"
#include "blur-core.hpp"
#include "../common/buffer-share.hpp"
#include "../common/render-util.hpp"

#include <obs-module.h>
#include <graphics/vec4.h>
#include <plugin-support.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <vector>

namespace nsuite::blur {
namespace {

// Also the size of the `hidden` array in data/effects/pull-push.effect.
constexpr int kMaxRects = 8;
constexpr int kMaxCoord = 16384;

// Which filter an instance is. Fixed per registered ID, never a setting.
enum class Kind { Redact, Region };

constexpr const char *kRegionNote = "region_note";
constexpr const char *kRectCount = "rect_count";
constexpr const char *kDepth = "depth";
constexpr const char *kBlurRadius = "blur_radius";
constexpr const char *kFeather = "feather";
constexpr const char *kShowOutline = "show_outline";

// Settings keys for rectangle i (0-based): rect_<i+1>_<field>.
struct RectKeys {
	char group[24], anchor_x[24], anchor_y[24], unit[24], unit_prev[24], offset_x[24], offset_y[24], width[24],
		height[24];
};

RectKeys rect_keys(int i)
{
	RectKeys k;
	snprintf(k.group, sizeof(k.group), "rect_%d", i + 1);
	snprintf(k.anchor_x, sizeof(k.anchor_x), "rect_%d_anchor_x", i + 1);
	snprintf(k.anchor_y, sizeof(k.anchor_y), "rect_%d_anchor_y", i + 1);
	snprintf(k.unit, sizeof(k.unit), "rect_%d_unit", i + 1);
	// Hidden: the unit the stored values are in, so a unit change can convert them.
	snprintf(k.unit_prev, sizeof(k.unit_prev), "rect_%d_unit_prev", i + 1);
	snprintf(k.offset_x, sizeof(k.offset_x), "rect_%d_offset_x", i + 1);
	snprintf(k.offset_y, sizeof(k.offset_y), "rect_%d_offset_y", i + 1);
	snprintf(k.width, sizeof(k.width), "rect_%d_width", i + 1);
	snprintf(k.height, sizeof(k.height), "rect_%d_height", i + 1);
	return k;
}

// Horizontal / vertical alignment values stored in settings, in Anchor column /
// row order, with their locale keys.
constexpr const char *kAnchorX[] = {"left", "center", "right"};
constexpr const char *kAnchorY[] = {"top", "center", "bottom"};
constexpr const char *kAnchorXText[] = {"AnchorX.Left", "AnchorX.Center", "AnchorX.Right"};
constexpr const char *kAnchorYText[] = {"AnchorY.Top", "AnchorY.Center", "AnchorY.Bottom"};

int index_of(const char *const (&values)[3], const char *s)
{
	for (int i = 0; i < 3; ++i)
		if (s && strcmp(s, values[i]) == 0)
			return i;
	return 0;
}
constexpr const char *kUnitPx = "px";
constexpr const char *kUnitPercent = "percent";

Unit unit_from_string(const char *s)
{
	return s && strcmp(s, kUnitPercent) == 0 ? Unit::Percent : Unit::Px;
}

struct Settings {
	std::vector<Placement> placements; // resolved against the target size each frame
	Params params;
	bool show_outline = false;
};

// Blur work buffers for the blocks assigned to them, all `size`:
// tex[0] the copied block (kept for Blend), [1] horizontal blur, [2] vertical.
struct BlockBuffers {
	Size size;
	gs_texrender_t *tex[3] = {nullptr, nullptr, nullptr};
};

// Pull-push work buffers for the grids assigned to them; alloc[l] is the
// texture size of level l (index = level; level 0 of pull_* is unused).
struct PyramidBuffers {
	std::vector<Size> alloc;
	std::vector<gs_texrender_t *> pull_color, pull_weight, filled;
};

void destroy_texrenders(std::vector<gs_texrender_t *> &v, size_t from = 0)
{
	for (size_t i = from; i < v.size(); ++i)
		gs_texrender_destroy(v[i]);
	v.resize(std::min(from, v.size()));
}

void destroy_buffers(BlockBuffers &b)
{
	for (gs_texrender_t *&tr : b.tex) {
		gs_texrender_destroy(tr);
		tr = nullptr;
	}
}

void destroy_buffers(PyramidBuffers &p)
{
	destroy_texrenders(p.pull_color);
	destroy_texrenders(p.pull_weight);
	destroy_texrenders(p.filled);
}

struct Filter {
	obs_source_t *context = nullptr;
	Kind kind = Kind::Redact;

	gs_effect_t *region_effect = nullptr;
	gs_effect_t *blur_effect = nullptr;
	gs_effect_t *pull_push_effect = nullptr;

	// The latest full frame; Blend updates it in place, block by block.
	gs_texrender_t *frame = nullptr;
	// Work buffers, shared between rectangles whose sizes fit (see
	// assign_buffers). One BlockBuffers per distinct block size class, one
	// PyramidBuffers per distinct grid size class.
	std::vector<BlockBuffers> block_buffers;
	std::vector<PyramidBuffers> pyramid_buffers;

	std::mutex mutex;
	Settings settings;

	bool logged_failure = false; // render thread only: log a render failure once
};

Settings read_settings(obs_data_t *data, Kind kind)
{
	Settings s;
	const int count = std::clamp(static_cast<int>(obs_data_get_int(data, kRectCount)), 0, kMaxRects);
	for (int i = 0; i < count; ++i) {
		const RectKeys k = rect_keys(i);
		Placement p;
		const int col = index_of(kAnchorX, obs_data_get_string(data, k.anchor_x));
		const int row = index_of(kAnchorY, obs_data_get_string(data, k.anchor_y));
		p.anchor = static_cast<Anchor>(row * 3 + col);
		p.unit = unit_from_string(obs_data_get_string(data, k.unit));
		p.offset_x = obs_data_get_double(data, k.offset_x);
		p.offset_y = obs_data_get_double(data, k.offset_y);
		p.width = obs_data_get_double(data, k.width);
		p.height = obs_data_get_double(data, k.height);
		s.placements.push_back(p);
	}
	// Masking comes from the filter kind only, never from a setting.
	s.params.masking = kind == Kind::Redact;
	s.params.depth = static_cast<int>(obs_data_get_int(data, kDepth));
	s.params.blur_radius = static_cast<int>(obs_data_get_int(data, kBlurRadius));
	s.params.feather = static_cast<int>(obs_data_get_int(data, kFeather));
	s.show_outline = obs_data_get_bool(data, kShowOutline);
	return s;
}

// ---- rendering -------------------------------------------------------------

void set_float(gs_effect_t *e, const char *name, float v)
{
	gs_effect_set_float(gs_effect_get_param_by_name(e, name), v);
}

void set_int(gs_effect_t *e, const char *name, int v)
{
	gs_effect_set_int(gs_effect_get_param_by_name(e, name), v);
}

void set_vec2(gs_effect_t *e, const char *name, float x, float y)
{
	struct vec2 v;
	vec2_set(&v, x, y);
	gs_effect_set_vec2(gs_effect_get_param_by_name(e, name), &v);
}

void set_vec4(gs_effect_t *e, const char *name, const Rect &r)
{
	struct vec4 v;
	vec4_set(&v, (float)r.x0, (float)r.y0, (float)r.x1, (float)r.y1);
	gs_effect_set_vec4(gs_effect_get_param_by_name(e, name), &v);
}

void set_texture(gs_effect_t *e, const char *name, gs_texture_t *tex)
{
	gs_effect_set_texture(gs_effect_get_param_by_name(e, name), tex);
}

// Draws a w x h quad at the origin of a target that is tw x th.
void draw_region(gs_effect_t *effect, const char *tech, uint32_t tw, uint32_t th, uint32_t w, uint32_t h)
{
	gs_ortho(0.0f, (float)tw, 0.0f, (float)th, -100.0f, 100.0f);
	while (gs_effect_loop(effect, tech))
		gs_draw_sprite(nullptr, 0, w, h);
}

// Draws the filter output as opaque black, cx x cy, in the caller's transform
// (like draw_filter_output).
void draw_black_output(uint32_t cx, uint32_t cy)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	struct vec4 black;
	vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &black);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(nullptr, 0, cx, cy);
}

// Draws the quad of rectangle `r` in a target that is tw x th, covering only
// those pixels. Returns false if nothing was drawn (gs_effect_loop refused:
// technique not found, or another effect active).
bool draw_region_at(gs_effect_t *effect, const char *tech, uint32_t tw, uint32_t th, const Rect &r)
{
	gs_ortho(0.0f, (float)tw, 0.0f, (float)th, -100.0f, 100.0f);
	gs_matrix_push();
	gs_matrix_translate3f((float)r.x0, (float)r.y0, 0.0f);
	bool drawn = false;
	while (gs_effect_loop(effect, tech)) {
		gs_draw_sprite(nullptr, 0, (uint32_t)r.width(), (uint32_t)r.height());
		drawn = true;
	}
	gs_matrix_pop();
	return drawn;
}

// Fills rectangle `r` of a target that is tw x th with opaque black. Returns
// false if nothing was drawn.
bool draw_black_at(uint32_t tw, uint32_t th, const Rect &r)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	struct vec4 black;
	vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &black);
	return draw_region_at(solid, "Solid", tw, th, r);
}

void draw_outlines(const std::vector<Rect> &rects)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	struct vec4 color;
	vec4_set(&color, 1.0f, 0.0f, 0.0f, 1.0f);
	gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &color);

	auto bar = [](int x, int y, int w, int h) {
		if (w <= 0 || h <= 0)
			return;
		gs_matrix_push();
		gs_matrix_translate3f((float)x, (float)y, 0.0f);
		gs_draw_sprite(nullptr, 0, (uint32_t)w, (uint32_t)h);
		gs_matrix_pop();
	};

	while (gs_effect_loop(solid, "Solid")) {
		for (const Rect &r : rects) {
			const int t = std::min({2, r.width(), r.height()});
			bar(r.x0, r.y0, r.width(), t);
			bar(r.x0, r.y1 - t, r.width(), t);
			bar(r.x0, r.y0, t, r.height());
			bar(r.x1 - t, r.y0, t, r.height());
		}
	}
}

// Level sizes of the pull-push pyramid over `grid`, whose unknown pixels lie
// within the rectangle `hole` (frame pixels, see hole_bounds).
//
// The pyramid stops at the first level with no unknown pixel left: weights
// are 0 or 1 at every level, so there every weight is 1, Push returns that
// level's own color and coarser levels never reach the result. The output is
// identical to a pyramid down to 1x1 (as in the CPU reference) with fewer
// passes.
//
// The unknown pixels of a rectangular hole form a rectangle in every level: a
// coarse pixel is unknown only if all of its 2x2 children are, which works per
// axis. With several rects the unknown pixels are only a subset of `hole`, and
// stay a subset at every level (the rule is monotone), so the pyramid may be a
// level or two longer than needed but never too short.
std::vector<Size> pyramid_sizes(const Rect &grid, const Rect &hole)
{
	std::vector<Size> sizes{{grid.width(), grid.height()}};
	int hx0 = hole.x0 - grid.x0, hx1 = hole.x1 - grid.x0;
	int hy0 = hole.y0 - grid.y0, hy1 = hole.y1 - grid.y0;

	// Next level's hole on one axis of `n` pixels. A last coarse pixel with a
	// single child (n odd) is unknown when that child is.
	auto shrink = [](int &h0, int &h1, int n) {
		h0 = (h0 + 1) / 2;
		h1 = (h1 == n && n % 2 == 1) ? (n + 1) / 2 : h1 / 2;
	};

	while (hx0 < hx1 && hy0 < hy1 && (sizes.back().w > 1 || sizes.back().h > 1)) {
		const Size s = sizes.back();
		shrink(hx0, hx1, s.w);
		shrink(hy0, hy1, s.h);
		sizes.push_back({(s.w + 1) / 2, (s.h + 1) / 2});
	}
	return sizes;
}

Rect pull_push_grid(const Rect &r, int depth, int cx, int cy)
{
	Rect g{r.x0 - depth, r.y0 - depth, r.x1 + depth, r.y1 + depth};
	clip_rect(g, cx, cy);
	return g;
}

bool in_rect(const Rect &r, int x, int y)
{
	return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
}

// Whether `rects` cover every pixel of `area` (then the grid has no ring).
// The rects' edges split `area` into cells that are each inside a rect or
// not as a whole, so one pixel per cell decides.
bool covers(const std::vector<Rect> &rects, const Rect &area)
{
	std::vector<int> xs{area.x0, area.x1}, ys{area.y0, area.y1};
	for (const Rect &r : rects) {
		for (int x : {r.x0, r.x1})
			if (x > area.x0 && x < area.x1)
				xs.push_back(x);
		for (int y : {r.y0, r.y1})
			if (y > area.y0 && y < area.y1)
				ys.push_back(y);
	}
	std::sort(xs.begin(), xs.end());
	std::sort(ys.begin(), ys.end());
	for (size_t i = 0; i + 1 < xs.size(); ++i)
		for (size_t j = 0; j + 1 < ys.size(); ++j) {
			if (xs[i] == xs[i + 1] || ys[j] == ys[j + 1])
				continue;
			bool inside = false;
			for (const Rect &r : rects)
				inside = inside || in_rect(r, xs[i], ys[j]);
			if (!inside)
				return false;
		}
	return true;
}

// Bounding rectangle of the grid's unknown pixels (those in the hidden area).
Rect hole_bounds(const std::vector<Rect> &rects, const Rect &grid)
{
	Rect hole{grid.x1, grid.y1, grid.x0, grid.y0};
	for (const Rect &r : rects) {
		const Rect part{std::max(r.x0, grid.x0), std::max(r.y0, grid.y0), std::min(r.x1, grid.x1),
				std::min(r.y1, grid.y1)};
		if (part.empty())
			continue;
		hole.x0 = std::min(hole.x0, part.x0);
		hole.y0 = std::min(hole.y0, part.y0);
		hole.x1 = std::max(hole.x1, part.x1);
		hole.y1 = std::max(hole.y1, part.y1);
	}
	return hole;
}

gs_texrender_t *level_texrender(std::vector<gs_texrender_t *> &v, size_t level, enum gs_color_format format)
{
	if (v.size() <= level)
		v.resize(level + 1, nullptr);
	return ensure_texrender(v[level], format);
}

// Runs pull-push over grid `g` with the pixels of `hidden` unknown and returns
// the filled level 0 (grid sized, grid-local coords). `sizes` are the level
// sizes from pyramid_sizes; `bufs` holds the textures, `bufs.alloc` their size
// per level (at least `sizes`, shared with other grids that fit).
gs_texture_t *run_pull_push(Filter *f, PyramidBuffers &bufs, gs_texture_t *frame_tex, const std::vector<Rect> &hidden,
			    const Rect &g, const std::vector<Size> &sizes)
{
	gs_effect_t *e = f->pull_push_effect;
	const std::vector<Size> &alloc = bufs.alloc;
	const size_t n = sizes.size();

	struct vec4 hidden_vals[kMaxRects] = {};
	for (size_t i = 0; i < hidden.size() && i < (size_t)kMaxRects; ++i)
		vec4_set(&hidden_vals[i], (float)hidden[i].x0, (float)hidden[i].y0, (float)hidden[i].x1,
			 (float)hidden[i].y1);
	const int hidden_count = (int)std::min(hidden.size(), (size_t)kMaxRects);

	// gs_technique_end() clears every effect parameter, so all of them are set
	// again before each draw. D3D11 also refuses to draw while any texture the
	// shader references is unset (even on an untaken branch), so unused texture
	// slots get the frame.
	auto set_params = [&](size_t fine, gs_texture_t *fine_color, gs_texture_t *fine_weight, gs_texture_t *coarse) {
		set_texture(e, "image", frame_tex);
		gs_effect_set_val(gs_effect_get_param_by_name(e, "hidden"), hidden_vals, sizeof(hidden_vals));
		set_int(e, "hidden_count", hidden_count);
		set_vec4(e, "grid", g);
		set_int(e, "fine_is_frame", fine == 0 ? 1 : 0);
		set_texture(e, "fine_color", fine_color ? fine_color : frame_tex);
		set_texture(e, "fine_weight", fine_weight ? fine_weight : frame_tex);
		set_texture(e, "coarse", coarse ? coarse : frame_tex);
		set_vec2(e, "fine_size", (float)sizes[fine].w, (float)sizes[fine].h);
		set_vec2(e, "coarse_size", (float)sizes[fine + 1].w, (float)sizes[fine + 1].h);
	};
	auto level_tex = [](std::vector<gs_texrender_t *> &v, size_t l) {
		return l == 0 ? nullptr : gs_texrender_get_texture(v[l]);
	};

	// Pull: level l from level l - 1.
	for (size_t l = 1; l < n; ++l) {
		gs_texrender_t *color = level_texrender(bufs.pull_color, l, GS_RGBA32F);
		if (!gs_texrender_begin(color, alloc[l].w, alloc[l].h))
			return nullptr;
		set_params(l - 1, level_tex(bufs.pull_color, l - 1), level_tex(bufs.pull_weight, l - 1), nullptr);
		draw_region(e, "PullColor", alloc[l].w, alloc[l].h, sizes[l].w, sizes[l].h);
		gs_texrender_end(color);

		gs_texrender_t *weight = level_texrender(bufs.pull_weight, l, GS_R32F);
		if (!gs_texrender_begin(weight, alloc[l].w, alloc[l].h))
			return nullptr;
		set_params(l - 1, level_tex(bufs.pull_color, l - 1), level_tex(bufs.pull_weight, l - 1), nullptr);
		draw_region(e, "PullWeight", alloc[l].w, alloc[l].h, sizes[l].w, sizes[l].h);
		gs_texrender_end(weight);
	}

	// Push: filled level l from filled level l + 1 (the top level is its pull result).
	for (size_t l = n - 1; l-- > 0;) {
		gs_texrender_t *coarse = l + 1 == n - 1 ? bufs.pull_color[l + 1] : bufs.filled[l + 1];
		gs_texrender_t *out = level_texrender(bufs.filled, l, GS_RGBA32F);
		if (!gs_texrender_begin(out, alloc[l].w, alloc[l].h))
			return nullptr;
		set_params(l, level_tex(bufs.pull_color, l), level_tex(bufs.pull_weight, l),
			   gs_texrender_get_texture(coarse));
		draw_region(e, "Push", alloc[l].w, alloc[l].h, sizes[l].w, sizes[l].h);
		gs_texrender_end(out);
	}
	return gs_texrender_get_texture(bufs.filled[0]);
}

// Makes `v` hold exactly `count` buffer sets (destroying the rest, so VRAM
// shrinks when rectangles are removed or start sharing).
template<typename Buffers> void resize_buffers(std::vector<Buffers> &v, size_t count)
{
	for (size_t i = count; i < v.size(); ++i)
		destroy_buffers(v[i]);
	v.resize(count);
}

void filter_render(void *data, gs_effect_t *)
{
	auto *f = static_cast<Filter *>(data);

	Settings s;
	{
		std::lock_guard<std::mutex> lock(f->mutex);
		s = f->settings;
	}

	obs_source_t *target = obs_filter_get_target(f->context);
	const uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	const uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (cx == 0 || cy == 0) {
		obs_source_skip_video_filter(f->context);
		return;
	}

	// When rendering cannot finish: Blur passes the source through; Redact
	// Blur must never show a frame whose rectangles are not all filled, so it
	// covers the whole source with opaque black instead (fail closed).
	auto fail = [&](const char *what) {
		if (!f->logged_failure) {
			obs_log(LOG_WARNING, "%s: %s; %s", obs_source_get_name(f->context), what,
				s.params.masking ? "showing black instead of the source" : "passing the source through");
			f->logged_failure = true;
		}
		if (s.params.masking)
			draw_black_output(cx, cy);
		else
			obs_source_skip_video_filter(f->context);
	};
	if (!f->region_effect || !f->blur_effect) {
		fail("effect not loaded");
		return;
	}

	std::vector<Rect> rects;
	for (const Placement &placement : s.placements) {
		Rect r = resolve(placement, (int)cx, (int)cy);
		if (clip_rect(r, (int)cx, (int)cy))
			rects.push_back(r);
	}
	if (rects.empty()) {
		// Nothing to hide: release the work buffers of earlier rectangles.
		resize_buffers(f->block_buffers, 0);
		resize_buffers(f->pyramid_buffers, 0);
		obs_source_skip_video_filter(f->context);
		return;
	}

	// Blur work buffers: rectangles whose blocks fit in another's share its
	// buffers. Sizes change only with the settings or the source size, so the
	// textures are normally reused frame to frame.
	std::vector<Rect> blocks;
	std::vector<Size> block_sizes;
	for (const Rect &r : rects) {
		blocks.push_back(block_for(r, s.params.feather, (int)cx, (int)cy));
		block_sizes.push_back({blocks.back().width(), blocks.back().height()});
	}
	std::vector<Size> block_buffer_sizes;
	const std::vector<size_t> block_buffer_of = assign_buffers(block_sizes, block_buffer_sizes);
	resize_buffers(f->block_buffers, block_buffer_sizes.size());
	for (size_t j = 0; j < block_buffer_sizes.size(); ++j)
		f->block_buffers[j].size = block_buffer_sizes[j];

	const enum gs_color_space space = filter_color_space(f->context);
	const enum gs_color_format format = gs_get_format_from_space(space);
	// SDR (8-bit) frames: the fill is rounded to 8 bits like the stored values,
	// as in the CPU reference. HDR (16F) frames: processed as is, no rounding.
	const float quantize = format == GS_RGBA ? 255.0f : 0.0f;

	if (!render_filter_target(f->context, ensure_texrender(f->frame, format), cx, cy, space)) {
		fail("cannot render the source into a texture");
		return;
	}

	gs_effect_t *re = f->region_effect;
	gs_effect_t *be = f->blur_effect;
	gs_texture_t *frame_tex = gs_texrender_get_texture(f->frame);

	// Stage 1 inputs per rectangle (masking only). Pull-push buffers are
	// shared like the blur buffers, by grid size: a grid that fits in another
	// fits at every level (each level halves both), so a shared buffer set is
	// sized per level to the largest of its grids. assign_buffers compares
	// level-0 areas only, so its one-set cap is approximate for pyramids (level
	// rounding and texture formats can make splitting a few KB larger for
	// small grids); it still prevents frame-sized buffers.
	struct Fill {
		Rect grid;
		bool has_ring = false;
		std::vector<Size> sizes;
		size_t buffers = 0;
	};
	std::vector<Fill> fills;
	if (s.params.masking) {
		if (!f->pull_push_effect) {
			fail("effect not loaded");
			return;
		}
		std::vector<size_t> with_ring;
		std::vector<Size> grid_sizes;
		for (const Rect &r : rects) {
			Fill fill;
			fill.grid = pull_push_grid(r, s.params.depth, (int)cx, (int)cy);
			// No ring when the hidden area covers the grid: nothing to read, so
			// the rectangle becomes opaque black like in the CPU reference.
			fill.has_ring = !covers(rects, fill.grid);
			if (fill.has_ring) {
				fill.sizes = pyramid_sizes(fill.grid, hole_bounds(rects, fill.grid));
				with_ring.push_back(fills.size());
				grid_sizes.push_back(fill.sizes[0]);
			}
			fills.push_back(std::move(fill));
		}
		std::vector<Size> grid_buffer_sizes;
		const std::vector<size_t> grid_buffer_of = assign_buffers(grid_sizes, grid_buffer_sizes);
		resize_buffers(f->pyramid_buffers, grid_buffer_sizes.size());
		for (PyramidBuffers &bufs : f->pyramid_buffers)
			bufs.alloc.clear();
		for (size_t k = 0; k < with_ring.size(); ++k) {
			Fill &fill = fills[with_ring[k]];
			fill.buffers = grid_buffer_of[k];
			std::vector<Size> &alloc = f->pyramid_buffers[fill.buffers].alloc;
			if (alloc.size() < fill.sizes.size())
				alloc.resize(fill.sizes.size());
			for (size_t l = 0; l < fill.sizes.size(); ++l) {
				alloc[l].w = std::max(alloc[l].w, fill.sizes[l].w);
				alloc[l].h = std::max(alloc[l].h, fill.sizes[l].h);
			}
		}
		// Levels no grid of a buffer set reaches any more.
		for (PyramidBuffers &bufs : f->pyramid_buffers) {
			destroy_texrenders(bufs.pull_color, bufs.alloc.size());
			destroy_texrenders(bufs.pull_weight, bufs.alloc.size());
			destroy_texrenders(bufs.filled, bufs.alloc.size());
		}
	} else {
		resize_buffers(f->pyramid_buffers, 0);
	}

	// Whether stage 1 filled every rectangle; until then the frame may still
	// hold original content inside them.
	bool filled = true;
	{
		InternalPassState state;

		// 1. Fill every rectangle, in place into the frame, before any blur.
		//    Each pull-push reads only pixels outside the hidden area, which
		//    no Fill writes.
		for (size_t i = 0; i < fills.size(); ++i) {
			const Rect &r = rects[i];
			const Fill &fill = fills[i];
			gs_texture_t *grid_tex = nullptr;
			if (fill.has_ring) {
				grid_tex = run_pull_push(f, f->pyramid_buffers[fill.buffers], frame_tex, rects, fill.grid,
							 fill.sizes);
				if (!grid_tex) {
					filled = false;
					break;
				}
			}
			gs_texrender_reset(f->frame);
			if (!gs_texrender_begin_with_color_space(f->frame, cx, cy, space)) {
				filled = false;
				break;
			}
			bool drawn;
			if (grid_tex) {
				set_texture(re, "grid_tex", grid_tex);
				set_vec4(re, "rect", r);
				set_vec4(re, "grid", fill.grid);
				set_float(re, "quantize", quantize);
				drawn = draw_region_at(re, "Fill", cx, cy, r);
			} else {
				drawn = draw_black_at(cx, cy, r);
			}
			gs_texrender_end(f->frame);
			if (!drawn) {
				filled = false;
				break;
			}
		}

		// Stages 2-4 only read the frame after stage 1, so if one of them
		// fails the frame is still safe to show (some blocks just unblurred).
		for (size_t i = 0; i < rects.size(); ++i) {
			if (!filled)
				break;
			const Rect &r = rects[i];
			const Rect &b = blocks[i];
			const uint32_t bw = (uint32_t)b.width();
			const uint32_t bh = (uint32_t)b.height();
			BlockBuffers &bufs = f->block_buffers[block_buffer_of[i]];
			const uint32_t tw = (uint32_t)bufs.size.w;
			const uint32_t th = (uint32_t)bufs.size.h;

			// 2. Copy the block from the frame.
			gs_texrender_t *dst = ensure_texrender(bufs.tex[0], GS_RGBA32F);
			if (!gs_texrender_begin(dst, tw, th))
				break;
			set_texture(re, "image", frame_tex);
			set_vec4(re, "block", b);
			draw_region(re, "Copy", tw, th, bw, bh);
			gs_texrender_end(dst);

			// 3. Blur: Gaussian, horizontal (tex[0] -> tex[1]) then vertical
			//    (tex[1] -> tex[2]), reading only step 2's output. tex[0] is
			//    kept for Blend.
			int blurred = 0;
			if (s.params.blur_radius > 0) {
				for (int pass = 0; pass < 2; ++pass) {
					gs_texture_t *in = gs_texrender_get_texture(bufs.tex[pass]);
					dst = ensure_texrender(bufs.tex[pass + 1], GS_RGBA32F);
					if (!gs_texrender_begin(dst, tw, th))
						break;
					set_texture(be, "image", in);
					set_vec2(be, "region_size", (float)bw, (float)bh);
					const bool horizontal = pass == 0;
					set_vec2(be, "direction", horizontal ? 1.0f : 0.0f, horizontal ? 0.0f : 1.0f);
					set_int(be, "radius", s.params.blur_radius);
					draw_region(be, "Draw", tw, th, bw, bh);
					gs_texrender_end(dst);
					blurred = pass + 1;
				}
			}

			// 4. Blend: the block only, in place into the frame. Pixels outside
			//    the block keep the latest frame's values.
			dst = f->frame;
			gs_texrender_reset(dst);
			if (!gs_texrender_begin_with_color_space(dst, cx, cy, space))
				break;
			set_texture(re, "blurred", gs_texrender_get_texture(bufs.tex[blurred]));
			set_texture(re, "prepared", gs_texrender_get_texture(bufs.tex[0]));
			set_vec4(re, "rect", r);
			set_vec4(re, "block", b);
			set_int(re, "feather", s.params.feather);
			draw_region_at(re, "Blend", cx, cy, b);
			gs_texrender_end(dst);
		}
	}

	if (!filled) {
		fail("filling a rectangle failed");
		return;
	}
	draw_filter_output(frame_tex, cx, cy);

	if (s.show_outline)
		draw_outlines(rects);
}

// ---- OBS callbacks ---------------------------------------------------------

const char *redact_get_name(void *)
{
	return obs_module_text("RedactBlur");
}

const char *region_get_name(void *)
{
	return obs_module_text("RegionBlur");
}

void filter_update(void *data, obs_data_t *settings)
{
	auto *f = static_cast<Filter *>(data);
	Settings s = read_settings(settings, f->kind);
	std::lock_guard<std::mutex> lock(f->mutex);
	f->settings = std::move(s);
}

// Effect file contract versions this filter expects (`effect_version` in each
// file). Raise one together with the file when inputs, techniques or their
// meaning change.
constexpr int kRegionBlurEffectVersion = 1;
constexpr int kGaussianBlurEffectVersion = 1;
constexpr int kPullPushEffectVersion = 1;

// Keeps `effect` only if it declares contract `version` and has every
// technique and parameter the filter uses; otherwise logs and destroys it
// (sets it to nullptr). Names alone are not enough: an older file can have
// them all with other meanings, and D3D11 drops a draw with unset inputs
// without telling the caller.
void require_effect(gs_effect_t *&effect, const char *path, int version,
		    std::initializer_list<const char *> techniques, std::initializer_list<const char *> params)
{
	if (!effect)
		return;
	auto complete = [&] {
		gs_eparam_t *version_param = gs_effect_get_param_by_name(effect, "effect_version");
		int found = -1;
		if (version_param && gs_effect_get_default_val_size(version_param) == sizeof(int)) {
			void *val = gs_effect_get_default_val(version_param);
			std::memcpy(&found, val, sizeof(int));
			bfree(val);
		}
		if (found != version) {
			obs_log(LOG_ERROR, "%s: effect_version %d, expected %d (file from another version?)", path,
				found, version);
			return false;
		}
		for (const char *name : techniques)
			if (!gs_effect_get_technique(effect, name)) {
				obs_log(LOG_ERROR, "%s: technique %s not found", path, name);
				return false;
			}
		for (const char *name : params)
			if (!gs_effect_get_param_by_name(effect, name)) {
				obs_log(LOG_ERROR, "%s: parameter %s not found", path, name);
				return false;
			}
		return true;
	};
	if (complete())
		return;
	obs_enter_graphics();
	gs_effect_destroy(effect);
	obs_leave_graphics();
	effect = nullptr;
}

void *filter_create(obs_data_t *settings, obs_source_t *context, Kind kind)
{
	auto *f = new Filter();
	f->context = context;
	f->kind = kind;
	f->region_effect = load_module_effect("effects/region-blur.effect");
	f->blur_effect = load_module_effect("effects/gaussian-blur.effect");
	f->pull_push_effect = load_module_effect("effects/pull-push.effect");
	// An effect file from another version may compile and still lack a
	// technique (gs_effect_loop then draws nothing), lack a parameter, or
	// expect other inputs. Treat that like a missing effect, so Redact Blur
	// fails closed.
	require_effect(f->region_effect, "effects/region-blur.effect", kRegionBlurEffectVersion,
		       {"Fill", "Copy", "Blend"},
		       {"image", "grid_tex", "blurred", "prepared", "rect", "block", "grid", "feather", "quantize"});
	require_effect(f->blur_effect, "effects/gaussian-blur.effect", kGaussianBlurEffectVersion, {"Draw"},
		       {"image", "region_size", "direction", "radius"});
	require_effect(f->pull_push_effect, "effects/pull-push.effect", kPullPushEffectVersion,
		       {"PullColor", "PullWeight", "Push"},
		       {"image", "fine_color", "fine_weight", "coarse", "hidden", "hidden_count", "grid", "fine_size",
			"coarse_size", "fine_is_frame"});
	filter_update(f, settings);
	return f;
}

void *redact_create(obs_data_t *settings, obs_source_t *context)
{
	return filter_create(settings, context, Kind::Redact);
}

void *region_create(obs_data_t *settings, obs_source_t *context)
{
	return filter_create(settings, context, Kind::Region);
}

void filter_destroy(void *data)
{
	auto *f = static_cast<Filter *>(data);
	obs_enter_graphics();
	gs_effect_destroy(f->region_effect);
	gs_effect_destroy(f->blur_effect);
	gs_effect_destroy(f->pull_push_effect);
	gs_texrender_destroy(f->frame);
	resize_buffers(f->block_buffers, 0);
	resize_buffers(f->pyramid_buffers, 0);
	obs_leave_graphics();
	delete f;
}

void filter_defaults(obs_data_t *settings)
{
	const Params p;
	obs_data_set_default_int(settings, kRectCount, 1);
	for (int i = 0; i < kMaxRects; ++i) {
		const RectKeys k = rect_keys(i);
		obs_data_set_default_string(settings, k.anchor_x, kAnchorX[0]);
		obs_data_set_default_string(settings, k.anchor_y, kAnchorY[0]);
		obs_data_set_default_string(settings, k.unit, kUnitPx);
		obs_data_set_default_string(settings, k.unit_prev, kUnitPx);
		obs_data_set_default_double(settings, k.offset_x, 0.0);
		obs_data_set_default_double(settings, k.offset_y, 0.0);
		obs_data_set_default_double(settings, k.width, 200.0);
		obs_data_set_default_double(settings, k.height, 60.0);
	}
	obs_data_set_default_int(settings, kDepth, p.depth);
	obs_data_set_default_int(settings, kBlurRadius, p.blur_radius);
	obs_data_set_default_int(settings, kFeather, p.feather);
	obs_data_set_default_bool(settings, kShowOutline, false);
}

bool rect_count_modified(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	const int count = static_cast<int>(obs_data_get_int(settings, kRectCount));
	for (int i = 0; i < kMaxRects; ++i)
		obs_property_set_visible(obs_properties_get(props, rect_keys(i).group), i < count);
	return true;
}

void set_unit_limits(obs_properties_t *props, const RectKeys &k, bool percent)
{
	const char *suffix = percent ? " %" : " px";
	const double step = percent ? 0.01 : 1.0;
	const double max_offset = percent ? 100.0 : kMaxCoord;
	const double max_size = percent ? 100.0 : kMaxCoord;

	for (const char *key : {k.offset_x, k.offset_y}) {
		obs_property_t *p = obs_properties_get(props, key);
		obs_property_float_set_limits(p, -max_offset, max_offset, step);
		obs_property_float_set_suffix(p, suffix);
	}
	for (const char *key : {k.width, k.height}) {
		obs_property_t *p = obs_properties_get(props, key);
		obs_property_float_set_limits(p, 0.0, max_size, step);
		obs_property_float_set_suffix(p, suffix);
	}
}

// Unit changed: convert the stored values so the rectangle stays where it is,
// then update the suffix and limits. Also runs when the dialog opens.
bool unit_modified(void *priv, obs_properties_t *props, obs_property_t *property, obs_data_t *settings)
{
	int index = 0;
	if (sscanf(obs_property_name(property), "rect_%d_unit", &index) != 1 || index < 1 || index > kMaxRects)
		return false;
	const RectKeys k = rect_keys(index - 1);

	const char *unit = obs_data_get_string(settings, k.unit);
	const bool percent = unit_from_string(unit) == Unit::Percent;

	if (strcmp(unit, obs_data_get_string(settings, k.unit_prev)) != 0) {
		auto *f = static_cast<Filter *>(priv);
		obs_source_t *target = f ? obs_filter_get_target(f->context) : nullptr;
		const double fw = target ? (double)obs_source_get_base_width(target) : 0.0;
		const double fh = target ? (double)obs_source_get_base_height(target) : 0.0;

		// Without a frame size the values are kept and reinterpreted.
		if (fw > 0.0 && fh > 0.0) {
			auto convert = [&](const char *key, double extent) {
				const double v = obs_data_get_double(settings, key);
				obs_data_set_double(settings, key,
						    percent ? v * 100.0 / extent : std::round(v * extent / 100.0));
			};
			convert(k.offset_x, fw);
			convert(k.width, fw);
			convert(k.offset_y, fh);
			convert(k.height, fh);
		}
		obs_data_set_string(settings, k.unit_prev, unit);
	}

	set_unit_limits(props, k, percent);
	return true;
}

obs_properties_t *filter_properties(void *data, Kind kind)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	if (kind == Kind::Region) {
		p = obs_properties_add_text(props, kRegionNote, obs_module_text("RegionBlur.Note"), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, OBS_TEXT_INFO_WARNING);
	}

	p = obs_properties_add_int(props, kRectCount, obs_module_text("RectCount"), 0, kMaxRects, 1);
	obs_property_set_modified_callback(p, rect_count_modified);

	for (int i = 0; i < kMaxRects; ++i) {
		const RectKeys k = rect_keys(i);
		obs_properties_t *group = obs_properties_create();

		// Order: unit, alignments (x, y), offsets (x, y), size.
		p = obs_properties_add_list(group, k.unit, obs_module_text("Unit"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, obs_module_text("Unit.Px"), kUnitPx);
		obs_property_list_add_string(p, obs_module_text("Unit.Percent"), kUnitPercent);
		obs_property_set_long_description(p, obs_module_text("Unit.Description"));
		obs_property_set_modified_callback2(p, unit_modified, data);

		p = obs_properties_add_list(group, k.anchor_x, obs_module_text("AnchorX"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		for (int a = 0; a < 3; ++a)
			obs_property_list_add_string(p, obs_module_text(kAnchorXText[a]), kAnchorX[a]);
		obs_property_set_long_description(p, obs_module_text("AnchorX.Description"));
		p = obs_properties_add_list(group, k.anchor_y, obs_module_text("AnchorY"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		for (int a = 0; a < 3; ++a)
			obs_property_list_add_string(p, obs_module_text(kAnchorYText[a]), kAnchorY[a]);
		obs_property_set_long_description(p, obs_module_text("AnchorY.Description"));

		p = obs_properties_add_float(group, k.offset_x, obs_module_text("OffsetX"), -kMaxCoord, kMaxCoord, 1.0);
		obs_property_set_long_description(p, obs_module_text("OffsetX.Description"));
		p = obs_properties_add_float(group, k.offset_y, obs_module_text("OffsetY"), -kMaxCoord, kMaxCoord, 1.0);
		obs_property_set_long_description(p, obs_module_text("OffsetY.Description"));
		obs_properties_add_float(group, k.width, obs_module_text("Width"), 0.0, kMaxCoord, 1.0);
		obs_properties_add_float(group, k.height, obs_module_text("Height"), 0.0, kMaxCoord, 1.0);
		set_unit_limits(group, k, false);

		char label[64];
		snprintf(label, sizeof(label), "%s %d", obs_module_text("Rect"), i + 1);
		obs_properties_add_group(props, k.group, label, OBS_GROUP_NORMAL, group);
	}

	if (kind == Kind::Redact) {
		p = obs_properties_add_int_slider(props, kDepth, obs_module_text("Depth"), 1, 16, 1);
		obs_property_int_set_suffix(p, " px");
		obs_property_set_long_description(p, obs_module_text("Depth.Description"));
	}

	p = obs_properties_add_int_slider(props, kBlurRadius, obs_module_text("BlurRadius"), 0, 200, 1);
	obs_property_int_set_suffix(p, " px");
	obs_property_set_long_description(p, obs_module_text("BlurRadius.Description"));

	p = obs_properties_add_int_slider(props, kFeather, obs_module_text("Feather"), 0, 64, 1);
	obs_property_int_set_suffix(p, " px");
	obs_property_set_long_description(p, obs_module_text("Feather.Description"));

	p = obs_properties_add_bool(props, kShowOutline, obs_module_text("ShowOutline"));
	obs_property_set_long_description(p, obs_module_text("ShowOutline.Description"));

	return props;
}

obs_properties_t *redact_properties(void *data)
{
	return filter_properties(data, Kind::Redact);
}

obs_properties_t *region_properties(void *data)
{
	return filter_properties(data, Kind::Region);
}

enum gs_color_space filter_get_color_space(void *data, size_t, const enum gs_color_space *)
{
	return filter_color_space(static_cast<Filter *>(data)->context);
}

void register_kind(const char *id, Kind kind, uint32_t extra_flags)
{
	struct obs_source_info info = {};
	info.id = id;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | extra_flags;
	info.get_name = kind == Kind::Redact ? redact_get_name : region_get_name;
	info.create = kind == Kind::Redact ? redact_create : region_create;
	info.destroy = filter_destroy;
	info.update = filter_update;
	info.get_defaults = filter_defaults;
	info.get_properties = kind == Kind::Redact ? redact_properties : region_properties;
	info.video_render = filter_render;
	info.video_get_color_space = filter_get_color_space;
	obs_register_source(&info);
}

} // namespace

void register_filters()
{
	register_kind("nsuite_redact_blur", Kind::Redact, 0);
	register_kind("nsuite_region_blur", Kind::Region, 0);
}

} // namespace nsuite::blur
