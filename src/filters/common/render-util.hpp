// Rendering helpers shared by NSuite multi-pass filters. libobs only, no Qt.
#pragma once

#include <obs-module.h>

namespace nsuite {

// Loads data/<relative_path> from this module. Call outside the graphics
// context; returns nullptr and logs on failure.
gs_effect_t *load_module_effect(const char *relative_path);

// Color space a multi-pass filter should process in for its target.
enum gs_color_space filter_color_space(obs_source_t *filter);

// Renders the filter's target into `tr` at cx x cy, the same way
// obs_source_process_filter_begin does. The result has premultiplied alpha.
bool render_filter_target(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy,
			  enum gs_color_space space);

// Draws `tex` as the filter's output (premultiplied alpha, sRGB-aware), the
// same way obs_source_process_filter_end does.
void draw_filter_output(gs_texture_t *tex, uint32_t cx, uint32_t cy);

// Resets `tr` and recreates it if its format differs. Returns the texrender.
gs_texrender_t *ensure_texrender(gs_texrender_t *&tr, enum gs_color_format format);

// RAII: disables blending and framebuffer sRGB for internal passes.
class InternalPassState {
public:
	InternalPassState();
	~InternalPassState();
	InternalPassState(const InternalPassState &) = delete;
	InternalPassState &operator=(const InternalPassState &) = delete;

private:
	bool previous_srgb_;
};

} // namespace nsuite
