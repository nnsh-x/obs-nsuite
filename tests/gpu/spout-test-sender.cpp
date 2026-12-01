// A minimal Spout sender in its own process, for checking Spout Capture
// against a sender that is not OBS: by hand in OBS, and from spout-gpu-test
// (cross-process case).
//
// Uses its own D3D11 device (default adapter) and the Spout2 SDK the way a
// sender application does: a B8G8R8A8_UNORM texture with a legacy shared
// handle, registered with spoutSenderNames, written under the SDK's access
// lock, with the frame counter advanced per frame. The picture is
// spout_pattern() (spout-pattern.hpp), in BGRA order.
//
// Usage: spout-test-sender [--name NAME] [--width W] [--height H] [--static]
//   --static  send frame 0 once and keep it (for tests); otherwise the bar
//             moves at about 60 frames per second.
// Stops on Ctrl+C, or when the named event "<NAME>-stop" is set (tests).

#include "spout-pattern.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <SpoutFrameCount.h>
#include <SpoutSenderNames.h>
#include <d3d11.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <string>
#include <vector>

namespace {

HANDLE g_stop = nullptr;

BOOL WINAPI on_ctrl(DWORD)
{
	if (g_stop)
		SetEvent(g_stop);
	return TRUE;
}

std::vector<uint8_t> bgra_frame(int w, int h, int frame)
{
	std::vector<uint8_t> px = nsuite::test::spout_pattern(w, h, frame);
	for (size_t i = 0; i < px.size(); i += 4)
		std::swap(px[i], px[i + 2]);
	return px;
}

} // namespace

int main(int argc, char **argv)
{
	std::string name = "nsuite-test-sender";
	int width = 640, height = 360;
	bool fixed = false;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--name" && i + 1 < argc)
			name = argv[++i];
		else if (a == "--width" && i + 1 < argc)
			width = std::atoi(argv[++i]);
		else if (a == "--height" && i + 1 < argc)
			height = std::atoi(argv[++i]);
		else if (a == "--static")
			fixed = true;
		else {
			std::printf("usage: spout-test-sender [--name NAME] [--width W] [--height H] [--static]\n");
			return EXIT_FAILURE;
		}
	}
	if (width <= 0 || height <= 0 || name.empty() || name.size() >= 256) {
		std::printf("invalid size or name\n");
		return EXIT_FAILURE;
	}

	ID3D11Device *device = nullptr;
	ID3D11DeviceContext *context = nullptr;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
				     &device, nullptr, &context))) {
		std::printf("cannot create a D3D11 device\n");
		return EXIT_FAILURE;
	}

	std::vector<uint8_t> px = bgra_frame(width, height, 0);
	D3D11_TEXTURE2D_DESC desc = {};
	desc.Width = static_cast<UINT>(width);
	desc.Height = static_cast<UINT>(height);
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
	desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
	D3D11_SUBRESOURCE_DATA init = {px.data(), static_cast<UINT>(width * 4), 0};
	ID3D11Texture2D *texture = nullptr;
	IDXGIResource *resource = nullptr;
	HANDLE share = nullptr;
	if (FAILED(device->CreateTexture2D(&desc, &init, &texture)) ||
	    FAILED(texture->QueryInterface(__uuidof(IDXGIResource), reinterpret_cast<void **>(&resource))) ||
	    FAILED(resource->GetSharedHandle(&share))) {
		std::printf("cannot create the shared texture\n");
		return EXIT_FAILURE;
	}
	resource->Release();
	context->Flush();

	spoutSenderNames names;
	spoutFrameCount frame;
	char registered[256] = {};
	std::snprintf(registered, sizeof(registered), "%s", name.c_str());
	if (!names.CreateSender(registered, desc.Width, desc.Height, share, desc.Format) || name != registered) {
		std::printf("cannot register sender %s (name taken?)\n", name.c_str());
		return EXIT_FAILURE;
	}
	frame.CreateAccessMutex(registered);
	frame.EnableFrameCount(registered);

	g_stop = CreateEventA(nullptr, TRUE, FALSE, (name + "-stop").c_str());
	SetConsoleCtrlHandler(on_ctrl, TRUE);
	std::printf("sending '%s' %dx%d%s; Ctrl+C to stop\n", registered, width, height, fixed ? " (static)" : "");
	std::fflush(stdout);

	for (int n = 1; WaitForSingleObject(g_stop, 16) == WAIT_TIMEOUT; ++n) {
		if (fixed)
			continue;
		px = bgra_frame(width, height, n);
		if (frame.CheckTextureAccess(texture)) {
			context->UpdateSubresource(texture, 0, nullptr, px.data(), static_cast<UINT>(width * 4), 0);
			context->Flush();
			frame.AllowTextureAccess(texture);
			frame.SetNewFrame();
		}
	}

	names.ReleaseSenderName(registered);
	frame.CleanupFrameCount();
	texture->Release();
	context->Release();
	device->Release();
	CloseHandle(g_stop);
	std::printf("stopped\n");
	return EXIT_SUCCESS;
}
