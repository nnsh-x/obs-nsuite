// Rectangle blur (Redact Blur / Blur): the algorithm, shared by the GPU filter
// (blur-filter.cpp + data/effects/*.effect) and this CPU reference, which the
// tests compare against. No OBS dependency. This comment is the reference for
// the algorithm and its terms; docs/blur.md is the user guide.
//
// Terms
//   rect R       half-open pixel rectangle [x0, x1) x [y0, y1) to hide. A
//                filter has several; each is clipped to the frame and skipped
//                if empty.
//   hidden area H  the union of all of the filter's rects.
//   placement    how the user positions R: anchor (horizontal x vertical
//                alignment), offsets measured inward from it, size; px or %
//                (see Placement, resolve).
//   feather      width of the band around R that blends into the original.
//   block B      R grown by feather, clipped to the frame. Blur and blend
//                never touch pixels outside B.
//   depth        ring thickness. The ring of R is the pixels outside H, inside
//                the frame, within Chebyshev distance depth of R. The fill
//                reads only the ring.
//   grid G       R grown by depth, clipped to the frame. The pull-push fill
//                works on G; G minus H is exactly the ring.
//   blur_radius  Gaussian kernel half-width r, sigma = r / 3; 0 = no blur.
//   band_dist    Chebyshev distance from a pixel to R (0 inside R).
//   blur_mix     1 - band_dist / (feather + 1): the blurred value's share in
//                the blend.
//   Never use a bare `d` for a distance; say which one.
//
// Stages.
//   1. Fill (masking only, Redact Blur): for every R, before anything else,
//      repaint R by pull-push from its ring. Fills read only pixels outside H,
//      which no fill writes, so every fill reads the same values in any
//      order; where rects overlap, the later rect's fill stays (the order
//      changes how the overlap looks, never what it depends on). After this
//      stage no pixel of H holds original content. An R whose ring is empty
//      (H covers G) becomes opaque black.
//   Then per R in order, each on the previous result:
//   2. Copy B from the frame.
//   3. Blur B with a separable Gaussian (horizontal, then vertical), reading
//      only stage 2's output and clamping at B's edges so colors outside B
//      (nearby UI, frame borders) never bleed in.
//   4. Blend into the frame: inside R the blurred value only; in the band
//      blurred * blur_mix + frame * (1 - blur_mix); outside B untouched.
//   Blur (no masking) runs stages 2-4 only.
//
// Security property (masking): every output pixel depends only on pixels
// outside H, whatever depth / blur_radius / feather are and however the rects
// overlap. It holds because stage 1 reads only outside H and leaves nothing
// original inside H, and stages 2-4 read only the frame after stage 1 and
// their own outputs. Only the rects' positions and sizes matter for safety:
// text sticking out of H is not protected (the band shows the original, the
// fill reads the ring). Guarded by blur-core-test and the GPU leak / control
// tests. The GPU filter fails closed: if any fill cannot be drawn, it outputs
// opaque black for the whole source instead of the frame.
// History: each R used to be masked on its own (ring = outside R, stage 1
// per R right before its blur). Another R's original content within depth
// (through the fill) or within feather (through the blur of the band) then
// reached the output.
//
// Values: RGBA with premultiplied alpha, all channels alike. SDR frames are
// processed as stored 8-bit sRGB values (no linearization) and the fill is
// rounded to 8 bits; HDR (16F) frames are processed in their own space without
// extra rounding.
#pragma once

#include <cstdint>
#include <vector>

namespace nsuite::blur {

struct Params {
	bool masking = true;  // repaint the rectangle from outside pixels (pull-push fill) before blurring
	int depth = 3;        // ring thickness: how far outside the rectangle the fill reads (masking only)
	// Gaussian blur radius = 3 sigma (kernel half-width); 0 = no blur. Default
	// 20: the pull-push fill is already smooth, so the blur mostly melts R's
	// edge. Radii far beyond the block margin average B into one flat band.
	int blur_radius = 20;
	int feather = 8;      // width of the blend band around the rectangle
};

// Half-open pixel rectangle [x0, x1) x [y0, y1).
struct Rect {
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

	int width() const { return x1 - x0; }
	int height() const { return y1 - y0; }
	bool empty() const { return x1 <= x0 || y1 <= y0; }
};

// Which point of the frame the rectangle is aligned to. The same point of the
// rectangle sits there (e.g. BottomLeft puts the rectangle's bottom-left
// corner at the frame's bottom-left corner).
enum class Anchor { TopLeft, Top, TopRight, Left, Center, Right, BottomLeft, Bottom, BottomRight };

enum class Unit {
	Px,      // pixels
	Percent, // horizontal values: % of frame width; vertical values: % of frame height
};

// User-facing rectangle placement. Offsets are measured from the anchor and
// positive values point INTO the frame: right for left anchors, left for
// right anchors, down for top anchors, up for bottom anchors. On a centered
// axis, positive is right / down.
struct Placement {
	Anchor anchor = Anchor::TopLeft;
	Unit unit = Unit::Px;
	double offset_x = 0.0;
	double offset_y = 0.0;
	double width = 0.0;
	double height = 0.0;
};

// Resolves a placement to pixels for a frame of the given size. Edges are
// rounded to the nearest pixel; the result may extend past the frame.
Rect resolve(const Placement &p, int frame_width, int frame_height);

// Clips r to the image. Returns false when nothing is left.
bool clip_rect(Rect &r, int width, int height);

// The rectangle grown by `feather` on every side, clipped to the image.
Rect block_for(const Rect &r, int feather, int width, int height);

struct Image {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba; // width * height * 4

	uint8_t *px(int x, int y) { return &rgba[(static_cast<size_t>(y) * width + x) * 4]; }
	const uint8_t *px(int x, int y) const { return &rgba[(static_cast<size_t>(y) * width + x) * 4]; }
};

// CPU reference: applies the stages for all of a filter's rectangles, in
// place.
void apply(Image &img, const std::vector<Rect> &rects, const Params &p);

// Same, for a filter with a single rectangle.
void apply(Image &img, Rect r, const Params &p);

} // namespace nsuite::blur
