// Test picture shared by spout-test-sender (which sends it) and
// spout-gpu-test (which checks what Spout Capture shows of it).
#pragma once

#include <cstdint>
#include <vector>

namespace nsuite::test {

// RGBA, opaque. `frame` moves a white vertical bar; with a fixed frame the
// picture is fixed. Channels vary with x and y so a shift, flip or channel
// swap changes the picture.
inline std::vector<uint8_t> spout_pattern(int width, int height, int frame)
{
	std::vector<uint8_t> px(static_cast<size_t>(width) * height * 4);
	const int bar = width > 0 ? (frame * 4) % width : 0;
	for (int y = 0; y < height; ++y)
		for (int x = 0; x < width; ++x) {
			uint8_t *p = &px[(static_cast<size_t>(y) * width + x) * 4];
			const bool on_bar = x >= bar && x < bar + 8;
			p[0] = on_bar ? 255 : static_cast<uint8_t>(x * 7 + y * 3);
			p[1] = on_bar ? 255 : static_cast<uint8_t>(x ^ y);
			p[2] = on_bar ? 255 : static_cast<uint8_t>(x * y);
			p[3] = 255;
		}
	return px;
}

} // namespace nsuite::test
