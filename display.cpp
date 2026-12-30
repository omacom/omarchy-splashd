#include "display.hpp"

#include <aquamarine/backend/Session.hpp>

#include <fcntl.h>
#include <linux/kd.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <drm_fourcc.h>
#include <xf86drm.h>

using Hyprutils::Math::CRegion;
using Hyprutils::Math::Vector2D;
using Hyprutils::Memory::CSharedPointer;
using namespace Aquamarine;

void Display::vt_take() {
  tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (tty_fd < 0) tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (tty_fd < 0) return;

  saved_kd_mode = KD_TEXT;
  saved_kb_mode = K_UNICODE;
  ioctl(tty_fd, KDGETMODE, &saved_kd_mode);
  ioctl(tty_fd, KDGKBMODE, &saved_kb_mode);

  if (ioctl(tty_fd, KDSETMODE, KD_GRAPHICS) == 0) vt_taken = true;
  ioctl(tty_fd, KDSKBMODE, K_OFF);
}

void Display::vt_restore() {
  if (tty_fd < 0) return;
  if (vt_taken) {
    long kb = saved_kb_mode;
    if (kb == K_OFF) {
      kb = (access("/keymap.bin", F_OK) == 0 && access("/keymap.utf8", F_OK) != 0) ? K_XLATE : K_UNICODE;
    }
    ioctl(tty_fd, KDSKBMODE, kb);
    ioctl(tty_fd, KDSETMODE, KD_TEXT);
    vt_taken = false;
  }
  close(tty_fd);
  tty_fd = -1;
}

static bool is_aspect_ratio_placeholder(double mm_w, double mm_h) {
  static const double ratios[][2] = {
    { 1600, 900 }, { 1600, 1000 },
    { 160, 90 },   { 160, 100 },
    { 16, 9 },     { 16, 10 },
  };
  for (const auto &r : ratios) {
    if (mm_w == r[0] && mm_h == r[1]) return true;
  }
  return false;
}

static int pick_scale(const Vector2D &mm, const Vector2D &px, int forced_scale) {
  if (forced_scale >= 1 && forced_scale <= 4) return forced_scale;
  /* Mirror shell/startup-cover.qml splashScale() (and sway compute_default_scale):
   * 2 for a mode at least 1200 px tall at >192 DPI on both axes, else 1. */
  if (px.y < 1200 || mm.x <= 0 || mm.y <= 0 || is_aspect_ratio_placeholder(mm.x, mm.y)) return 1;
  double dpi_x = px.x / (mm.x / 25.4);
  double dpi_y = px.y / (mm.y / 25.4);
  return (dpi_x > 192.0 && dpi_y > 192.0) ? 2 : 1;
}

static size_t count_gpus(CBackend &backend) {
  return std::ranges::count_if(backend.getImplementations(), [](const auto &i) { return i->type() == AQ_BACKEND_DRM; });
}

static void log_aquamarine(eBackendLogLevel level, std::string msg) {
  static const bool trace = [] {
    const char *env = getenv("AQ_TRACE");
    return env && strcmp(env, "1") == 0;
  }();
  if (level < AQ_LOG_WARNING && !trace) return;
  fprintf(stderr, "omarchy-splashd: aquamarine: %s\n", msg.c_str());
}

std::unique_ptr<Display> Display::create(int forced_scale, PrepareFn prepare, DrawFn draw) {
  /* splashd runs as root before any seat manager, and hands the displays off itself */
  setenv("LIBSEAT_BACKEND", "noop", 1);
  /* the initramfs has no libinput plugins to look for */
  setenv("AQ_LIBINPUT_NO_PLUGINS", "1", 1);

  const char *devices = getenv("OMARCHY_SPLASH_DRM_DEVICES");
  if (!devices || !*devices) devices = getenv("WLR_DRM_DEVICES");
  if (devices && *devices) setenv("AQ_DRM_DEVICES", devices, 1);
  /* The session, not hot-add, decides when to leave firmware KMS for native. */
  setenv("AQ_DRM_DEVICES_STRICT", "1", 1);

  std::unique_ptr<Display> d(new Display(forced_scale, std::move(prepare), std::move(draw)));
  d->vt_take();

  SBackendOptionsV2 options;
  options.logFunction = log_aquamarine;
  options.dumbBuffers = true;
  options.deferInput = true;

  SBackendImplementationOptions drm;
  drm.backendType = AQ_BACKEND_DRM;
  drm.backendRequestMode = AQ_BACKEND_REQUEST_MANDATORY;

  d->backend = CBackend::create({ drm }, options);
  if (!d->backend) return nullptr;
  return d;
}

Display::~Display() {
  fds.clear();
  listeners.clear();
  outputs.clear();
  /* Turns the displays off and closes them, for the console to take back */
  backend.reset();
  vt_restore();
}

bool Display::start() {
  listeners.push_back(backend->events.newOutput.listen([this](const auto &aq) { add_output(aq); }));
  listeners.push_back(backend->events.pollFDsChanged.listen([this] {
    fds_stale = true;
    size_t now = count_gpus(*backend);
    gpu_removed |= now < gpus;
    gpus = now;
  }));
  if (!backend->start()) return false;
  gpus = count_gpus(*backend);

  /* Register after aquamarine's own listeners, which handle the hotplug first. */
  for (const auto &dev : backend->session->sessionDevices) {
    listeners.push_back(dev->events.change.listen([this](const CSessionDevice::SChangeEvent &e) {
      if (e.type == CSessionDevice::AQ_SESSION_EVENT_CHANGE_HOTPLUG) retry_refused();
    }));
  }

  return !outputs.empty();
}

void Display::add_output(CSharedPointer<IOutput> aq) {
  /* As Hyprland, leave VR headsets alone */
  if (aq->nonDesktop) return;

  auto out = std::make_unique<Output>();
  Output *o = out.get();
  out->aq = aq;
  if (auto preferred = aq->preferredMode()) out->modes.push_back(preferred);
  for (const auto &mode : aq->modes) {
    if (!std::ranges::contains(out->modes, mode)) out->modes.push_back(mode);
  }
  if (out->modes.empty()) {
    fprintf(stderr, "omarchy-splashd: %s has no modes\n", aq->name.c_str());
    return;
  }

  if (std::ranges::none_of(aq->getRenderFormats(), [](const auto &f) { return f.drmFormat == DRM_FORMAT_XRGB8888; })) {
    fprintf(stderr, "omarchy-splashd: %s can't show XRGB8888\n", aq->name.c_str());
    return;
  }

  if (!use_mode(*out, 0)) return;

  /* Hyprland's defaults, 8 bpc SDR without VRR, so that it takes the displays over without a modeset */
  aq->state->setEnabled(true);
  aq->state->setFormat(DRM_FORMAT_XRGB8888);
  aq->state->setMaxBpc(8);

  out->internal = aq->name.starts_with("eDP-") || aq->name.starts_with("DSI-") || aq->name.starts_with("LVDS-");
  out->listeners.push_back(aq->events.frame.listen([this, o] { draw_output(*o); }));
  out->listeners.push_back(aq->events.present.listen([o](const IOutput::SPresentEvent &e) {
    if (e.presented && (e.flags & IOutput::AQ_OUTPUT_PRESENT_HW_COMPLETION)) o->frame_presented();
  }));
  out->listeners.push_back(aq->events.destroy.listen([this, o] {
    /* Destroy does not certify that KMS stopped scanning out the old frame. */
    removed_revealed |= o->may_show_password();
    if (pointer_target == o) pointer_target = nullptr;
    std::erase_if(outputs, [o](const auto &other) { return other.get() == o; });

    if (!pointer_target) {
      auto lit = std::ranges::find_if(outputs, [](const auto &other) { return other->lit; });
      if (lit != outputs.end()) pointer_target = lit->get();
    }

    /* Another display may now draw the pointer or use resources this one held. */
    damage_all();
    retry_refused();
  }));
  outputs.push_back(std::move(out));

  damage_whole(*o);
}

/* What each display keeps of what its last frames changed: more than its swapchain's buffers */
static constexpr size_t DAMAGE_HISTORY = 4;

void Display::draw_output(Output &out) {
  if (out.refused) return;

  prepare(out);
  if (out.pending.empty()) return;

  auto &swapchain = out.aq->swapchain;
  auto buf = swapchain->next(nullptr);
  if (!buf) {
    out.tried = true;
    fprintf(stderr, "omarchy-splashd: no buffer to draw %s in\n", out.aq->name.c_str());
    return;
  }

  /* What the buffer lacks: what changed since the frame it last showed, or everything */
  CRegion repaint{ 0, 0, (double)out.pixel_w, (double)out.pixel_h };
  uint64_t oldest = out.frames - out.history.size();
  auto shown = std::ranges::find_if(out.shown, [&](const auto &s) { return s.buffer.lock() == buf; });
  if (shown != out.shown.end() && shown->frame + 1 >= oldest) {
    repaint = out.pending.copy();
    for (uint64_t f = shown->frame + 1; f < out.frames; f++) repaint.add(out.history[f - oldest]);
  }

  auto [data, format, size] = buf->beginDataPtr(0);
  int stride_px = (int)(buf->dmabuf().strides[0] / 4);
  bool revealed = false;
  repaint.forEachRect([&](const pixman_box32_t &r) {
    revealed = draw(out, (uint32_t *)data, (int)buf->size.x, (int)buf->size.y, stride_px, Box{ r.x1, r.y1, r.x2, r.y2 });
  });
  buf->endDataPtr();

  /* The kernel gets what changed since the frame on screen, which the other buffer shows */
  out.aq->state->setBuffer(buf);
  out.aq->state->addDamage(out.pending);
  bool ok = out.aq->commit();
  if (!ok) {
    /* A legacy modeset can change scanout before its page flip fails. */
    out.displayed_revealed |= revealed;
    swapchain->rollback();
    if (!out.lit && use_mode(out, out.mode + 1)) {
      /* e.g. a tiled display's whole mode with too few CRTCs free for its tiles */
      const auto &mode = out.modes[out.mode];
      fprintf(stderr, "omarchy-splashd: %s refused a mode; trying %.0fx%.0f@%.2fHz\n", out.aq->name.c_str(), mode->pixelSize.x, mode->pixelSize.y,
              mode->refreshRate / 1000.0);
      out.tried = false;
      damage_whole(out);
    } else if (!out.lit) {
      /* A display may be holding resources these modes need; don't retry on every redraw. */
      out.tried = true;
      out.refused = true;
      fprintf(stderr, "omarchy-splashd: %s refused its modes; trying again after a hotplug or once another display goes\n", out.aq->name.c_str());
    } else if (!out.commit_retried) {
      out.commit_retried = true;
      out.aq->scheduleFrame(IOutput::AQ_SCHEDULE_NEEDS_FRAME);
      fprintf(stderr, "omarchy-splashd: showing a frame on %s failed; retrying once\n", out.aq->name.c_str());
    } else {
      fprintf(stderr, "omarchy-splashd: showing a frame on %s failed\n", out.aq->name.c_str());
    }

    return;
  }

  std::erase_if(out.shown, [&](const auto &s) { return s.buffer.expired() || s.buffer.lock() == buf; });
  out.shown.push_back({ buf, out.frames });
  out.history.push_back(std::move(out.pending));
  if (out.history.size() > DAMAGE_HISTORY) out.history.pop_front();
  out.pending = CRegion{};
  out.frames++;
  out.tried = true;
  out.lit = true;
  if (!pointer_target) pointer_target = &out;

  out.frame_committed(revealed, out.aq->pendingPageFlip());
  out.commit_retried = false;
}

void Display::damage(Output &out, const Box *boxes, int count, bool schedule) {
  for (int i = 0; i < count; i++) {
    const Box &b = boxes[i];
    if (b.x1 > b.x0 && b.y1 > b.y0) out.pending.add(b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0);
  }

  if (schedule && !out.pending.empty() && !out.refused) out.aq->scheduleFrame(IOutput::AQ_SCHEDULE_NEEDS_FRAME);
}

/* From the preferred mode again, which what went may have freed resources for */
void Display::retry_refused() {
  for (const auto &out : outputs) {
    if (!out->refused || !use_mode(*out, 0)) continue;

    out->refused = false;
    out->tried = false;
    damage_whole(*out);
  }
}

/* Sets out up in the first of its modes from from on that it gets buffers for, before it shows a frame, so with no
 * damage history yet. What it drew fits no other size. */
bool Display::use_mode(Output &out, size_t from) {
  for (size_t i = from; i < out.modes.size(); i++) {
    const auto &mode = out.modes[i];
    auto opts = out.aq->swapchain->currentOptions();
    opts.length = 2;
    opts.size = mode->pixelSize;
    opts.format = DRM_FORMAT_XRGB8888;
    if (!out.aq->swapchain->reconfigure(opts)) {
      fprintf(stderr, "omarchy-splashd: no buffers for %s in %.0fx%.0f\n", out.aq->name.c_str(), mode->pixelSize.x, mode->pixelSize.y);
      continue;
    }

    out.aq->state->setMode(mode);
    out.aq->state->clearDamage();
    out.mode = i;
    out.scale = pick_scale(out.aq->physicalSize, mode->pixelSize, forced_scale);
    out.pixel_w = (int)mode->pixelSize.x;
    out.pixel_h = (int)mode->pixelSize.y;
    out.logical_w = mode->pixelSize.x / out.scale;
    out.logical_h = mode->pixelSize.y / out.scale;
    out.pending = CRegion{};
    return true;
  }

  return false;
}

void Display::damage_all() {
  for (const auto &out : outputs) damage_whole(*out);
}

void Display::damage_whole(Output &out) {
  Box all = { 0, 0, out.pixel_w, out.pixel_h };
  damage(out, &all, 1);
}

const std::vector<CSharedPointer<SPollFD>> &Display::poll_fds() {
  if (fds_stale) {
    fds = backend->getPollFDs();
    fds_stale = false;
  }
  return fds;
}

bool Display::ready() const {
  return std::ranges::any_of(outputs, [](const auto &o) { return o->lit; });
}

bool Display::first_frames() const {
  return std::ranges::all_of(outputs, [](const auto &o) { return o->tried; });
}

bool Display::idle() const {
  return std::ranges::all_of(outputs, [](const auto &o) {
    return !o->lit || o->refused || (o->pending.empty() && !o->aq->pendingPageFlip());
  });
}

bool Display::init_failed() const {
  return std::ranges::all_of(outputs, [](const auto &o) { return o->tried && !o->lit; });
}

bool Display::lost_last_display() {
  bool lost = gpu_removed && outputs.empty();
  gpu_removed = false;
  return lost;
}

bool Display::any_revealed() const {
  return removed_revealed || std::ranges::any_of(outputs, [](const auto &o) { return o->may_show_password(); });
}

static double ms_between(const timespec &a, const timespec &b) {
  return (double)(b.tv_sec - a.tv_sec) * 1000.0 + (double)(b.tv_nsec - a.tv_nsec) / 1e6;
}

void Display::handoff() {
  timespec ts0, ts1, ts2;
  clock_gettime(CLOCK_MONOTONIC, &ts0);
  backend->handoff();
  clock_gettime(CLOCK_MONOTONIC, &ts1);
  for (const auto &impl : backend->getImplementations()) {
    if (impl->type() == AQ_BACKEND_DRM) drmDropMaster(impl->drmFD());
  }
  clock_gettime(CLOCK_MONOTONIC, &ts2);
  fprintf(stderr, "omarchy-splashd: fast handoff closefb=%.2fms dropmaster=%.2fms\n", ms_between(ts0, ts1), ms_between(ts1, ts2));
  fflush(stderr);
}
