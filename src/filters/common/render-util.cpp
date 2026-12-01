#include "render-util.hpp"

#include <graphics/vec4.h>
#include <plugin-support.h>

namespace nsuite {

gs_effect_t *load_module_effect(const char *relative_path)
{
	char *path = obs_module_file(relative_path);
	if (!path) {
		obs_log(LOG_ERROR, "effect file not found: %s", relative_path);
		return nullptr;
	}

	char *errors = nullptr;
	obs_enter_graphics();
	gs_effect_t *effect = gs_effect_create_from_file(path, &errors);
	obs_leave_graphics();

	if (!effect)
		obs_log(LOG_ERROR, "failed to load effect %s: %s", path, errors ? errors : "(no details)");

	bfree(errors);
	bfree(path);
	return effect;
}

enum gs_color_space filter_color_space(obs_source_t *filter)
{
	const enum gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(filter), OBS_COUNTOF(spaces), spaces);
}

bool render_filter_target(obs_source_t *filter, gs_texrender_t *tr, uint32_t cx, uint32_t cy, enum gs_color_space space)
{
	obs_source_t *target = obs_filter_get_target(filter);
	obs_source_t *parent = obs_filter_get_parent(filter);
	if (!target || !parent)
		return false;

	if (!gs_texrender_begin_with_color_space(tr, cx, cy, space))
		return false;

	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	struct vec4 clear_color;
	vec4_zero(&clear_color);
	gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);

	const uint32_t parent_flags = obs_source_get_output_flags(parent);
	const bool custom_draw = (parent_flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
	const bool async = (parent_flags & OBS_SOURCE_ASYNC) != 0;
	if (target == parent && !custom_draw && !async)
		obs_source_default_render(target);
	else
		obs_source_video_render(target);

	gs_blend_state_pop();
	gs_texrender_end(tr);
	return true;
}

void draw_filter_output(gs_texture_t *tex, uint32_t cx, uint32_t cy)
{
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");

	// Filters registered with OBS_SOURCE_SRGB draw in linear sRGB.
	const bool previous_linear = gs_set_linear_srgb(true);
	const bool linear_srgb = gs_get_linear_srgb();
	const bool previous_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(linear_srgb);

	if (linear_srgb)
		gs_effect_set_texture_srgb(image, tex);
	else
		gs_effect_set_texture(image, tex);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();

	gs_enable_framebuffer_srgb(previous_srgb);
	gs_set_linear_srgb(previous_linear);
}

gs_texrender_t *ensure_texrender(gs_texrender_t *&tr, enum gs_color_format format)
{
	if (tr && gs_texrender_get_format(tr) != format) {
		gs_texrender_destroy(tr);
		tr = nullptr;
	}
	if (!tr)
		tr = gs_texrender_create(format, GS_ZS_NONE);
	gs_texrender_reset(tr);
	return tr;
}

InternalPassState::InternalPassState()
{
	gs_blend_state_push();
	gs_enable_blending(false);
	previous_srgb_ = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
}

InternalPassState::~InternalPassState()
{
	gs_enable_framebuffer_srgb(previous_srgb_);
	gs_blend_state_pop();
}

} // namespace nsuite
