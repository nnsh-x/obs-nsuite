#include "obs-harness.hpp"

#include <cstdio>

namespace nsuite::test {
namespace {

gs_texture_t *g_tex = nullptr;
uint32_t g_width = 0, g_height = 0;

const char *image_get_name(void *)
{
	return "nsuite test image";
}

void *image_create(obs_data_t *, obs_source_t *source)
{
	return source;
}

void image_destroy(void *) {}

uint32_t image_width(void *)
{
	return g_width;
}

uint32_t image_height(void *)
{
	return g_height;
}

void image_render(void *, gs_effect_t *)
{
	if (!g_tex)
		return;
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), g_tex);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(g_tex, 0, g_width, g_height);
	gs_enable_framebuffer_srgb(previous);
}

} // namespace

bool start_obs(uint32_t fps)
{
	if (!obs_startup("en-US", nullptr, nullptr)) {
		std::printf("FAIL: obs_startup\n");
		return false;
	}

	struct obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = fps;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = 640;
	ovi.base_height = ovi.output_height = 360;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	ovi.gpu_conversion = true;
	const int vr = obs_reset_video(&ovi);
	if (vr != OBS_VIDEO_SUCCESS) {
		std::printf("FAIL: obs_reset_video returned %d\n", vr);
		obs_shutdown();
		return false;
	}
	return true;
}

void stop_obs()
{
	obs_shutdown();
}

bool load_plugin(const char *dll_path, const char *data_dir)
{
	obs_module_t *module = nullptr;
	const int mr = obs_open_module(&module, dll_path, data_dir);
	if (mr != MODULE_SUCCESS || !obs_init_module(module)) {
		std::printf("FAIL: could not load plugin %s (code %d)\n", dll_path, mr);
		return false;
	}
	return true;
}

void register_test_image_source()
{
	struct obs_source_info info = {};
	info.id = "nsuite_test_image";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.get_name = image_get_name;
	info.create = image_create;
	info.destroy = image_destroy;
	info.get_width = image_width;
	info.get_height = image_height;
	info.video_render = image_render;
	obs_register_source(&info);
}

void set_test_image(gs_texture_t *tex, uint32_t width, uint32_t height)
{
	g_tex = tex;
	g_width = width;
	g_height = height;
}

} // namespace nsuite::test
