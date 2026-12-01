// Sharing work buffers between blocks of different sizes. No OBS dependency,
// so the CPU tests check it directly.
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace nsuite {

struct Size {
	int w = 0, h = 0;
};

inline long long area(const Size &s)
{
	return static_cast<long long>(s.w) * s.h;
}

// Assigns each of `sizes` a work buffer and returns the buffer index per size;
// `buffers` gets each buffer's size.
//
// Sizes are taken largest area first; one that fits (width and height) in an
// existing buffer uses it, any other gets a new buffer of its own size. Then,
// if a single buffer holding every size (widest x tallest) has no more area
// than those buffers together, that single buffer is used instead. So the
// total never exceeds one shared buffer, similar blocks share one, and a wide
// band plus a tall band get one each instead of one as wide as the first and
// as tall as the second.
inline std::vector<size_t> assign_buffers(const std::vector<Size> &sizes, std::vector<Size> &buffers)
{
	std::vector<size_t> order(sizes.size());
	for (size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return area(sizes[a]) > area(sizes[b]); });

	buffers.clear();
	std::vector<size_t> buffer_of(sizes.size(), 0);
	for (size_t i : order) {
		size_t j = 0;
		while (j < buffers.size() && (sizes[i].w > buffers[j].w || sizes[i].h > buffers[j].h))
			++j;
		if (j == buffers.size())
			buffers.push_back(sizes[i]);
		buffer_of[i] = j;
	}

	if (buffers.size() > 1) {
		Size all;
		long long separate = 0;
		for (const Size &b : buffers) {
			all.w = std::max(all.w, b.w);
			all.h = std::max(all.h, b.h);
			separate += area(b);
		}
		if (area(all) <= separate) {
			buffers.assign(1, all);
			std::fill(buffer_of.begin(), buffer_of.end(), 0);
		}
	}
	return buffer_of;
}

} // namespace nsuite
