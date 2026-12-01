// Spout's shared objects and the Spout2 SDK's sender list and frame counter.
// Interface, object names and why nothing here waits: spout-sdk.hpp.

#include "spout-sdk.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <SpoutFrameCount.h>
#include <SpoutSenderNames.h>

#include <cstring>
#include <set>

namespace nsuite::spout {
namespace {

// Copies the first `size` bytes of memory map `map_name` under its mutex
// "<map_name>_mutex" (SpoutSharedMemory's layout), without waiting. A mutex
// abandoned by a dead writer may guard half-written data: it is released
// (this thread received ownership) and reported Busy, so the next call reads
// whatever the map holds then.
Lookup read_map(const std::string &map_name, void *dst, size_t size)
{
	HANDLE map = OpenFileMappingA(FILE_MAP_READ, FALSE, map_name.c_str());
	if (!map)
		return Lookup::Missing;
	Lookup result = Lookup::Missing;
	void *view = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
	if (view) {
		HANDLE mutex = CreateMutexA(nullptr, FALSE, (map_name + "_mutex").c_str());
		if (mutex) {
			switch (WaitForSingleObject(mutex, 0)) {
			case WAIT_OBJECT_0:
				std::memcpy(dst, view, size);
				ReleaseMutex(mutex);
				result = Lookup::Found;
				break;
			case WAIT_ABANDONED:
				ReleaseMutex(mutex);
				result = Lookup::Busy;
				break;
			case WAIT_TIMEOUT:
				result = Lookup::Busy;
				break;
			default:
				break;
			}
			CloseHandle(mutex);
		}
		UnmapViewOfFile(view);
	}
	CloseHandle(map);
	return result;
}

} // namespace

std::vector<std::string> sender_names()
{
	spoutSenderNames sdk;
	std::set<std::string> names;
	sdk.GetSenderNames(&names);
	return {names.begin(), names.end()};
}

Lookup active_sender(std::string &name)
{
	char buf[SpoutMaxSenderNameLen] = {};
	const Lookup r = read_map("ActiveSenderName", buf, sizeof(buf));
	if (r != Lookup::Found)
		return r;
	buf[sizeof(buf) - 1] = 0;
	if (!buf[0])
		return Lookup::Missing;
	name = buf;
	return Lookup::Found;
}

Lookup sender_handle(const std::string &name, uint32_t &handle)
{
	if (name.empty())
		return Lookup::Missing;
	SharedTextureInfo shared = {}; // the SDK's layout; only the handle is used
	const Lookup r = read_map(name, &shared, sizeof(shared));
	if (r != Lookup::Found)
		return r;
	handle = shared.shareHandle;
	return Lookup::Found;
}

SenderSync::SenderSync() : frame_(std::make_unique<spoutFrameCount>()) {}

SenderSync::~SenderSync()
{
	close();
}

bool SenderSync::open(const std::string &sender_name, void *texture)
{
	// EnableFrameCount keeps an already open semaphore, even one of another
	// sender, so always start from closed handles.
	close();
	D3D11_TEXTURE2D_DESC desc = {};
	static_cast<ID3D11Texture2D *>(texture)->GetDesc(&desc);
	keyed_ = (desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) != 0;
	if (!keyed_) {
		// Like the SDK (spoutFrameCount::CreateAccessMutex): create or
		// open. The SDK goes on without it; here that is a failure.
		access_mutex_ = CreateMutexA(nullptr, FALSE, (sender_name + "_SpoutAccessMutex").c_str());
		if (!access_mutex_)
			return false;
	}
	frame_->EnableFrameCount(sender_name.c_str());
	return true;
}

void SenderSync::close()
{
	// A lock still held (none in normal use: copy_frame always unlocks).
	unlock();
	frame_->CleanupFrameCount(); // the frame count semaphore
	if (access_mutex_)
		CloseHandle(static_cast<HANDLE>(access_mutex_));
	access_mutex_ = nullptr;
	keyed_ = false;
}

SenderSync::Access SenderSync::try_lock(void *texture)
{
	ID3D11Texture2D *tex = static_cast<ID3D11Texture2D *>(texture);
	if (keyed_) {
		IDXGIKeyedMutex *km = nullptr;
		if (FAILED(tex->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&km))) || !km)
			return Access::Lost;
		const HRESULT hr = km->AcquireSync(0, 0);
		if (hr == S_OK) {
			held_keyed_mutex_ = km; // released, and freed, by unlock()
			return Access::Locked;
		}
		km->Release();
		if (hr == static_cast<HRESULT>(WAIT_TIMEOUT))
			return Access::Busy;
		// WAIT_ABANDONED: the surface is inconsistent and must be recreated;
		// any other result: the mutex is unusable. Either way, not acquired.
		return Access::Lost;
	}

	// No lock, no reading (open() refuses that; also before open()).
	if (!access_mutex_)
		return Access::Busy;
	switch (WaitForSingleObject(static_cast<HANDLE>(access_mutex_), 0)) {
	case WAIT_OBJECT_0:
		locked_named_ = true;
		return Access::Locked;
	case WAIT_ABANDONED:
		// The sender died while writing; this thread now owns the mutex.
		// The texture may be half written: skip it, but release the lock.
		ReleaseMutex(static_cast<HANDLE>(access_mutex_));
		return Access::Busy;
	default:
		return Access::Busy;
	}
}

void SenderSync::unlock()
{
	if (held_keyed_mutex_) {
		IDXGIKeyedMutex *km = static_cast<IDXGIKeyedMutex *>(held_keyed_mutex_);
		km->ReleaseSync(0);
		km->Release();
		held_keyed_mutex_ = nullptr;
	} else if (!keyed_ && access_mutex_ && locked_named_) {
		ReleaseMutex(static_cast<HANDLE>(access_mutex_));
	}
	locked_named_ = false;
}

bool SenderSync::new_frame()
{
	return frame_->GetNewFrame();
}

} // namespace nsuite::spout
