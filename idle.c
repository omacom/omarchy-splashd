#include "splash.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static int clamp_timeout(int sec) {
  if (sec <= 0) return 0;
  if (sec < IDLE_TIMEOUT_MIN_SEC) return IDLE_TIMEOUT_MIN_SEC;
  if (sec > IDLE_TIMEOUT_MAX_SEC) return IDLE_TIMEOUT_MAX_SEC;
  return sec;
}

static int parse_timeout_slice(const char *val, size_t len) {
  if (!val || len == 0) return 0;

  int mult = 1;
  if (val[len - 1] == 's') {
    len--;
  } else if (val[len - 1] == 'm') {
    mult = 60;
    len--;
  }
  if (len == 0) return 0;

  /* Validate all remaining bytes are ASCII digits */
  for (size_t i = 0; i < len; i++) {
    if (!isdigit((unsigned char)val[i])) return 0;
  }

  /* Strip leading zeros so huge zero-padded strings never confuse overflow checks */
  size_t start = 0;
  while (start < len && val[start] == '0') start++;
  if (start == len) return 0; /* 0, 0s, 00m disable the timer */

  uint64_t acc = 0;
  for (size_t i = start; i < len; i++) {
    acc = acc * 10ULL + (uint64_t)(val[i] - '0');
    if (acc > (uint64_t)IDLE_TIMEOUT_MAX_SEC) {
      return IDLE_TIMEOUT_MAX_SEC;
    }
  }

  uint64_t secs = acc * (uint64_t)mult;
  if (secs > (uint64_t)IDLE_TIMEOUT_MAX_SEC) return IDLE_TIMEOUT_MAX_SEC;
  return clamp_timeout((int)secs);
}

int idle_parse_timeout_value(const char *val) {
  return val ? parse_timeout_slice(val, strlen(val)) : 0;
}

int idle_parse_cmdline(const char *cmdline) {
  if (!cmdline) return 0;

  static const char prefix[] = "omarchy.splash.timeout=";
  const size_t plen = sizeof(prefix) - 1;
  const char *last_val = NULL;
  size_t last_len = 0;

  const char *p = cmdline;
  while (*p) {
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) break;
    const char *tok = p;
    while (*p && !isspace((unsigned char)*p)) p++;
    size_t tlen = (size_t)(p - tok);
    if (tlen >= plen && memcmp(tok, prefix, plen) == 0) {
      last_val = tok + plen;
      last_len = tlen - plen;
    }
  }

  return last_val ? parse_timeout_slice(last_val, last_len) : 0;
}

int idle_resolve_timeout(const char *env_val, const char *cmdline_path) {
  if (env_val && *env_val) {
    return idle_parse_timeout_value(env_val);
  }
  const char *path = (cmdline_path && *cmdline_path) ? cmdline_path : "/proc/cmdline";
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;

  char buf[4096];
  size_t total = 0;
  while (total + 1 < sizeof(buf)) {
    ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - total);
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (n == 0) break;
    total += (size_t)n;
  }
  close(fd);
  buf[total] = '\0';
  return idle_parse_cmdline(buf);
}

void idle_init(IdleTimer *t, int timeout_sec) {
  if (!t) return;
  t->timeout_sec = clamp_timeout(timeout_sec);
  t->active = false;
  t->triggered = false;
  t->deadline_ms = 0;
}

void idle_set_active(IdleTimer *t, bool active, uint64_t now) {
  if (!t || t->active == active) return;
  t->active = active;
  t->triggered = false;
  if (active && t->timeout_sec > 0) {
    t->deadline_ms = now + (uint64_t)t->timeout_sec * 1000ULL;
  } else {
    t->deadline_ms = 0;
  }
}

void idle_touch(IdleTimer *t, uint64_t now) {
  if (!t || !t->active || t->timeout_sec <= 0 || t->triggered) return;
  t->deadline_ms = now + (uint64_t)t->timeout_sec * 1000ULL;
}

void idle_touch_key(IdleTimer *t, bool is_repeat, uint64_t now) {
  if (is_repeat) return;
  idle_touch(t, now);
}

int idle_remaining_sec(const IdleTimer *t, uint64_t now) {
  if (!t || !t->active || t->timeout_sec <= 0 || t->triggered || t->deadline_ms == 0) {
    return 0;
  }
  if (now >= t->deadline_ms) return 0;
  return (int)((t->deadline_ms - now + 999ULL) / 1000ULL);
}

uint64_t idle_next_wakeup_ms(const IdleTimer *t, uint64_t now) {
  if (!t || !t->active || t->timeout_sec <= 0 || t->triggered || t->deadline_ms == 0) {
    return 0;
  }
  if (now >= t->deadline_ms) return now;

  int rem = idle_remaining_sec(t, now);
  int warn_limit = t->timeout_sec < IDLE_WARNING_SEC ? t->timeout_sec : IDLE_WARNING_SEC;
  if (rem > warn_limit) {
    return t->deadline_ms - (uint64_t)warn_limit * 1000ULL;
  }
  return t->deadline_ms - (uint64_t)(rem - 1) * 1000ULL;
}

bool idle_step(IdleTimer *t, uint64_t now, int *out_warning_sec, bool *out_urgent) {
  int warn = 0;
  bool urgent = false;
  bool expired = false;

  if (t && t->active && t->timeout_sec > 0 && !t->triggered && t->deadline_ms > 0) {
    if (now >= t->deadline_ms) {
      t->triggered = true;
      expired = true;
    } else {
      int rem = idle_remaining_sec(t, now);
      int warn_limit = t->timeout_sec < IDLE_WARNING_SEC ? t->timeout_sec : IDLE_WARNING_SEC;
      if (rem > 0 && rem <= warn_limit) {
        warn = rem;
        urgent = (rem <= IDLE_URGENT_SEC);
      }
    }
  }

  if (out_warning_sec) *out_warning_sec = warn;
  if (out_urgent) *out_urgent = urgent;
  return expired;
}
