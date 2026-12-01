#include "blur-core.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace nsuite::blur {

bool clip_rect(Rect &r, int width, int height)
{
	r.x0 = std::clamp(r.x0, 0, width);
	r.x1 = std::clamp(r.x1, 0, width);
	r.y0 = std::clamp(r.y0, 0, height);
	r.y1 = std::clamp(r.y1, 0, height);
	return !r.empty();
}

namespace {

// Start edge of a span of `size` on an axis of `extent`, aligned to the start
// (0), center (1) or end (2), with `offset` pointing inward (axis direction
// when centered).
double span_start(int align, double extent, double size, double offset)
{
	switch (align) {
	case 0:
		return offset;
	case 1:
		return (extent - size) / 2.0 + offset;
	default:
		return extent - size - offset;
	}
}

int round_px(double v)
{
	return static_cast<int>(std::floor(v + 0.5));
}

} // namespace

Rect resolve(const Placement &p, int frame_width, int frame_height)
{
	const double fw = static_cast<double>(frame_width);
	const double fh = static_cast<double>(frame_height);
	const double sx = p.unit == Unit::Percent ? fw / 100.0 : 1.0;
	const double sy = p.unit == Unit::Percent ? fh / 100.0 : 1.0;

	const double w = std::max(p.width * sx, 0.0);
	const double h = std::max(p.height * sy, 0.0);

	const int index = static_cast<int>(p.anchor);
	const double left = span_start(index % 3, fw, w, p.offset_x * sx);
	const double top = span_start(index / 3, fh, h, p.offset_y * sy);

	return Rect{round_px(left), round_px(top), round_px(left + w), round_px(top + h)};
}

Rect block_for(const Rect &r, int feather, int width, int height)
{
	Rect b{r.x0 - feather, r.y0 - feather, r.x1 + feather, r.y1 + feather};
	clip_rect(b, width, height);
	return b;
}

namespace {

using Px = std::array<float, 4>;

uint8_t to_u8(float v)
{
	return static_cast<uint8_t>(std::clamp(std::floor(v + 0.5f), 0.0f, 255.0f));
}

bool in_rect(const Rect &r, int x, int y)
{
	return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
}

// Whether (x, y) is in the hidden area H (any of `rects`).
bool in_hidden(const std::vector<Rect> &rects, int x, int y)
{
	for (const Rect &r : rects)
		if (in_rect(r, x, y))
			return true;
	return false;
}

// The pixels the fill of `r` may read (its "ring"): outside the hidden area,
// inside the image, and within Chebyshev distance `depth` of `r`.
bool in_ring(const Image &img, const std::vector<Rect> &hidden, const Rect &r, int depth, int x, int y)
{
	if (x < 0 || y < 0 || x >= img.width || y >= img.height)
		return false;
	if (in_hidden(hidden, x, y))
		return false;
	const int gap_x = std::max({r.x0 - x, x - (r.x1 - 1), 0});
	const int gap_y = std::max({r.y0 - y, y - (r.y1 - 1), 0});
	return std::max(gap_x, gap_y) <= depth;
}

void write_fill(Image &dst, int x, int y, const Px &v)
{
	uint8_t *o = dst.px(x, y);
	for (int c = 0; c < 4; ++c)
		o[c] = to_u8(v[c]);
}

void write_black(Image &dst, const Rect &r)
{
	for (int y = r.y0; y < r.y1; ++y)
		for (int x = r.x0; x < r.x1; ++x) {
			uint8_t *o = dst.px(x, y);
			o[0] = o[1] = o[2] = 0;
			o[3] = 255;
		}
}

// Stage 1 (fill, masking only): pull-push over the grid = rect grown by `depth`, known pixels are the
// ring (weight 1), the grid's pixels in the hidden area are unknown (weight 0).
//   pull: halve the grid repeatedly; color = weighted mean of the 2x2 children,
//         weight = min(1, sum of child weights)
//   push: from the coarsest level down, fine = w * fine + (1 - w) * bilinear(coarse)
// No preferred direction, so lines crossing an edge do not continue as streaks.
// An empty ring (the hidden area covers the grid) gives opaque black.
//
// History: this replaced an axis fill (4 edge samples on the pixel's own row
// and column, weighted 1 / distance^2). In flat rectangles the near top and
// bottom samples took ~99% of the weight, so diagonals crossing those edges
// continued as vertical streaks. A 2D inverse-distance mean over the whole
// ring looked as good but costs area x ring size (~2.7 ms for a 30% x 30%
// rectangle at 3840x1600), so pull-push won.
void fill_pull_push(const Image &src, Image &dst, const std::vector<Rect> &hidden, const Rect &r, int depth)
{
	Rect g{r.x0 - depth, r.y0 - depth, r.x1 + depth, r.y1 + depth};
	clip_rect(g, src.width, src.height);

	struct Level {
		int w = 0, h = 0;
		std::vector<Px> color;
		std::vector<float> weight;
		size_t at(int x, int y) const { return static_cast<size_t>(y) * w + x; }
	};
	std::vector<Level> levels(1);
	Level &base = levels[0];
	base.w = g.width();
	base.h = g.height();
	base.color.assign(static_cast<size_t>(base.w) * base.h, Px{});
	base.weight.assign(base.color.size(), 0.0f);
	bool any_known = false;
	for (int y = 0; y < base.h; ++y)
		for (int x = 0; x < base.w; ++x) {
			if (!in_ring(src, hidden, r, depth, g.x0 + x, g.y0 + y))
				continue;
			const uint8_t *p = src.px(g.x0 + x, g.y0 + y);
			base.color[base.at(x, y)] = {(float)p[0], (float)p[1], (float)p[2], (float)p[3]};
			base.weight[base.at(x, y)] = 1.0f;
			any_known = true;
		}
	if (!any_known) {
		write_black(dst, r);
		return;
	}

	// Pull.
	while (levels.back().w > 1 || levels.back().h > 1) {
		const Level &fine = levels.back();
		Level coarse;
		coarse.w = (fine.w + 1) / 2;
		coarse.h = (fine.h + 1) / 2;
		coarse.color.assign(static_cast<size_t>(coarse.w) * coarse.h, Px{});
		coarse.weight.assign(coarse.color.size(), 0.0f);
		for (int y = 0; y < coarse.h; ++y)
			for (int x = 0; x < coarse.w; ++x) {
				Px acc{};
				float wsum = 0.0f;
				for (int dy = 0; dy < 2; ++dy)
					for (int dx = 0; dx < 2; ++dx) {
						const int fx = 2 * x + dx, fy = 2 * y + dy;
						if (fx >= fine.w || fy >= fine.h)
							continue;
						const float w = fine.weight[fine.at(fx, fy)];
						const Px &c = fine.color[fine.at(fx, fy)];
						for (int k = 0; k < 4; ++k)
							acc[k] += w * c[k];
						wsum += w;
					}
				if (wsum > 0.0f)
					for (int k = 0; k < 4; ++k)
						coarse.color[coarse.at(x, y)][k] = acc[k] / wsum;
				coarse.weight[coarse.at(x, y)] = std::min(1.0f, wsum);
			}
		levels.push_back(std::move(coarse));
	}

	// Push.
	for (int li = static_cast<int>(levels.size()) - 2; li >= 0; --li) {
		Level &fine = levels[li];
		const Level &coarse = levels[li + 1];
		auto coarse_at = [&](int x, int y) -> const Px & {
			x = std::clamp(x, 0, coarse.w - 1);
			y = std::clamp(y, 0, coarse.h - 1);
			return coarse.color[coarse.at(x, y)];
		};
		for (int y = 0; y < fine.h; ++y)
			for (int x = 0; x < fine.w; ++x) {
				float &w = fine.weight[fine.at(x, y)];
				if (w >= 1.0f)
					continue;
				// Bilinear sample of the coarse level at this fine pixel's center.
				const float cx = (x + 0.5f) / 2.0f - 0.5f;
				const float cy = (y + 0.5f) / 2.0f - 0.5f;
				const int x0 = (int)std::floor(cx), y0 = (int)std::floor(cy);
				const float tx = cx - x0, ty = cy - y0;
				Px up;
				for (int k = 0; k < 4; ++k) {
					const float top =
						coarse_at(x0, y0)[k] * (1 - tx) + coarse_at(x0 + 1, y0)[k] * tx;
					const float bottom =
						coarse_at(x0, y0 + 1)[k] * (1 - tx) + coarse_at(x0 + 1, y0 + 1)[k] * tx;
					up[k] = top * (1 - ty) + bottom * ty;
				}
				Px &c = fine.color[fine.at(x, y)];
				for (int k = 0; k < 4; ++k)
					c[k] = w * c[k] + (1.0f - w) * up[k];
				w = 1.0f;
			}
	}

	// `base` may dangle after the pull loop grew `levels`; re-fetch level 0.
	const Level &filled = levels[0];
	for (int y = r.y0; y < r.y1; ++y)
		for (int x = r.x0; x < r.x1; ++x)
			write_fill(dst, x, y, filled.color[filled.at(x - g.x0, y - g.y0)]);
}

// One separable Gaussian pass along one axis: weights exp(-k^2 / (2 sigma^2))
// for |k| <= radius with sigma = radius / 3, normalized; edges clamp to the block.
//
// History: this replaced 3 box-blur passes (radius 20, sigma ~20.5). Repeated
// box blurs are a cheap Gaussian stand-in on the CPU with a running sum, but
// the GPU shader reads every tap anyway, so they cost the same reads in 3x the
// passes. At equal sigma the two differ by at most 4/255.
void gauss_blur_1d(const std::vector<Px> &in, std::vector<Px> &out, int w, int h, int radius, bool horizontal)
{
	const float sigma = static_cast<float>(radius) / 3.0f;
	std::vector<float> weights(2 * radius + 1);
	float wsum = 0.0f;
	for (int k = -radius; k <= radius; ++k) {
		weights[k + radius] = std::exp(-static_cast<float>(k * k) / (2.0f * sigma * sigma));
		wsum += weights[k + radius];
	}
	for (float &wt : weights)
		wt /= wsum;

	const int len = horizontal ? w : h;
	const int lines = horizontal ? h : w;
	auto at = [&](int line, int i) -> const Px & {
		i = std::clamp(i, 0, len - 1);
		return horizontal ? in[static_cast<size_t>(line) * w + i] : in[static_cast<size_t>(i) * w + line];
	};
	for (int line = 0; line < lines; ++line)
		for (int i = 0; i < len; ++i) {
			Px acc{};
			for (int k = -radius; k <= radius; ++k) {
				const Px &s = at(line, i + k);
				for (int c = 0; c < 4; ++c)
					acc[c] += weights[k + radius] * s[c];
			}
			(horizontal ? out[static_cast<size_t>(line) * w + i] : out[static_cast<size_t>(i) * w + line]) =
				acc;
		}
}
// Stages 2-4 for one rectangle, in place.
void blur_and_blend(Image &img, const Rect &r, const Params &p)
{
	// Stage 2: copy the block to float. Stage 3: blur it.
	const Rect b = block_for(r, p.feather, img.width, img.height);
	const int bw = b.width();
	const int bh = b.height();
	std::vector<Px> cur(static_cast<size_t>(bw) * bh);
	for (int y = 0; y < bh; ++y)
		for (int x = 0; x < bw; ++x) {
			const uint8_t *s = img.px(b.x0 + x, b.y0 + y);
			for (int c = 0; c < 4; ++c)
				cur[static_cast<size_t>(y) * bw + x][c] = s[c];
		}

	if (p.blur_radius > 0) {
		std::vector<Px> tmp(cur.size());
		gauss_blur_1d(cur, tmp, bw, bh, p.blur_radius, true);
		gauss_blur_1d(tmp, cur, bw, bh, p.blur_radius, false);
	}

	// Stage 4 (blend): mix the blur into the frame across the feather band.
	// band_dist = Chebyshev distance to the rectangle (0 inside it).
	for (int y = b.y0; y < b.y1; ++y) {
		for (int x = b.x0; x < b.x1; ++x) {
			const int gap_x = std::max({r.x0 - x, x - (r.x1 - 1), 0});
			const int gap_y = std::max({r.y0 - y, y - (r.y1 - 1), 0});
			const int band_dist = std::max(gap_x, gap_y);
			const Px &bl = cur[static_cast<size_t>(y - b.y0) * bw + (x - b.x0)];
			uint8_t *o = img.px(x, y);
			if (band_dist == 0) {
				for (int c = 0; c < 4; ++c)
					o[c] = to_u8(bl[c]);
				continue;
			}
			const float blur_mix = 1.0f - static_cast<float>(band_dist) / static_cast<float>(p.feather + 1);
			for (int c = 0; c < 4; ++c)
				o[c] = to_u8(bl[c] * blur_mix + static_cast<float>(o[c]) * (1.0f - blur_mix));
		}
	}
}

} // namespace

void apply(Image &img, const std::vector<Rect> &rects, const Params &p)
{
	std::vector<Rect> hidden;
	for (Rect r : rects)
		if (clip_rect(r, img.width, img.height))
			hidden.push_back(r);

	// Stage 1: with masking, repaint every rectangle from its ring. The fills
	// read only pixels outside the hidden area, which no fill writes.
	if (p.masking) {
		const Image original = img;
		for (const Rect &r : hidden)
			fill_pull_push(original, img, hidden, r, p.depth);
	}

	for (const Rect &r : hidden)
		blur_and_blend(img, r, p);
}

void apply(Image &img, Rect r, const Params &p)
{
	apply(img, std::vector<Rect>{r}, p);
}

} // namespace nsuite::blur
