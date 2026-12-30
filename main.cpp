#include "display.hpp"
#include "input.hpp"
#include "splash.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>

#define REVEAL_TIMEOUT_MS 15000
#define POINTER_HIDE_MS 3000
#define ROLL_FADE_MS 300
/* On the way to the desktop, which waits for it */
#define ROLL_SETTLE_MS 100
#define ROLL_SETTLE_LIMIT_MS 250

static constexpr char ADOPT_FILE[] = "omarchy-splash-hold/adopt";

uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void write_file_atomic(const char *path, const char *content) {
  char tmp[512];
  snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
  int fd = open(tmp, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    ssize_t unused = write(fd, content, strlen(content));
    (void)unused;
    close(fd);
    return;
  }
  ssize_t unused = write(fd, content, strlen(content));
  (void)unused;
  close(fd);
  rename(tmp, path);
}

static bool read_file_small(const char *path, char *buf, size_t cap) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  ssize_t n = read(fd, buf, cap - 1);
  close(fd);
  if (n < 0) return false;
  buf[n] = '\0';
  return true;
}

/* Parse Layouts.qml labels from comma-separated XKBLAYOUT and XKBVARIANT */
static void parse_layouts(SplashState *ui, const char *layout_env, const char *variant_env) {
  char names[MAX_LAYOUTS][24];
  char vars[MAX_LAYOUTS][24];
  memset(names, 0, sizeof(names));
  memset(vars, 0, sizeof(vars));

  const char *src = (layout_env && *layout_env) ? layout_env : "us";
  int count = 0;
  const char *p = src;
  while (*p && count < MAX_LAYOUTS) {
    const char *c = strchr(p, ',');
    size_t len = c ? (size_t)(c - p) : strlen(p);
    if (len >= sizeof(names[0])) len = sizeof(names[0]) - 1;
    memcpy(names[count], p, len);
    names[count][len] = '\0';
    count++;
    if (!c) break;
    p = c + 1;
  }
  if (count == 0) {
    strcpy(names[0], "us");
    count = 1;
  }

  if (variant_env && *variant_env) {
    int vi = 0;
    p = variant_env;
    while (*p && vi < count) {
      const char *c = strchr(p, ',');
      size_t len = c ? (size_t)(c - p) : strlen(p);
      if (len >= sizeof(vars[0])) len = sizeof(vars[0]) - 1;
      memcpy(vars[vi], p, len);
      vars[vi][len] = '\0';
      vi++;
      if (!c) break;
      p = c + 1;
    }
  }

  ui->layout_count = count;
  ui->layout_index = 0;
  for (int i = 0; i < count; i++) {
    bool shared = false;
    for (int j = 0; j < count; j++) {
      if (j != i && strcmp(names[i], names[j]) == 0) {
        shared = true;
        break;
      }
    }
    char raw[64];
    if (shared && vars[i][0]) {
      snprintf(raw, sizeof(raw), "%.23s %.23s", names[i], vars[i]);
    } else {
      snprintf(raw, sizeof(raw), "%.23s", names[i]);
    }
    for (size_t k = 0; raw[k]; k++) raw[k] = (char)toupper((unsigned char)raw[k]);
    snprintf(ui->layout_labels[i], sizeof(ui->layout_labels[i]), "%.31s", raw);
  }
}

static bool point_in_rect(double x, double y, Rect r) {
  return r.w > 0 && r.h > 0 && x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

static bool same_inode(const struct stat &a, const struct stat &b) {
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

class App final : public InputHandler {
 public:
  SplashState ui = {};
  Renderer *renderer = nullptr;
  std::unique_ptr<Display> display;
  std::unique_ptr<Input> input;

  int inotify_fd = -1;
  int sig_fd = -1;
  int run_dirfd = -1;

  int request_id = 0;
  int submitted_id = 0;
  int unlocked_id = 0;
  char request_cmd[1024] = {};
  int request_fifo = -1;
  bool request_continuous = false; /* no observed gap since request_id */
  bool retry_pending = false;      /* local failure, before Plymouth's next request */

  pid_t unlock_pid = 0;
  int unlock_status = -1;
  bool dirty = false;
  bool running = true;
  bool dismissed = false;
  bool init_failed = false;
  bool device_lost = false;
  bool ready_written = false;

  /* The wordmark's rolling bars: when they started (0 at rest), and its last fade */
  uint64_t roll_start_ms = 0;
  uint64_t roll_fade_start_ms = 0;
  int roll_fade_ms = 0;
  int roll_fade_from = 0;
  int roll_target = 0;

  /* The state the displays' damage was last worked out from, without the password */
  SplashState damaged = {};
  Hyprutils::Memory::CWeakPointer<Aquamarine::IOutput> pointer_owner;

  bool pointer_on(const Output &out) const {
    return display->pointer_output() == &out && pointer_owner.lock() == out.aq;
  }

  bool draw(Output &out, uint32_t *pixels, int width, int height, int stride_px, const Box &clip) {
    renderer_draw(renderer, pixels, width, height, stride_px, out.scale, &ui, &clip,
                  pointer_on(out), &out.eye_rect, &out.layout_rect);
    return ui.phase == PHASE_PASSWORD && ui.password_revealed;
  }

  void sync_damaged_state() {
    damaged = ui;
    explicit_bzero(damaged.password, sizeof(damaged.password));
    dirty = false;
  }

  /* Each display draws what changed since the last call */
  void damage(const Output *drawing = nullptr) {
    if (!dirty) return;

    const SplashState before = damaged;
    sync_damaged_state();

    for (const auto &out : display->outputs) {
      Box boxes[RENDERER_MAX_DAMAGE];
      int n = renderer_damage(renderer, out->pixel_w, out->pixel_h, out->scale,
                              pointer_on(*out), &before, &ui, boxes);
      display->damage(*out, boxes, n, out.get() != drawing);
    }
  }

  /* Once every display shows its first frame, as opening input devices can take long */
  bool start_input() {
    input = Input::create(getenv("OMARCHY_SPLASH_XKBMODEL"),
                          getenv("OMARCHY_SPLASH_XKBLAYOUT"),
                          getenv("OMARCHY_SPLASH_XKBVARIANT"),
                          getenv("OMARCHY_SPLASH_XKBOPTIONS"),
                          *this, ui);
    if (!input) {
      fprintf(stderr, "omarchy-splashd: failed to initialize input\n");
      return false;
    }
    input->watch(*display->backend);
    if (!display->backend->startInput()) {
      fprintf(stderr, "omarchy-splashd: cannot open the input devices\n");
      return false;
    }
    return true;
  }

  void touch_reveal_timer() {
    if (ui.password_revealed && !ui.password_reveal_held) {
      ui.reveal_deadline_ms = now_ms() + REVEAL_TIMEOUT_MS;
    }
  }

  void set_revealed(bool shown, bool held) {
    bool active = shown && ui.phase == PHASE_PASSWORD;
    ui.password_reveal_held = held && active;
    ui.password_revealed = active;
    ui.reveal_deadline_ms = (active && !ui.password_reveal_held) ? (now_ms() + REVEAL_TIMEOUT_MS) : 0;
    dirty = true;
  }

  void hide_pointer() {
    if (ui.pointer_visible) {
      ui.pointer_visible = false;
      ui.pointer_hide_ms = 0;
      dirty = true;
    }
  }

  void clear_password() {
    explicit_bzero(ui.password, sizeof(ui.password));
    ui.password_len = 0;
    ui.password_serial++;
    if (input) input->reset_compose();
  }

  void reset_prompt() {
    clear_password();
    ui.password_failed = false;
    set_revealed(false, false);
    ui.pointer_visible = false;
    ui.pointer_hide_ms = 0;
    ui.pointer_centered = false;
    ui.pointer_x = ui.pointer_y = 0;
  }

  void enter_progress() {
    reset_prompt();
    retry_pending = false;
    ui.phase = PHASE_PROGRESS;
  }

  /* Spawn /usr/lib/omarchy-splash/answer <id> <args...> with password on stdin */
  void submit_password() {
    if (ui.phase != PHASE_PASSWORD || request_id <= submitted_id || unlock_pid > 0) return;
    if (!request_cmd[0]) return;

    char pw[MAX_PASSWORD_BYTES];
    size_t pw_len = ui.password_len;
    memcpy(pw, ui.password, pw_len);
    pw[pw_len] = '\0';

    /* Split request_cmd on spaces without a shell, matching Plymouth & shell.qml */
    char cmd_copy[1024];
    snprintf(cmd_copy, sizeof(cmd_copy), "%s", request_cmd);
    char *argv[64];
    char id_str[32];
    snprintf(id_str, sizeof(id_str), "%d", request_id);
    int argc = 0;
    argv[argc++] = (char *)SPLASH_ANSWER_BIN;
    argv[argc++] = id_str;

    char *save = NULL;
    for (char *tok = strtok_r(cmd_copy, " ", &save); tok && argc < 63; tok = strtok_r(NULL, " ", &save)) {
      if (*tok) argv[argc++] = tok;
    }
    argv[argc] = NULL;

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
      explicit_bzero(pw, sizeof(pw));
      ui.password_failed = true;
      ui.phase = PHASE_PASSWORD;
      dirty = true;
      return;
    }

    pid_t pid = fork();
    if (pid < 0) {
      close(pipefd[0]);
      close(pipefd[1]);
      explicit_bzero(pw, sizeof(pw));
      ui.password_failed = true;
      ui.phase = PHASE_PASSWORD;
      dirty = true;
      return;
    }

    if (pid == 0) {
      close(pipefd[1]);
      dup2(pipefd[0], STDIN_FILENO);
      close(pipefd[0]);
      sigset_t empty;
      sigemptyset(&empty);
      sigprocmask(SIG_SETMASK, &empty, NULL);
      signal(SIGPIPE, SIG_DFL);
      execv(SPLASH_ANSWER_BIN, argv);
      _exit(127);
    }

    submitted_id = request_id;
    unlock_pid = pid;
    enter_progress();

    close(pipefd[0]);
    size_t off = 0;
    while (off < pw_len) {
      ssize_t w = write(pipefd[1], pw + off, pw_len - off);
      if (w < 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (w == 0) break;
      off += (size_t)w;
    }
    close(pipefd[1]);
    explicit_bzero(pw, sizeof(pw));
  }

  struct Request {
    bool present = false;
    int id = 0;
    char cmd[sizeof(request_cmd)] = {};
  };

  Request read_request_file() {
    Request req;
    char buf[1536];
    req.present = read_file_small(SPLASH_RUN_DIR "/request", buf, sizeof(buf));
    if (!req.present) return req;

    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
      if (strncmp(line, "id=", 3) == 0) {
        req.id = atoi(line + 3);
      } else if (strncmp(line, "command=", 8) == 0) {
        snprintf(req.cmd, sizeof(req.cmd), "%s", line + 8);
      }
    }
    if (!req.cmd[0]) req.id = 0;
    return req;
  }

  bool read_protocol_updates() {
    if (inotify_fd < 0) return false;
    alignas(struct inotify_event) char buf[4096];
    ssize_t n;
    do {
      n = read(inotify_fd, buf, sizeof(buf));
    } while (n < 0 && errno == EINTR);

    bool changed = false;
    for (ssize_t off = 0; off < n;) {
      const auto &ev = *reinterpret_cast<const struct inotify_event *>(buf + off);
      off += sizeof(ev) + ev.len;
      if (ev.mask & IN_Q_OVERFLOW) {
        request_continuous = false;
        changed = true;
      } else if (ev.len && strcmp(ev.name, "request") == 0) {
        if (ev.mask & IN_DELETE) request_continuous = false;
        changed = true;
      } else if (ev.len && (strcmp(ev.name, "unlocked") == 0 || strcmp(ev.name, "answering") == 0)) {
        changed = true;
      }
    }
    return changed;
  }

  void refresh_protocol() {
    Request req;
    int answering_id, fifo;
    struct stat inode = {};
    bool stable_fifo;

    read_protocol_updates();
    for (int pass = 0; ; pass++) {
      /* Plymouth unlinks request before answering. Don't mistake a marker
       * cleaned up after reading an old request for a helper that never ran. */
      char buf[64];
      answering_id = read_file_small(SPLASH_RUN_DIR "/answering", buf, sizeof(buf)) ? atoi(buf) : 0;

      /* Plymouth creates one result FIFO per ask, not per retry. O_PATH pins
       * its inode without becoming a reader or writer. Sample around request
       * so a replaced FIFO cannot be associated with the previous ask. */
      fifo = open(SPLASH_RUN_DIR "/result", O_PATH | O_NOFOLLOW | O_CLOEXEC);
      bool have_fifo = fifo >= 0 && fstat(fifo, &inode) == 0 && S_ISFIFO(inode.st_mode);
      if (!have_fifo && fifo >= 0) {
        close(fifo);
        fifo = -1;
      }

      req = read_request_file();
      struct stat after;
      bool still_fifo = lstat(SPLASH_RUN_DIR "/result", &after) == 0 && S_ISFIFO(after.st_mode);
      stable_fifo = have_fifo == still_fifo && (!have_fifo || same_inode(inode, after));

      /* Remember notifications even if the matching request isn't current yet. */
      if (read_file_small(SPLASH_RUN_DIR "/unlocked", buf, sizeof(buf))) {
        int id = atoi(buf);
        if (id > unlocked_id) unlocked_id = id;
      }

      /* Re-read once for changes queued during the snapshot. Further events
       * stay queued for the next poll rather than delaying input indefinitely. */
      if (pass || !read_protocol_updates()) break;
      if (fifo >= 0) close(fifo);
    }

    if (!req.present || !stable_fifo) request_continuous = false;
    if (!req.present && request_fifo >= 0) {
      close(request_fifo);
      request_fifo = -1;
    }

    if (unlock_pid > 0) {
      if (fifo >= 0) close(fifo);
      return; /* Leave the submitted request current until its helper exits. */
    }

    int status = unlock_status;
    unlock_status = -1;
    bool failed = status > 0 && submitted_id != unlocked_id;
    if (status == 127 && failed && req.id == submitted_id && answering_id != submitted_id) {
      /* The helper never started and Plymouth is still waiting for it. */
      if (fifo >= 0) close(fifo);
      fprintf(stderr, "omarchy-splashd: failed to execute %s\n", SPLASH_ANSWER_BIN);
      on_dismiss();
      return;
    }

    bool new_request = req.id > request_id;
    bool fresh_prompt = false;
    if (new_request) {
      /* Without a FIFO marker, the adjacent ID and command are all a legacy
       * writer provides. Don't infer a retry if a delete could still be queued. */
      struct stat previous;
      pollfd pending = { .fd = inotify_fd, .events = POLLIN, .revents = 0 };
      bool same_ask = request_fifo < 0 && fifo < 0
        ? poll(&pending, 1, 0) == 0
        : request_fifo >= 0 && fifo >= 0 && fstat(request_fifo, &previous) == 0 && same_inode(previous, inode);
      fresh_prompt = !(request_continuous && same_ask && (retry_pending || failed) &&
                       req.id - request_id == 1 && strcmp(req.cmd, request_cmd) == 0);
      if (request_fifo >= 0) close(request_fifo);
      request_fifo = fifo;
      fifo = -1;
      request_continuous = stable_fifo;
      request_id = req.id;
      snprintf(request_cmd, sizeof(request_cmd), "%s", req.cmd);
      retry_pending = false;
    }
    if (fifo >= 0) close(fifo);

    if (request_id == 0) return;
    if (unlocked_id == request_id || (answering_id == request_id && submitted_id < request_id)) {
      /* A matching answering marker also covers a result pending in the
       * FIFO after a display restart; don't submit it a second time. */
      submitted_id = request_id;
      if (ui.phase != PHASE_PROGRESS) enter_progress();
    } else if (!req.present) {
      if (ui.phase == PHASE_PASSWORD) enter_progress();
    } else if (new_request || (failed && req.id == submitted_id && request_id == submitted_id)) {
      /* After a local failure, typing can start before the new ID is posted,
       * but Enter still cannot submit the already answered ID again. */
      retry_pending = !new_request;
      if (fresh_prompt) reset_prompt();
      else if (failed) ui.password_failed = true;
      ui.phase = PHASE_PASSWORD;
      dirty = true;
    }
  }

  void read_message_file() {
    char buf[MAX_MESSAGE_BYTES];
    if (!read_file_small(SPLASH_RUN_DIR "/message", buf, sizeof(buf))) return;
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) {
      buf[--len] = '\0';
    }
    if (strcmp(ui.message, buf) != 0) {
      snprintf(ui.message, sizeof(ui.message), "%s", buf);
      dirty = true;
    }
  }

  /* Input */
  void on_append(const char *utf8) override {
    if (ui.phase != PHASE_PASSWORD) return;
    hide_pointer();
    /* Filter C0, DEL, C1 (U+0080..U+009F = 0xC2 0x80..0x9F) */
    const unsigned char *p = (const unsigned char *)utf8;
    bool changed = false;
    while (*p && ui.password_len + 4 < MAX_PASSWORD_BYTES) {
      if (*p < 0x20 || *p == 0x7f) { p++; continue; }
      if (p[0] == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f) { p += 2; continue; }
      ui.password[ui.password_len++] = (char)*p++;
      changed = true;
    }
    ui.password[ui.password_len] = '\0';
    if (changed) {
      ui.password_serial++;
      ui.password_failed = false;
      touch_reveal_timer();
      dirty = true;
    }
  }

  void on_remove_last() override {
    if (ui.phase != PHASE_PASSWORD) return;
    hide_pointer();
    if (ui.password_len > 0) {
      size_t len = ui.password_len - 1;
      while (len > 0 && ((unsigned char)ui.password[len] & 0xc0) == 0x80) len--;
      ui.password[len] = '\0';
      ui.password_len = len;
      ui.password_serial++;
      dirty = true;
    }
    touch_reveal_timer();
  }

  void on_clear() override {
    if (ui.phase != PHASE_PASSWORD) return;
    hide_pointer();
    if (ui.password_len > 0) {
      clear_password();
      dirty = true;
    }
    touch_reveal_timer();
  }

  void on_submit() override {
    submit_password();
  }

  void on_dismiss() override {
    dismissed = true;
    write_file_atomic(SPLASH_RUN_DIR "/dismissed", "1\n");
    running = false;
  }

  void on_toggle_reveal() override {
    set_revealed(!ui.password_revealed, false);
  }

  void on_hold_reveal(bool down) override {
    if (down) {
      set_revealed(true, true);
    } else if (ui.password_reveal_held) {
      set_revealed(false, false);
    }
  }

  void on_next_layout() override {
    if (ui.layout_count <= 1) return;
    ui.layout_index = (ui.layout_index + 1) % ui.layout_count;
    ui.layout_flash_start_ms = now_ms();
    input->set_layout_index(ui.layout_index);
    input->reset_compose();
    touch_reveal_timer();
    dirty = true;
  }

  void move_pointer(const Output &out, double x, double y) {
    /* No surviving output had a cursor when the old target disappeared. */
    if (!pointer_on(out)) damaged.pointer_visible = false;
    pointer_owner = out.aq;
    ui.pointer_x = std::clamp(x, 0.0, std::max(0.0, out.logical_w - 1));
    ui.pointer_y = std::clamp(y, 0.0, std::max(0.0, out.logical_h - 1));
    ui.pointer_centered = true;
    ui.pointer_visible = true;
    ui.pointer_hide_ms = now_ms() + POINTER_HIDE_MS;
    dirty = true;
  }

  void on_pointer_move(double dx, double dy) override {
    const Output *out = display->pointer_output();
    if (ui.phase != PHASE_PASSWORD || !out) return;
    bool placed = ui.pointer_centered && pointer_on(*out);
    double x = placed ? ui.pointer_x : out->logical_w * 0.5;
    double y = placed ? ui.pointer_y : out->logical_h * 0.5;
    move_pointer(*out, x + dx, y + dy);
  }

  void on_pointer_move_abs(double nx, double ny) override {
    const Output *out = display->pointer_output();
    if (ui.phase != PHASE_PASSWORD || !out) return;
    move_pointer(*out, nx * out->logical_w, ny * out->logical_h);
  }

  void handle_hit_output(const Output &out, double lx, double ly) {
    if (ui.phase != PHASE_PASSWORD) return;
    if (point_in_rect(lx, ly, out.eye_rect)) {
      on_toggle_reveal();
    } else if (point_in_rect(lx, ly, out.layout_rect)) {
      on_next_layout();
    }
  }

  void on_pointer_click() override {
    const Output *out = display->pointer_output();
    if (!ui.pointer_visible || !out || !pointer_on(*out)) return;
    handle_hit_output(*out, ui.pointer_x, ui.pointer_y);
  }

  void on_touch_tap(double nx, double ny) override {
    const Output *target = display->pointer_output();
    if (!target) return;

    /* Prefer a lit internal panel (eDP/DSI/LVDS) for laptop touchscreens. */
    for (const auto &out : display->outputs) {
      if (out->lit && out->internal) {
        target = out.get();
        break;
      }
    }

    handle_hit_output(*target, nx * target->logical_w, ny * target->logical_h);
  }

  void on_power_button() override {
    pid_t pid = fork();
    if (pid == 0) {
      sigset_t empty;
      sigemptyset(&empty);
      sigprocmask(SIG_SETMASK, &empty, NULL);
      execl(SPLASH_POWER_BIN, SPLASH_POWER_BIN, (char *)NULL);
      _exit(127);
    }
  }

  void fade_roll(int target, int duration_ms, uint64_t now) {
    if (roll_start_ms == 0) roll_start_ms = now;
    roll_target = target;
    roll_fade_from = ui.roll_level;
    roll_fade_start_ms = now;
    roll_fade_ms = duration_ms;
  }

  /* Whether the roll is fading, which changes every frame, unlike its steps */
  bool step_roll(uint64_t now) {
    if (roll_start_ms == 0) return false;

    int level = roll_target;
    uint64_t elapsed = now - roll_fade_start_ms;
    if (elapsed < (uint64_t)roll_fade_ms) {
      level = roll_fade_from + (roll_target - roll_fade_from) * (int)elapsed / roll_fade_ms;
    }
    uint64_t steps = (now - roll_start_ms) / ROLL_STEP_MS;
    int step = (int)(steps % ROLL_STEPS);
    int frame = roll_target > 0 ? (int)(steps / PICTURE_FRAME_STEPS) : 0;
    if (level != ui.roll_level || step != ui.roll_step || frame != ui.picture_frame) dirty = true;
    ui.roll_level = level;
    ui.roll_step = step;
    ui.picture_frame = frame;

    bool fading = elapsed < (uint64_t)roll_fade_ms;
    if (!fading && roll_target == 0) roll_start_ms = 0;
    return fading;
  }

  bool step_animations(uint64_t now) {
    ui.now_ms = now;

    /* The bars roll from the password's submission until the desktop takes over */
    int target = ui.phase == PHASE_PROGRESS ? ROLL_LEVEL_MAX : 0;
    if (target != roll_target) fade_roll(target, ROLL_FADE_MS, now);
    bool animating = step_roll(now);

    if (ui.layout_flash_start_ms > 0) {
      if (now - ui.layout_flash_start_ms >= 450) {
        ui.layout_flash_start_ms = 0;
      } else {
        animating = true;
      }
      dirty = true;
    }

    if (ui.reveal_deadline_ms > 0 && now >= ui.reveal_deadline_ms) {
      set_revealed(false, false);
    }

    if (ui.pointer_hide_ms > 0 && now >= ui.pointer_hide_ms) {
      hide_pointer();
    }

    return animating;
  }

  /* Puts the wordmark at rest, as the desktop's startup cover draws it, before the last frames
   * are left on screen for it */
  void settle_roll() {
    if (roll_start_ms == 0) return;

    uint64_t start = now_ms();
    fade_roll(0, ROLL_SETTLE_MS, start);

    std::vector<pollfd> pfds;
    for (uint64_t now = start; now - start < ROLL_SETTLE_LIMIT_MS; now = now_ms()) {
      step_roll(now);
      damage();
      if (roll_start_ms == 0 && display->idle()) return;

      const auto &backend_fds = display->poll_fds();
      pfds.clear();
      for (const auto &bfd : backend_fds) pfds.push_back({ .fd = bfd->fd, .events = POLLIN, .revents = 0 });
      if (poll(pfds.data(), (nfds_t)pfds.size(), 8) < 0 && errno != EINTR) return;
      for (size_t i = 0; i < backend_fds.size(); i++) {
        if ((pfds[i].revents & POLLIN) && backend_fds[i]->onSignal) backend_fds[i]->onSignal();
        if (display->poll_fds_stale()) break;
      }

      if (display->lost_last_display()) {
        device_lost = true;
        return;
      }
    }
  }

  /* Handles the signals that came: whether one asks to stop */
  bool has_pending_stop_signal() {
    if (sig_fd < 0) return false;
    struct signalfd_siginfo si;
    while (read(sig_fd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
      if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT || si.ssi_signo == SIGHUP) {
        running = false;
      } else if (si.ssi_signo == SIGCHLD) {
        reap_children();
      }
    }
    return !running;
  }

  void reap_children() {
    int wstatus = 0;
    pid_t wpid;
    while ((wpid = waitpid(-1, &wstatus, WNOHANG)) > 0) {
      if (wpid != unlock_pid) continue;
      unlock_pid = 0;
      unlock_status = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : 1;
    }
  }

  /* Input and the displays go first, the console's VT back last */
  void cleanup() {
    if (display) {
      /* Only a successful fast handoff leaves the splash for the compositor. */
      int ret = run_dirfd >= 0 ? unlinkat(run_dirfd, ADOPT_FILE, 0) : unlink(SPLASH_ADOPT_PATH);
      if (ret < 0 && errno != ENOENT)
        fprintf(stderr, "omarchy-splashd: cannot cancel display adoption: %s\n", strerror(errno));
    }

    input.reset();
    display.reset();
    if (renderer) {
      renderer_destroy(renderer);
      renderer = nullptr;
    }
    if (inotify_fd >= 0) close(inotify_fd);
    if (sig_fd >= 0) close(sig_fd);
    if (run_dirfd >= 0) close(run_dirfd);
    if (request_fifo >= 0) close(request_fifo);
    inotify_fd = sig_fd = run_dirfd = request_fifo = -1;
  }

  int run();
};

static int run_preview(int argc, char **argv) {
  int w = 1280, h = 800, scale = 1;
  const char *out_path = NULL;
  const char *phase_str = "splash";
  const char *pw = "";
  const char *layouts = "us";
  const char *variants = "";
  const char *msg = "";
  const char *colors_path = NULL;
  const char *picture_path = NULL;
  bool revealed = false, failed = false, cursor = false, flash = false;
  int roll_ms = -1;

  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--phase") == 0 && i + 1 < argc) phase_str = argv[++i];
    else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
    else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) w = atoi(argv[++i]);
    else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) h = atoi(argv[++i]);
    else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) scale = atoi(argv[++i]);
    else if (strcmp(argv[i], "--password") == 0 && i + 1 < argc) pw = argv[++i];
    else if (strcmp(argv[i], "--layouts") == 0 && i + 1 < argc) layouts = argv[++i];
    else if (strcmp(argv[i], "--variants") == 0 && i + 1 < argc) variants = argv[++i];
    else if (strcmp(argv[i], "--message") == 0 && i + 1 < argc) msg = argv[++i];
    else if (strcmp(argv[i], "--colors") == 0 && i + 1 < argc) colors_path = argv[++i];
    else if (strcmp(argv[i], "--picture") == 0 && i + 1 < argc) picture_path = argv[++i];
    else if (strcmp(argv[i], "--progress") == 0 && i + 1 < argc) i++;
    else if (strcmp(argv[i], "--roll") == 0 && i + 1 < argc) roll_ms = atoi(argv[++i]);
    else if (strcmp(argv[i], "--revealed") == 0) revealed = true;
    else if (strcmp(argv[i], "--failed") == 0) failed = true;
    else if (strcmp(argv[i], "--cursor") == 0) cursor = true;
    else if (strcmp(argv[i], "--flash") == 0) flash = true;
  }

  if (!out_path) {
    fprintf(stderr, "usage: omarchy-splashd --render-preview --out file.ppm [options]\n");
    return 1;
  }

  SplashState ui;
  memset(&ui, 0, sizeof(ui));
  splash_colors_load(&ui.colors, colors_path);
  parse_layouts(&ui, layouts, variants);
  if (strcmp(phase_str, "password") == 0) ui.phase = PHASE_PASSWORD;
  else if (strcmp(phase_str, "progress") == 0) ui.phase = PHASE_PROGRESS;
  else ui.phase = PHASE_SPLASH;
  snprintf(ui.password, sizeof(ui.password), "%s", pw);
  ui.password_len = strlen(ui.password);
  ui.password_revealed = revealed;
  ui.password_failed = failed;
  snprintf(ui.message, sizeof(ui.message), "%s", msg);
  ui.now_ms = 1000;
  if (flash) ui.layout_flash_start_ms = 900;
  if (roll_ms >= 0) {
    ui.roll_step = roll_ms / ROLL_STEP_MS % ROLL_STEPS;
    ui.picture_frame = roll_ms / ROLL_STEP_MS / PICTURE_FRAME_STEPS;
    ui.roll_level = std::min(roll_ms, ROLL_FADE_MS) * ROLL_LEVEL_MAX / ROLL_FADE_MS;
  }
  if (cursor) {
    ui.pointer_visible = true;
    ui.pointer_x = (double)w / scale * 0.5 + 115.0;
    ui.pointer_y = (double)h / scale * 0.5 + 135.0;
  }

  Renderer *r = renderer_create(SPLASH_FONT_PATH);
  if (r) renderer_load_picture(r, picture_path);
  std::vector<uint32_t> buf((size_t)w * (size_t)h);
  if (!r) return 1;

  renderer_draw(r, buf.data(), w, h, w, scale, &ui, NULL, true, NULL, NULL);
  bool ok = renderer_write_ppm(out_path, buf.data(), w, h);
  renderer_destroy(r);
  return ok ? 0 : 1;
}

int App::run() {
  splash_colors_load(&ui.colors, SPLASH_RUN_DIR "/colors");
  parse_layouts(&ui, getenv("OMARCHY_SPLASH_XKBLAYOUT"), getenv("OMARCHY_SPLASH_XKBVARIANT"));

  int forced_scale = 0;
  const char *scale_env = getenv("OMARCHY_SPLASH_SCALE");
  if (scale_env && *scale_env) forced_scale = atoi(scale_env);

  /* Block termination signals before the display switches the VT to graphics mode
   * so an early TERM/INT/HUP still runs cleanup() and restores the console. */
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGTERM);
  sigaddset(&mask, SIGINT);
  sigaddset(&mask, SIGHUP);
  sigaddset(&mask, SIGCHLD);
  sigprocmask(SIG_BLOCK, &mask, NULL);
  sig_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

  /* Pre-open /run before switch_root empties / */
  run_dirfd = open("/run", O_RDONLY | O_DIRECTORY | O_CLOEXEC);

  /* Before the displays, whose first frames it draws */
  renderer = renderer_create(SPLASH_FONT_PATH);
  if (renderer) renderer_load_picture(renderer, SPLASH_RUN_DIR "/picture");
  if (!renderer) {
    cleanup();
    return 1;
  }

  display = Display::create(
    forced_scale,
    [this](Output &out) { damage(&out); },
    [this](Output &out, uint32_t *px, int w, int h, int stride, const Box &clip) {
      return draw(out, px, w, h, stride, clip);
    });
  if (!display) {
    fprintf(stderr, "omarchy-splashd: cannot create the DRM backend\n");
    cleanup();
    return 1;
  }

  /* The displays draw whole first frames, then what changes from here */
  sync_damaged_state();

  if (!display->start()) {
    const char *devices = getenv("AQ_DRM_DEVICES");
    fprintf(stderr, "omarchy-splashd: no usable DRM outputs on %s\n", devices ? devices : "any GPU");
    cleanup();
    return 1;
  }

  if (has_pending_stop_signal()) {
    cleanup();
    return 0;
  }

  /* Watch /run/omarchy-splash for request, unlocked and message files.
   * Require a working watch before advertising ready so password requests
   * written afterwards are never missed. */
  inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotify_fd < 0 ||
      inotify_add_watch(inotify_fd, SPLASH_RUN_DIR, IN_MOVED_TO | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE) < 0) {
    fprintf(stderr, "omarchy-splashd: failed to watch %s: %s\n", SPLASH_RUN_DIR, strerror(errno));
    cleanup();
    return 1;
  }

  /* Pick up any request, unlocked notification or message written before we started */
  refresh_protocol();
  read_message_file();

  /* If a stop signal arrived during startup, restore VT without advertising ready */
  if (has_pending_stop_signal()) {
    cleanup();
    return 0;
  }

  std::vector<pollfd> pfds;
  while (running) {
    uint64_t now = now_ms();
    bool animating = step_animations(now);

    damage();

    int timeout_ms = -1;
    if (animating) {
      timeout_ms = 16; /* ~60 fps while the layout switch flashes or the roll fades */
    }
    uint64_t next_deadline = 0;
    uint64_t rep = input ? input->next_repeat_ms() : 0;
    if (rep > 0 && (next_deadline == 0 || rep < next_deadline)) next_deadline = rep;
    if (ui.reveal_deadline_ms > 0 && (next_deadline == 0 || ui.reveal_deadline_ms < next_deadline)) {
      next_deadline = ui.reveal_deadline_ms;
    }
    if (ui.pointer_hide_ms > 0 && (next_deadline == 0 || ui.pointer_hide_ms < next_deadline)) {
      next_deadline = ui.pointer_hide_ms;
    }
    if (roll_start_ms > 0) {
      uint64_t step = now + ROLL_STEP_MS - (now - roll_start_ms) % ROLL_STEP_MS;
      if (next_deadline == 0 || step < next_deadline) next_deadline = step;
    }
    if (next_deadline > 0) {
      int delta = next_deadline > now ? (int)(next_deadline - now) : 0;
      if (timeout_ms < 0 || delta < timeout_ms) timeout_ms = delta;
    }

    /* The startup stop checks can reap a helper before this poll. */
    if (unlock_status >= 0) timeout_ms = 0;

    /* signalfd, inotify, then the backend's: DRM events, libinput, udev, idle frames */
    const auto &backend_fds = display->poll_fds();
    pfds.clear();
    pfds.push_back({ .fd = sig_fd, .events = POLLIN, .revents = 0 });
    pfds.push_back({ .fd = inotify_fd, .events = POLLIN, .revents = 0 });
    for (const auto &bfd : backend_fds) pfds.push_back({ .fd = bfd->fd, .events = POLLIN, .revents = 0 });

    int prc = poll(pfds.data(), (nfds_t)pfds.size(), timeout_ms);
    if (prc < 0) {
      if (errno == EINTR) continue;
      break;
    }

    if ((pfds[0].revents & POLLIN) && has_pending_stop_signal()) break;

    if ((pfds[1].revents & POLLIN) || unlock_status >= 0) {
      refresh_protocol();
      read_message_file();
    }

    /* An input handler may have ended the splash (Escape): draw nothing more */
    for (size_t i = 0; i < backend_fds.size() && running; i++) {
      if ((pfds[i + 2].revents & POLLIN) && backend_fds[i]->onSignal) backend_fds[i]->onSignal();
      /* The rest may belong to a GPU that just went away: poll them again */
      if (display->poll_fds_stale()) break;
    }

    if (!running) break;

    if (input) input->handle_repeat(now_ms());

    if (display->lost_last_display()) {
      device_lost = true;
      break;
    }

    /* Opening input takes long, and a stop that came before or meanwhile wins over ready */
    if (!input && display->ready() && display->first_frames()) {
      if (has_pending_stop_signal()) break;
      if (!start_input()) {
        init_failed = true;
        break;
      }
      if (has_pending_stop_signal()) break;
    }

    /* Ready once a display is lit and input is initialized; keyboards can arrive later. */
    if (!ready_written && input && display->ready()) {
      char pidbuf[32];
      snprintf(pidbuf, sizeof(pidbuf), "%d\n", (int)getpid());
      write_file_atomic(SPLASH_RUN_DIR "/splashd.pid", pidbuf);
      write_file_atomic(SPLASH_RUN_DIR "/ready", "1\n");
      ready_written = true;
    }

    if (!ready_written && display->init_failed()) {
      fprintf(stderr, "omarchy-splashd: no usable display after the first frame attempts\n");
      init_failed = true;
      break;
    }
  }

  clear_password();

  /* Keep console in graphics mode if omarchy-splash-hold is adopting the display.
   * Neither the displayed frame nor a queued flip may show the password. */
  bool adopting = (run_dirfd >= 0)
    ? (faccessat(run_dirfd, ADOPT_FILE, F_OK, 0) == 0)
    : (access(SPLASH_ADOPT_PATH, F_OK) == 0);
  if (adopting && ready_written && !dismissed && !device_lost && !init_failed) settle_roll();
  bool restore_vt = dismissed || device_lost || init_failed ||
                    !ready_written || !adopting || display->any_revealed();
  if (!restore_vt) {
    /* Fast graphical handoff: leave the last frames on screen, drop DRM master,
     * signal omarchy-splash-stop via pre-opened /run dirfd (survives switch_root),
     * and let the kernel reclaim remaining memory/fds immediately. */
    display->handoff();
    if (run_dirfd >= 0) {
      int rfd = openat(run_dirfd, "omarchy-splash/released", O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
      if (rfd >= 0) close(rfd);
    }
    _exit(0);
  }
  cleanup();

  if (device_lost) return 2;
  if (init_failed) return 1;
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "--render-preview") == 0) {
    return run_preview(argc, argv);
  }

  signal(SIGPIPE, SIG_IGN);

  App app;
  return app.run();
}
