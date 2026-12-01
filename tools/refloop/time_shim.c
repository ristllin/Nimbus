// time_shim - moves a process's wall clock by a fixed offset, from outside the process image (lane E2-Z39 item 7).
//
// The engine-1 eval driver (tests/evals/honesty/driver/hon_driver, any release's binary, v5.2.0's included) reads
// the host clock for its day and its stamps; it has no test clock. So that both arms of a comparison see the
// scenario's date and time on any day and hour, the runner moves this driver's clock to the scenario's moment:
//
//   macOS: DYLD_INSERT_LIBRARIES=time_shim.dylib   (the path the rig uses and tests)
//   Linux: LD_PRELOAD=time_shim.so                 (written, not yet run)
//   NIMBUS_TIME_OFFSET_S=<seconds>                 (added to the real clock; unset or 0: the shim does nothing)
//
// Only the wall clock moves: time(), gettimeofday() and clock_gettime(CLOCK_REALTIME). Monotonic clocks, and so
// every timeout and duration, are untouched.
#ifndef __APPLE__
#define _GNU_SOURCE   // RTLD_NEXT
#include <dlfcn.h>
#endif
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

static long long offset_s(void) {
  static int read = 0;
  static long long off = 0;
  if (!read) {
    const char* v = getenv("NIMBUS_TIME_OFFSET_S");
    off = v ? strtoll(v, NULL, 10) : 0;
    read = 1;
  }
  return off;
}

#ifdef __APPLE__
// dyld interposing: calls from this image still reach the real functions.
static time_t shim_time(time_t* out) {
  const time_t t = time(NULL) + (time_t)offset_s();
  if (out) *out = t;
  return t;
}
static int shim_gettimeofday(struct timeval* tv, void* tz) {
  const int rc = gettimeofday(tv, tz);
  if (rc == 0 && tv) tv->tv_sec += (time_t)offset_s();
  return rc;
}
static int shim_clock_gettime(clockid_t id, struct timespec* ts) {
  const int rc = clock_gettime(id, ts);
  if (rc == 0 && ts && id == CLOCK_REALTIME) ts->tv_sec += (time_t)offset_s();
  return rc;
}
__attribute__((used)) static const struct {
  const void* replacement;
  const void* replacee;
} interposers[] __attribute__((section("__DATA,__interpose"))) = {
    {(const void*)shim_time, (const void*)time},
    {(const void*)shim_gettimeofday, (const void*)gettimeofday},
    {(const void*)shim_clock_gettime, (const void*)clock_gettime},
};
#else
time_t time(time_t* out) {
  static time_t (*real)(time_t*) = 0;
  if (!real) real = (time_t(*)(time_t*))dlsym(RTLD_NEXT, "time");
  const time_t t = real(NULL) + (time_t)offset_s();
  if (out) *out = t;
  return t;
}
int gettimeofday(struct timeval* tv, void* tz) {
  static int (*real)(struct timeval*, void*) = 0;
  if (!real) real = (int (*)(struct timeval*, void*))dlsym(RTLD_NEXT, "gettimeofday");
  const int rc = real(tv, tz);
  if (rc == 0 && tv) tv->tv_sec += (time_t)offset_s();
  return rc;
}
int clock_gettime(clockid_t id, struct timespec* ts) {
  static int (*real)(clockid_t, struct timespec*) = 0;
  if (!real) real = (int (*)(clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
  const int rc = real(id, ts);
  if (rc == 0 && ts && id == CLOCK_REALTIME) ts->tv_sec += (time_t)offset_s();
  return rc;
}
#endif
