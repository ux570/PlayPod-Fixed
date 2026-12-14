// Host-only fault injection: model a platform libc that rejects absolute
// CLOCK_MONOTONIC sleeps. The production daemon must fall back to relative
// nanosleep and preserve real-time track pacing.
#include <cerrno>
#include <time.h>

extern "C" int __wrap_clock_nanosleep(clockid_t, int, const timespec*, timespec*) {
    return EINVAL;
}
