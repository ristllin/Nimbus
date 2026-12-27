/* Shifts the wall clock of one process by VNMOVE_SHIFT seconds (tools/vn_move): the old hosted releases have no
 * test clock, and a conversation of several days needs one. Built and preloaded by daemons.py; never in an image. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

/* No atol: a newer C library gives it a name the older one in the containers does not have. */
static long shift(void) {
  const char *v = getenv("VNMOVE_SHIFT");
  long n = 0;
  const int back = v && *v == '-';
  for (v = back ? v + 1 : v; v && *v >= '0' && *v <= '9'; ++v) n = n * 10 + (*v - '0');
  return back ? -n : n;
}

#ifdef __APPLE__
static int my_clock_gettime(clockid_t id, struct timespec *ts) {
  const int rc = clock_gettime(id, ts);
  if (rc == 0 && id == CLOCK_REALTIME) ts->tv_sec += shift();
  return rc;
}
static int my_gettimeofday(struct timeval *tv, void *tz) {
  const int rc = gettimeofday(tv, tz);
  if (rc == 0 && tv) tv->tv_sec += shift();
  return rc;
}
static time_t my_time(time_t *out) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  const time_t t = tv.tv_sec + shift();
  if (out) *out = t;
  return t;
}
#define INTERPOSE(mine, real)                                                                      \
  __attribute__((used)) static const struct {                                                      \
    const void *a, *b;                                                                             \
  } interpose_##real __attribute__((section("__DATA,__interpose"))) = {(const void *)(size_t)&mine, \
                                                                       (const void *)(size_t)&real}
INTERPOSE(my_clock_gettime, clock_gettime);
INTERPOSE(my_gettimeofday, gettimeofday);
INTERPOSE(my_time, time);
#else
#include <sys/syscall.h>
#include <unistd.h>
int clock_gettime(clockid_t id, struct timespec *ts) {
  const int rc = (int)syscall(SYS_clock_gettime, id, ts);
  if (rc == 0 && id == CLOCK_REALTIME) ts->tv_sec += shift();
  return rc;
}
int gettimeofday(struct timeval *tv, void *tz) {
  struct timespec ts;
  (void)tz;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return -1;
  tv->tv_sec = ts.tv_sec;
  tv->tv_usec = ts.tv_nsec / 1000;
  return 0;
}
time_t time(time_t *out) {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return (time_t)-1;
  if (out) *out = ts.tv_sec;
  return ts.tv_sec;
}
#endif
