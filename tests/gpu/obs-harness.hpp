// Headless libobs harness shared by the GPU test and the benchmark.
//
// Programs using it must run with the working directory and PATH set up by
// tests/run-gpu-test.bat (libobs finds its data relative to the cwd).
#pragma once

#include <obs.h>

#include <cstdint>

namespace nsuite::test {

// Starts libobs with the D3D11 renderer at `fps` frames (ticks) per second.
// Prints the reason and returns false on failure.
bool start_obs(uint32_t fps = 30);
void stop_obs();

// Opens and initializes a plugin module. Prints the reason on failure.
bool load_plugin(const char *dll_path, const char *data_dir);

// Registers "nsuite_test_image": an input source that draws the texture set
// with set_test_image() unchanged (no sRGB conversion), so filters see exact
// bytes.
void register_test_image_source();

// Sets what the test image source reports and draws. `tex` may be null while
// only the size matters (e.g. property callbacks). Call with graphics entered
// when changing the texture.
void set_test_image(gs_texture_t *tex, uint32_t width, uint32_t height);

} // namespace nsuite::test
