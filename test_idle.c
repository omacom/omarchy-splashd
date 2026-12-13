#include "splash.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_parse_timeout_values(void) {
  assert(idle_parse_timeout_value(NULL) == 0);
  assert(idle_parse_timeout_value("") == 0);
  assert(idle_parse_timeout_value("0") == 0);
  assert(idle_parse_timeout_value("0s") == 0);
  assert(idle_parse_timeout_value("00m") == 0);

  assert(idle_parse_timeout_value("60") == 60);
  assert(idle_parse_timeout_value("90s") == 90);
  assert(idle_parse_timeout_value("2m") == 120);
  assert(idle_parse_timeout_value("060") == 60);

  /* Minimum clamp */
  assert(idle_parse_timeout_value("1") == IDLE_TIMEOUT_MIN_SEC);
  assert(idle_parse_timeout_value("5s") == IDLE_TIMEOUT_MIN_SEC);
  assert(idle_parse_timeout_value("9") == IDLE_TIMEOUT_MIN_SEC);
  assert(idle_parse_timeout_value("10") == 10);

  /* Maximum cap without integer overflow */
  assert(idle_parse_timeout_value("86400") == IDLE_TIMEOUT_MAX_SEC);
  assert(idle_parse_timeout_value("86401") == IDLE_TIMEOUT_MAX_SEC);
  assert(idle_parse_timeout_value("2000m") == IDLE_TIMEOUT_MAX_SEC);
  assert(idle_parse_timeout_value("999999999999999999999999") == IDLE_TIMEOUT_MAX_SEC);
  assert(idle_parse_timeout_value("000000000000000000000060") == 60);

  /* Invalid values are ignored (disabled) */
  const char *invalid[] = { "abc", "-10", "1.5", "60ms", "s", "m", "10x", " 60", "60 " };
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
    assert(idle_parse_timeout_value(invalid[i]) == 0);
  }
}

static void test_parse_cmdline(void) {
  assert(idle_parse_cmdline(NULL) == 0);
  assert(idle_parse_cmdline("quiet splash loglevel=3") == 0);
  assert(idle_parse_cmdline("quiet omarchy.splash.timeout=60 splash") == 60);
  assert(idle_parse_cmdline("quiet\tomarchy.splash.timeout=90s\n") == 90);
  assert(idle_parse_cmdline("omarchy.splash.timeout=2m") == 120);

  /* Last occurrence wins */
  assert(idle_parse_cmdline("omarchy.splash.timeout=60 omarchy.splash.timeout=0") == 0);
  assert(idle_parse_cmdline("omarchy.splash.timeout=60 omarchy.splash.timeout=3m") == 180);
  assert(idle_parse_cmdline("omarchy.splash.timeout=60 omarchy.splash.timeout=bad") == 0);
  assert(idle_parse_cmdline("omarchy.splash.timeout=bad omarchy.splash.timeout=45s") == 45);

  /* Prefix must match a whole token */
  assert(idle_parse_cmdline("foo.omarchy.splash.timeout=60") == 0);

  /* Huge numeric token in cmdline (including >64-byte zero-padded small values) */
  assert(idle_parse_cmdline("omarchy.splash.timeout=999999999999999999999999999999999999999999999999999999999999999999999") == IDLE_TIMEOUT_MAX_SEC);
  assert(idle_parse_cmdline("omarchy.splash.timeout=000000000000000000000000000000000000000000000000000000000000000000000") == 0);
  assert(idle_parse_cmdline("omarchy.splash.timeout=00000000000000000000000000000000000000000000000000000000000000000060") == 60);
  assert(idle_parse_cmdline("omarchy.splash.timeout=0000000000000000000000000000000000000000000000000000000000000000002m") == 120);
}

static void test_resolve_timeout(void) {
  char path[] = "/tmp/omarchy-splashd-cmdline-XXXXXX";
  int fd = mkstemp(path);
  assert(fd >= 0);
  const char *content = "quiet splash omarchy.splash.timeout=45s\n";
  assert(write(fd, content, strlen(content)) == (ssize_t)strlen(content));
  close(fd);

  /* Falls back to cmdline file when env is NULL or empty */
  assert(idle_resolve_timeout(NULL, path) == 45);
  assert(idle_resolve_timeout("", path) == 45);

  /* Explicit env var overrides cmdline, including 0 to disable */
  assert(idle_resolve_timeout("2m", path) == 120);
  assert(idle_resolve_timeout("0", path) == 0);

  unlink(path);

  /* Missing cmdline file leaves timer disabled */
  assert(idle_resolve_timeout(NULL, path) == 0);
}

static void test_timer_lifecycle_and_wakeups(void) {
  IdleTimer t;
  int warn = -1;
  bool urgent = true;

  /* Disabled by default */
  idle_init(&t, 0);
  idle_set_active(&t, true, 1000);
  assert(idle_remaining_sec(&t, 1000) == 0);
  assert(idle_next_wakeup_ms(&t, 1000) == 0);
  assert(!idle_step(&t, 100000, &warn, &urgent));
  assert(warn == 0 && !urgent);

  /* 60s timeout: zero wakeups until the final 15s warning window */
  idle_init(&t, 60);
  idle_set_active(&t, true, 1000);
  assert(idle_remaining_sec(&t, 1000) == 60);
  assert(!idle_step(&t, 1000, &warn, &urgent));
  assert(warn == 0 && !urgent);
  assert(idle_next_wakeup_ms(&t, 1000) == 46000);

  /* Still outside warning 1ms before 15s threshold */
  assert(!idle_step(&t, 45999, &warn, &urgent));
  assert(warn == 0 && !urgent);
  assert(idle_next_wakeup_ms(&t, 45999) == 46000);

  /* Warning begins at 15s left (muted, not urgent), wakes 1s later for 14s */
  assert(!idle_step(&t, 46000, &warn, &urgent));
  assert(warn == 15 && !urgent);
  assert(idle_next_wakeup_ms(&t, 46000) == 47000);

  /* Urgent begins at 5s left */
  assert(!idle_step(&t, 55999, &warn, &urgent));
  assert(warn == 6 && !urgent);
  assert(!idle_step(&t, 56000, &warn, &urgent));
  assert(warn == 5 && urgent);
  assert(idle_next_wakeup_ms(&t, 56000) == 57000);

  /* Final second wakes at exact deadline */
  assert(!idle_step(&t, 60000, &warn, &urgent));
  assert(warn == 1 && urgent);
  assert(idle_next_wakeup_ms(&t, 60000) == 61000);

  /* Expires strictly once at deadline */
  assert(idle_step(&t, 61000, &warn, &urgent));
  assert(warn == 0 && !urgent);
  assert(idle_next_wakeup_ms(&t, 61000) == 0);
  assert(!idle_step(&t, 62000, &warn, &urgent));
}

static void test_activity_and_auto_repeat(void) {
  IdleTimer t;
  int warn = 0;
  bool urgent = false;

  idle_init(&t, 20);
  idle_set_active(&t, true, 1000);

  /* Reach 10s remaining (inside warning window) */
  assert(!idle_step(&t, 11000, &warn, &urgent));
  assert(warn == 10 && !urgent);

  /* Repeated held keys MUST NOT extend the deadline */
  for (uint64_t ms = 11000; ms < 21000; ms += 33) {
    idle_touch_key(&t, true, ms);
  }
  assert(idle_step(&t, 21000, &warn, &urgent));

  /* Reactivating after pause starts a fresh full window */
  idle_set_active(&t, false, 22000);
  assert(idle_next_wakeup_ms(&t, 22000) == 0);
  idle_set_active(&t, true, 25000);
  assert(!idle_step(&t, 35000, &warn, &urgent));
  assert(warn == 10 && !urgent);

  /* A real non-repeat key press resets the deadline and clears warning */
  idle_touch_key(&t, false, 35000);
  assert(!idle_step(&t, 35000, &warn, &urgent));
  assert(warn == 0 && !urgent);
  assert(idle_remaining_sec(&t, 35000) == 20);

  /* Pointer/touch activity resets the deadline too */
  assert(!idle_step(&t, 45000, &warn, &urgent));
  assert(warn == 10 && !urgent);
  idle_touch(&t, 45000);
  assert(!idle_step(&t, 45000, &warn, &urgent));
  assert(warn == 0 && !urgent);
  assert(idle_remaining_sec(&t, 45000) == 20);
}

static void test_short_timeout_and_idempotent_active(void) {
  IdleTimer t;
  int warn = 0;
  bool urgent = false;

  /* 10s timeout (< 15s) shows warning immediately across 10..1 */
  idle_init(&t, 10);
  idle_set_active(&t, true, 5000);
  assert(!idle_step(&t, 5000, &warn, &urgent));
  assert(warn == 10 && !urgent);
  assert(idle_next_wakeup_ms(&t, 5000) == 6000);

  /* Calling idle_set_active(true) while already active does not reset deadline */
  idle_set_active(&t, true, 9000);
  assert(!idle_step(&t, 10000, &warn, &urgent));
  assert(warn == 5 && urgent);

  /* Deactivating cancels pending expiry */
  idle_set_active(&t, false, 12000);
  assert(!idle_step(&t, 20000, &warn, &urgent));
  assert(warn == 0 && !urgent);
}

int main(void) {
  test_parse_timeout_values();
  test_parse_cmdline();
  test_resolve_timeout();
  test_timer_lifecycle_and_wakeups();
  test_activity_and_auto_repeat();
  test_short_timeout_and_idempotent_active();
  puts("ok - all idle timeout tests passed");
  return 0;
}
