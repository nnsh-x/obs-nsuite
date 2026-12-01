// CPU test for Spout Capture's retry policy (src/inputs/spout/spout-retry.hpp),
// with a fake clock and fake connect functions.

#include "inputs/spout/spout-retry.hpp"

#include <cstdio>
#include <cstdlib>

using namespace nsuite::spout;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                                 \
	do {                                                             \
		if (!(cond)) {                                           \
			std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			std::printf(__VA_ARGS__);                        \
			std::printf("\n");                               \
			++failures;                                      \
		}                                                        \
	} while (0)

constexpr uint64_t kSec = 1'000'000'000ull;
constexpr uint64_t kMs = 1'000'000ull;

// A connection that fails only the first time, with the same name and handle
// throughout: recovers by itself after the first pause.
void test_passing_failure_recovers_with_same_handle()
{
	RetryPolicy policy;
	int calls = 0;
	auto connect = [&] {
		return ++calls >= 2;
	};

	CHECK(try_connect(policy, "A", 0x40, 0, connect) == Attempt::FailedFirst, "first attempt fails, logged");
	CHECK(try_connect(policy, "A", 0x40, 500 * kMs, connect) == Attempt::Waiting, "waits before 1 s");
	CHECK(calls == 1, "no attempt while waiting (calls %d)", calls);
	CHECK(try_connect(policy, "A", 0x40, 1 * kSec, connect) == Attempt::Connected, "same pair connects at 1 s");
	CHECK(calls == 2, "exactly one more attempt (calls %d)", calls);
	policy.succeeded(); // a frame came through (Spout Capture: first copy)
	CHECK(policy.should_try("A", 0x40, 1 * kSec), "after success, nothing is waiting");
	// A later failure of the same pair is a new failure: logged again.
	CHECK(try_connect(policy, "A", 0x40, 2 * kSec, [] { return false; }) == Attempt::FailedFirst,
	      "failure after a success is logged again");
}

// The pair opens every time but its lock is lost before any frame (a damaged
// keyed mutex): opening alone is not recovery, so the pauses still grow and
// only the first loss is logged.
void test_open_then_lost_backs_off()
{
	RetryPolicy policy;
	const uint64_t expected_at[] = {0, 1, 3, 7, 15, 25};
	uint64_t now = 0;
	int opens = 0, logged = 0;
	for (uint64_t at : expected_at) {
		const int before = opens;
		for (; opens == before && now <= (at + 20) * kSec; now += 100 * kMs) {
			const Attempt a = try_connect(policy, "K", 0x90, now, [&] {
				++opens;
				return true;
			});
			if (a == Attempt::Connected) {
				CHECK(now == at * kSec, "open %d at %.1f s, expected %llu s", opens, now / 1e9,
				      static_cast<unsigned long long>(at));
				logged += policy.failed("K", 0x90, now); // lock lost right away
			}
		}
		if (opens == before) {
			CHECK(false, "no open by %llu s (expected at %llu s)", static_cast<unsigned long long>(at + 20),
			      static_cast<unsigned long long>(at));
			break;
		}
	}
	CHECK(logged == 1, "logged %d times, expected once", logged);
}

// A failure that lasts: pauses 1, 2, 4, 8, then 10 s; logged once.
void test_lasting_failure_backs_off()
{
	RetryPolicy policy;
	int calls = 0;
	auto fail = [&] {
		++calls;
		return false;
	};
	const uint64_t expected_at[] = {0, 1, 3, 7, 15, 25, 35};
	uint64_t now = 0;
	int logged = 0;
	for (uint64_t at : expected_at) {
		// Every 100 ms until the attempt happens (at most 20 s late).
		const int before = calls;
		for (; calls == before && now <= (at + 20) * kSec; now += 100 * kMs) {
			const Attempt a = try_connect(policy, "B", 0x80, now, fail);
			logged += a == Attempt::FailedFirst;
			if (calls != before)
				CHECK(now == at * kSec, "attempt %d at %.1f s, expected %llu s", calls, now / 1e9,
				      static_cast<unsigned long long>(at));
		}
		if (calls == before) {
			CHECK(false, "no attempt by %llu s (expected at %llu s)",
			      static_cast<unsigned long long>((at + 20)), static_cast<unsigned long long>(at));
			break;
		}
	}
	CHECK(logged == 1, "logged %d times, expected once", logged);
	CHECK(RetryPolicy::delay_ns(1) == 1 * kSec && RetryPolicy::delay_ns(4) == 8 * kSec &&
		      RetryPolicy::delay_ns(5) == 10 * kSec && RetryPolicy::delay_ns(50) == 10 * kSec,
	      "delay table");
}

// Another handle or name (the sender restarted or another one is selected) is
// tried at once.
void test_other_pair_tried_at_once()
{
	RetryPolicy policy;
	try_connect(policy, "A", 0x40, 0, [] { return false; });
	CHECK(!policy.should_try("A", 0x40, 10 * kMs), "same pair waits");
	CHECK(policy.should_try("A", 0x44, 10 * kMs), "new handle: at once");
	CHECK(policy.should_try("C", 0x40, 10 * kMs), "other name: at once");
	CHECK(try_connect(policy, "A", 0x44, 10 * kMs, [] { return false; }) == Attempt::FailedFirst,
	      "first failure of the new handle is logged");
}

// retry_now (the Refresh button) ends the pause, without logging again.
void test_retry_now()
{
	RetryPolicy policy;
	try_connect(policy, "A", 0x40, 0, [] { return false; });
	try_connect(policy, "A", 0x40, 1 * kSec, [] { return false; }); // now waits 2 s
	CHECK(!policy.should_try("A", 0x40, 1500 * kMs), "waiting");
	policy.retry_now();
	CHECK(policy.should_try("A", 0x40, 1500 * kMs), "retry_now ends the wait");
	CHECK(try_connect(policy, "A", 0x40, 1500 * kMs, [] { return false; }) == Attempt::Failed,
	      "still the same failure: not logged again");
}

} // namespace

int main()
{
	test_passing_failure_recovers_with_same_handle();
	test_open_then_lost_backs_off();
	test_lasting_failure_backs_off();
	test_other_pair_tried_at_once();
	test_retry_now();
	if (failures == 0)
		std::printf("all spout-retry tests passed\n");
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
