// CPU reference tests for the rectangle blur algorithm (src/filters/blur/blur-core.hpp).
#include "filters/blur/blur-core.hpp"
#include "filters/common/buffer-share.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using namespace nsuite::blur;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                    \
	do {                                                \
		if (!(cond)) {                              \
			std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			std::printf(__VA_ARGS__);           \
			std::printf("\n");                  \
			++failures;                         \
		}                                           \
	} while (0)

Image solid(int w, int h, uint8_t r, uint8_t g, uint8_t b)
{
	Image img{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			uint8_t *p = img.px(x, y);
			p[0] = r, p[1] = g, p[2] = b, p[3] = 255;
		}
	return img;
}

Image noise(int w, int h, uint32_t seed)
{
	Image img = solid(w, h, 0, 0, 0);
	std::mt19937 rng(seed);
	for (auto &v : img.rgba)
		v = static_cast<uint8_t>(rng());
	return img;
}

// Spec test from the algorithm doc: a white block fully covered by the
// rectangle must vanish (every R < 8).
void test_white_block_vanishes()
{
	Image img = solid(120, 80, 0, 0, 0);
	for (int y = 30; y < 50; ++y)
		for (int x = 40; x < 80; ++x) {
			uint8_t *p = img.px(x, y);
			p[0] = p[1] = p[2] = 255;
		}

	apply(img, Rect{38, 28, 82, 52}, Params{});

	int max_r = 0;
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x)
			max_r = std::max(max_r, static_cast<int>(img.px(x, y)[0]));
	CHECK(max_r < 8, "max R = %d, expected < 8", max_r);
}

// Runs two images that differ only inside the rectangles (their union) and
// returns how many output channel values differ: 0 means the hidden content
// does not reach the output.
int hidden_influence(int w, int h, const std::vector<Rect> &rects, const Params &p, uint32_t seed)
{
	Image a = noise(w, h, seed);
	Image b = a;
	const Image inside = noise(w, h, seed + 1000);
	for (const Rect &r : rects)
		for (int y = std::max(r.y0, 0); y < std::min(r.y1, h); ++y)
			for (int x = std::max(r.x0, 0); x < std::min(r.x1, w); ++x)
				for (int c = 0; c < 4; ++c)
					b.px(x, y)[c] = inside.px(x, y)[c];

	apply(a, rects, p);
	apply(b, rects, p);
	int n = 0;
	for (size_t i = 0; i < a.rgba.size(); ++i)
		n += a.rgba[i] != b.rgba[i];
	return n;
}

int hidden_influence(int w, int h, const Rect &r, const Params &p, uint32_t seed)
{
	return hidden_influence(w, h, std::vector<Rect>{r}, p, seed);
}

Params masking(bool on)
{
	Params p;
	p.masking = on;
	return p;
}

// Security property: with masking, content inside the rectangle never
// influences the output.
void test_masking_hides_inside_content()
{
	for (uint32_t seed = 1; seed <= 5; ++seed) {
		const int n = hidden_influence(200, 120, Rect{50, 40, 130, 70}, masking(true), seed);
		CHECK(n == 0, "seed %u: %d output values depend on hidden pixels", seed, n);
	}
}

// Same property with the rectangle touching the image edges (missing sides).
void test_masking_hides_inside_content_at_edge()
{
	const int n = hidden_influence(100, 80, Rect{0, 0, 60, 30}, masking(true), 7);
	CHECK(n == 0, "edge rect: %d output values depend on hidden pixels", n);
}

// Same property with a thicker ring and no blur (fill visible as is).
void test_masking_hides_inside_content_custom()
{
	Params p = masking(true);
	p.depth = 6;
	p.blur_radius = 0;
	p.feather = 2;
	const int n = hidden_influence(160, 90, Rect{30, 20, 120, 45}, p, 11);
	CHECK(n == 0, "depth 6, no blur: %d output values depend on hidden pixels", n);
}

// Same property for several rectangles whose rings reach into each other:
// nothing inside any of them may reach the output, in either order.
void test_masking_hides_content_of_nearby_rects()
{
	struct Case {
		const char *name;
		std::vector<Rect> rects;
	};
	const Case cases[] = {
		{"overlapping", {Rect{50, 40, 130, 70}, Rect{110, 55, 190, 100}}},
		{"overlapping, reversed", {Rect{110, 55, 190, 100}, Rect{50, 40, 130, 70}}},
		// Not overlapping, but the gap (2 px) is narrower than the ring (3 px).
		{"2 px apart", {Rect{20, 40, 80, 60}, Rect{82, 40, 140, 60}}},
		{"2 px apart, reversed", {Rect{82, 40, 140, 60}, Rect{20, 40, 80, 60}}},
	};
	for (const Case &c : cases) {
		const int n = hidden_influence(200, 120, c.rects, masking(true), 21);
		std::printf("  nearby rects, %s: %d output values depend on hidden pixels\n", c.name, n);
		CHECK(n == 0, "nearby rects, %s: %d output values depend on hidden pixels", c.name, n);
	}
}
// Control: without masking the hidden content does reach the output. Guards
// against the masking tests passing for the wrong reason.
void test_no_masking_keeps_inside_content()
{
	const int n = hidden_influence(200, 120, Rect{50, 40, 130, 70}, masking(false), 1);
	CHECK(n > 0, "masking off: hidden pixels had no effect, so the toggle is not working");
}

// Without masking and without blur, the filter changes nothing.
void test_no_masking_no_blur_is_identity()
{
	Params p = masking(false);
	p.blur_radius = 0;
	const Image orig = noise(120, 80, 11);
	Image img = orig;
	apply(img, Rect{30, 20, 90, 60}, p);
	CHECK(img.rgba == orig.rgba, "masking off + radius 0 changed the image");
}

// Pixels beyond the feather band are untouched.
void test_outside_band_untouched()
{
	const Params p;
	const Rect r{40, 30, 80, 50};
	Image orig = noise(120, 80, 42);
	Image img = orig;
	apply(img, r, p);

	int changed = 0;
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x) {
			const bool in_block = x >= r.x0 - p.feather && x < r.x1 + p.feather && y >= r.y0 - p.feather &&
					      y < r.y1 + p.feather;
			if (in_block)
				continue;
			for (int c = 0; c < 4; ++c)
				changed += img.px(x, y)[c] != orig.px(x, y)[c];
		}
	CHECK(changed == 0, "%d channel values changed outside the block", changed);
}

// Rectangle covering the whole image: no outside pixels, so opaque black.
void test_full_frame_is_black()
{
	Image img = noise(32, 24, 3);
	apply(img, Rect{0, 0, 32, 24}, Params{});
	bool ok = true;
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x) {
			const uint8_t *p = img.px(x, y);
			ok &= p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 255;
		}
	CHECK(ok, "full-frame rect should be opaque black");
}

// ---- placement (anchor + offset) -------------------------------------------

bool same(const Rect &a, const Rect &b)
{
	return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
}

void check_resolve(const char *name, const Placement &p, int fw, int fh, const Rect &want)
{
	const Rect got = resolve(p, fw, fh);
	CHECK(same(got, want), "%s: got (%d,%d)-(%d,%d), want (%d,%d)-(%d,%d)", name, got.x0, got.y0, got.x1, got.y1,
	      want.x0, want.y0, want.x1, want.y1);
}

Placement place(Anchor a, Unit u, double ox, double oy, double w, double h)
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

// Positive offsets point into the frame; centered axes follow screen axes.
void test_resolve_px()
{
	const int W = 1920, H = 1080;
	// The user's example: bottom-left, offset (100, 200) -> left edge 100 from
	// the left, bottom edge 200 from the bottom.
	check_resolve("bottom-left", place(Anchor::BottomLeft, Unit::Px, 100, 200, 50, 20), W, H,
		      Rect{100, 860, 150, 880});
	check_resolve("top-left", place(Anchor::TopLeft, Unit::Px, 10, 20, 100, 30), W, H, Rect{10, 20, 110, 50});
	check_resolve("top-right", place(Anchor::TopRight, Unit::Px, 10, 20, 100, 30), W, H, Rect{1810, 20, 1910, 50});
	check_resolve("bottom-right", place(Anchor::BottomRight, Unit::Px, 10, 20, 100, 30), W, H,
		      Rect{1810, 1030, 1910, 1060});
	check_resolve("top-center", place(Anchor::Top, Unit::Px, 10, 20, 100, 30), W, H, Rect{920, 20, 1020, 50});
	check_resolve("bottom-center", place(Anchor::Bottom, Unit::Px, 10, 20, 100, 30), W, H,
		      Rect{920, 1030, 1020, 1060});
	check_resolve("middle-left", place(Anchor::Left, Unit::Px, 10, 20, 100, 30), W, H, Rect{10, 545, 110, 575});
	check_resolve("middle-right", place(Anchor::Right, Unit::Px, 10, 20, 100, 30), W, H,
		      Rect{1810, 545, 1910, 575});
	check_resolve("center", place(Anchor::Center, Unit::Px, 0, 0, 100, 30), W, H, Rect{910, 525, 1010, 555});
	check_resolve("center, offset", place(Anchor::Center, Unit::Px, 10, 20, 100, 30), W, H,
		      Rect{920, 545, 1020, 575});
	// Negative offsets push past the anchored edge (clipped later).
	check_resolve("right, negative", place(Anchor::BottomRight, Unit::Px, -10, 0, 100, 30), W, H,
		      Rect{1830, 1050, 1930, 1080});
}

// Percent: horizontal values use the width, vertical values the height.
void test_resolve_percent()
{
	const Placement p = place(Anchor::BottomRight, Unit::Percent, 5, 10, 10, 5);
	check_resolve("percent 1080p", p, 1920, 1080, Rect{1632, 918, 1824, 972});
	// Same settings follow a resolution change proportionally.
	check_resolve("percent 720p", p, 1280, 720, Rect{1088, 612, 1216, 648});
}

// A rectangle completely outside the image is a no-op.
void test_offscreen_rect_noop()
{
	Image orig = noise(40, 40, 9);
	Image img = orig;
	apply(img, Rect{100, 100, 150, 150}, Params{});
	CHECK(img.rgba == orig.rgba, "offscreen rect changed the image");
}

// Work buffer sharing (src/filters/common/buffer-share.hpp): `want` is the
// expected buffer count; every size must fit in its buffer, and the total
// area must not exceed one buffer holding all sizes.
void check_buffers(const char *name, const std::vector<nsuite::Size> &sizes, size_t want)
{
	std::vector<nsuite::Size> buffers;
	const std::vector<size_t> buffer_of = nsuite::assign_buffers(sizes, buffers);
	CHECK(buffers.size() == want, "%s: %zu buffers, want %zu", name, buffers.size(), want);
	nsuite::Size all;
	long long total = 0;
	for (const nsuite::Size &b : buffers)
		total += nsuite::area(b);
	for (size_t i = 0; i < sizes.size(); ++i) {
		all.w = std::max(all.w, sizes[i].w);
		all.h = std::max(all.h, sizes[i].h);
		const nsuite::Size &b = buffers[buffer_of[i]];
		CHECK(sizes[i].w <= b.w && sizes[i].h <= b.h, "%s: size %zu does not fit its buffer", name, i);
	}
	CHECK(total <= nsuite::area(all), "%s: %lld px in buffers, more than one shared buffer (%lld)", name, total,
	      nsuite::area(all));
}

void test_buffer_sharing()
{
	check_buffers("same-size UIDs", {{273, 43}, {273, 43}, {273, 43}}, 1);
	check_buffers("one fits in another", {{200, 100}, {500, 300}}, 1);
	check_buffers("wide and tall bands", {{3840, 32}, {32, 2160}}, 2);
	check_buffers("wide band and a square", {{3840, 32}, {500, 500}}, 2);
	check_buffers("band, square and one fitting in the square", {{3840, 32}, {500, 500}, {300, 200}}, 2);
	// Nearly equal large blocks that do not fit in each other: separate
	// buffers would take ~8x the memory of one shared buffer.
	std::vector<nsuite::Size> near_equal;
	for (int i = 0; i < 8; ++i)
		near_equal.push_back({3000 + i, 1900 - i});
	check_buffers("nearly equal large blocks", near_equal, 1);
}

} // namespace

int main()
{
	test_buffer_sharing();
	test_white_block_vanishes();
	test_masking_hides_inside_content();
	test_masking_hides_inside_content_at_edge();
	test_masking_hides_inside_content_custom();
	test_masking_hides_content_of_nearby_rects();
	test_no_masking_keeps_inside_content();
	test_no_masking_no_blur_is_identity();
	test_outside_band_untouched();
	test_full_frame_is_black();
	test_offscreen_rect_noop();
	test_resolve_px();
	test_resolve_percent();

	if (failures == 0)
		std::printf("all blur-core tests passed\n");
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
