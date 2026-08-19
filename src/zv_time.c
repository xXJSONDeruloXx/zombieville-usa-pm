#include "zv_time.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>

#include "ab_port.h"

static int zv_poll_sleep(const struct timespec *request,
                         struct timespec *remaining) {
  uint64_t milliseconds;

  if (!request || request->tv_sec < 0 || request->tv_nsec < 0 ||
      request->tv_nsec >= 1000000000L) {
    errno = EINVAL;
    return -1;
  }

  milliseconds = (uint64_t)request->tv_sec * 1000u;
  milliseconds += ((uint64_t)request->tv_nsec + 999999u) / 1000000u;
  while (milliseconds) {
    int chunk = milliseconds > INT_MAX ? INT_MAX : (int)milliseconds;
    int result = poll(NULL, 0, chunk);
    if (result != 0) {
      if (remaining)
        *remaining = *request;
      return result;
    }
    milliseconds -= (unsigned int)chunk;
  }
  if (remaining)
    remaining->tv_sec = remaining->tv_nsec = 0;
  return 0;
}

int zv_nanosleep(const struct timespec *request, struct timespec *remaining) {
  if (!ab_env_int("ZV_POLL_SLEEP", 0))
    return nanosleep(request, remaining);
  if (ab_env_int("ZV_SLEEP_TRACE", 0))
    ab_log("[time] nanosleep via poll sec=%ld nsec=%ld", request->tv_sec,
           request->tv_nsec);
  return zv_poll_sleep(request, remaining);
}

int zv_usleep(useconds_t microseconds) {
  struct timespec request;

  if (!ab_env_int("ZV_POLL_SLEEP", 0))
    return usleep(microseconds);
  request.tv_sec = microseconds / 1000000u;
  request.tv_nsec = (long)(microseconds % 1000000u) * 1000L;
  return zv_poll_sleep(&request, NULL);
}
