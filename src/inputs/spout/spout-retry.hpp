// When Spout Capture tries to connect again after a failed connection.
// Pure logic, no OBS or Windows: tested by tests/spout-retry-test.cpp.
//
// A failure belongs to one (sender name, share handle). While the sender keeps
// publishing that pair, attempts are spaced out: 1 s after the first failure,
// then 2, 4, 8 s, then every 10 s. That bounds both the work and libobs's
// error log (gs_texture_open_shared logs every failed open) for a failure that
// lasts, e.g. a sender on another GPU, yet a passing failure (the sender was
// still setting up, an allocation failed) recovers by itself with the same
// handle. A different pair is tried at once. retry_now() (the Refresh
// button) ends the wait.
//
// Opening is not yet recovery: the pair's failures are kept until the caller
// calls succeeded(), which Spout Capture does once a frame was copied through
// the connection. A pair that opens but loses its lock right away (a damaged
// keyed mutex) therefore keeps failing with growing pauses and one log line.
//
// History: a failed pair used to be blocked until the sender published another
// handle, so a passing failure lasted until the sender restarted. Then a
// successful open cleared the failures, so open-then-lost repeated every 1 s
// with a warning each time.
#pragma once

#include <cstdint>
#include <string>

namespace nsuite::spout {

class RetryPolicy {
public:
	static constexpr uint64_t kFirstDelayNs = 1'000'000'000ull;
	static constexpr uint64_t kMaxDelayNs = 10'000'000'000ull;

	bool should_try(const std::string &name, uint32_t handle, uint64_t now_ns) const
	{
		return !failing(name, handle) || now_ns >= next_ns_;
	}

	// Records a failed attempt. True for the first failure of this pair, the
	// one worth logging.
	bool failed(const std::string &name, uint32_t handle, uint64_t now_ns)
	{
		const bool first = !failing(name, handle);
		if (first) {
			name_ = name;
			handle_ = handle;
			failures_ = 0;
			active_ = true;
		}
		++failures_;
		next_ns_ = now_ns + delay_ns(failures_);
		return first;
	}

	// The connection works (a frame came through): forget the failures.
	void succeeded()
	{
		active_ = false;
		name_.clear();
		handle_ = 0;
		failures_ = 0;
		next_ns_ = 0;
	}

	void retry_now() { next_ns_ = 0; }

	// Wait after the n-th consecutive failure (n >= 1).
	static uint64_t delay_ns(int n)
	{
		uint64_t d = kFirstDelayNs;
		for (int i = 1; i < n && d < kMaxDelayNs; ++i)
			d *= 2;
		return d < kMaxDelayNs ? d : kMaxDelayNs;
	}

private:
	bool failing(const std::string &name, uint32_t handle) const
	{
		return active_ && name == name_ && handle == handle_;
	}

	bool active_ = false;
	std::string name_;
	uint32_t handle_ = 0;
	int failures_ = 0;
	uint64_t next_ns_ = 0;
};

enum class Attempt {
	Connected,   // opened; failures are kept until succeeded()
	FailedFirst, // first failure of this pair: log it
	Failed,      // failed again: already logged
	Waiting,     // not tried: still waiting after a failure
};

// One connection step for (name, handle): calls `connect` (returns bool) if
// the policy allows and records a failure. A success is recorded by the
// caller with succeeded() once the connection delivered a frame.
template<class Connect>
Attempt try_connect(RetryPolicy &policy, const std::string &name, uint32_t handle, uint64_t now_ns, Connect &&connect)
{
	if (!policy.should_try(name, handle, now_ns))
		return Attempt::Waiting;
	if (connect())
		return Attempt::Connected;
	return policy.failed(name, handle, now_ns) ? Attempt::FailedFirst : Attempt::Failed;
}

} // namespace nsuite::spout
