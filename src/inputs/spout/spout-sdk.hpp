// The only interface to the Spout2 SDK (https://github.com/leadedge/Spout2,
// BSD-2-Clause) and to Spout's shared objects. Textures are opened through
// libobs, not through the SDK's spoutDX class; see spout-capture.cpp for why.
//
// Never waits, except sender_names() (for the properties): everything else
// runs on the OBS video thread, where any wait delays all of OBS's video.
// The SDK waits up to 67 ms for every lock it takes (shared memory in
// SpoutSharedMemory::Lock, the texture in spoutFrameCount::CheckAccess /
// CheckKeyedAccess), so those parts of the protocol are done here with the
// SDK's object names and layout but a zero timeout:
//   "<name>"                    memory map starting with the sender's
//                               SharedTextureInfo, guarded by "<name>_mutex"
//   "ActiveSenderName"          memory map holding the active sender's name,
//                               guarded by "ActiveSenderName_mutex"
//   "<name>_SpoutAccessMutex"   texture access lock, unless the texture has a
//                               keyed mutex (then key 0 of that)
// From the SDK itself come the sender list (spoutSenderNames) and the frame
// counter (spoutFrameCount, whose checks do not wait).
//
// No Windows or SDK headers here: the SDK headers pull in <windows.h> and a
// global `using namespace spoututils`, so only spout-sdk.cpp includes them.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class spoutFrameCount;

namespace nsuite::spout {

// Names of the running senders, sorted. Through the SDK (spoutSenderNames,
// created for the call): may wait up to 67 ms per lock, so for the
// properties only, not for the video thread.
std::vector<std::string> sender_names();

// Result of a lookup that does not wait. Busy: another process holds the lock
// right now; the sender may well be running, so keep what is known.
enum class Lookup { Found, Busy, Missing };

// Spout's active sender (the one receivers without a sender name use).
// Missing if there is none. Does not check that it still runs.
Lookup active_sender(std::string &name);

// The share handle the sender publishes: the legacy (non-NT) D3D11 shared
// handle of its texture, 0 for CPU memory sharing. Read from the start of the
// sender's SharedTextureInfo; its size and format are taken from the opened
// texture instead. Missing if no sender with this name is running.
Lookup sender_handle(const std::string &name, uint32_t &handle);

// The synchronization objects of one sender, held while connected to it:
// the texture access lock (the texture's keyed mutex if it has one, else the
// sender's named mutex "<name>_SpoutAccessMutex") and the frame counter
// ("<name>_Count_Semaphore"; only active when frame counting is enabled in
// the Spout settings, otherwise every frame counts as new).
class SenderSync {
public:
	SenderSync();
	~SenderSync();
	SenderSync(const SenderSync &) = delete;
	SenderSync &operator=(const SenderSync &) = delete;

	// `texture` is the receiver's ID3D11Texture2D of the sender's shared
	// texture; its keyed mutex is the lock if it has one, else the named
	// mutex. False if the named mutex is needed but cannot be created or
	// opened (e.g. the name belongs to another kind of object): reading
	// without a lock could copy a half-written frame, so do not connect.
	bool open(const std::string &sender_name, void *texture);
	void close();

	// Result of try_lock:
	//   Locked  access granted; call unlock() after reading the texture
	//   Busy    the sender holds the lock (or died holding the named mutex,
	//           which is then released again): skip this frame
	//   Lost    the keyed mutex is abandoned or failed: the shared surface is
	//           no longer consistent, so drop the texture and reconnect
	enum class Access { Locked, Busy, Lost };

	// `texture` as given to open(). Never waits.
	Access try_lock(void *texture);
	// Releases what the last try_lock() returning Locked took.
	void unlock();
	// True if the sender produced a frame since the last call.
	bool new_frame();

private:
	std::unique_ptr<spoutFrameCount> frame_;
	void *access_mutex_ = nullptr; // HANDLE of "<name>_SpoutAccessMutex"
	bool keyed_ = false;           // the texture's keyed mutex is the lock
	// The keyed mutex interface, held from a successful try_lock() to
	// unlock() only, so nothing is cached across ticks (the texture may be
	// rebuilt after a device loss).
	void *held_keyed_mutex_ = nullptr; // IDXGIKeyedMutex *
	bool locked_named_ = false;        // the named mutex is held (try_lock -> unlock)
};

} // namespace nsuite::spout
