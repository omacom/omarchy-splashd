#pragma once

#include "splash.h"

#include <aquamarine/backend/Backend.hpp>
#include <aquamarine/output/Output.hpp>
#include <hyprutils/math/Region.hpp>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct Output {
  Hyprutils::Memory::CSharedPointer<Aquamarine::IOutput> aq;
  int scale = 1;
  bool internal = false;
  int pixel_w = 0, pixel_h = 0;
  double logical_w = 0, logical_h = 0;
  Rect eye_rect = {}, layout_rect = {};

  /* The modes to try as Hyprland's "preferred" does: the preferred one, then the others as listed */
  std::vector<Hyprutils::Memory::CSharedPointer<Aquamarine::SOutputMode>> modes;
  size_t mode = 0;

  bool tried = false;    /* got as far as it can with its first frame: lit, or out of modes or buffers */
  bool lit = false;      /* a commit succeeded */
  bool refused = false;  /* its modes were refused, and it waits for a hotplug or another display to go */
  bool commit_retried = false; /* queued one retry after a commit failure while lit */

  /* A flip accepted by KMS may not have replaced the displayed frame yet. */
  bool displayed_revealed = false;
  std::optional<bool> queued_revealed;

  void frame_committed(bool revealed, bool pending) {
    if (pending) {
      /* A flip invalidated without presentation may already be on screen. */
      displayed_revealed |= queued_revealed.value_or(false);
      queued_revealed = revealed;
    } else {
      displayed_revealed = revealed;
      queued_revealed.reset();
    }
  }

  void frame_presented() {
    if (!queued_revealed) return;
    displayed_revealed = *queued_revealed;
    queued_revealed.reset();
  }

  bool may_show_password() const { return displayed_revealed || queued_revealed.value_or(false); }

  /* Damage: what changed since its last frame, and what each of its last frames changed, newest last */
  Hyprutils::Math::CRegion pending;
  std::deque<Hyprutils::Math::CRegion> history;
  uint64_t frames = 0;
  /* The frame each of its buffers last showed: what a buffer lacks is what changed since */
  struct Shown {
    Hyprutils::Memory::CWeakPointer<Aquamarine::IBuffer> buffer;
    uint64_t frame;
  };
  std::vector<Shown> shown;

  std::vector<Hyprutils::Signal::CHyprSignalListener> listeners;
};

/* The displays, through aquamarine in dumb buffer mode, and the console's VT. */
class Display {
 public:
  /* Updates pending damage to match the UI state the frame will draw */
  using PrepareFn = std::function<void(Output &out)>;
  /* Draws what lies in clip into pixels, and says whether the frame shows the password */
  using DrawFn = std::function<bool(Output &out, uint32_t *pixels, int width, int height, int stride_px, const Box &clip)>;

  /* Creates the backend, with input held back until CBackend::startInput() */
  static std::unique_ptr<Display> create(int forced_scale, PrepareFn prepare, DrawFn draw);
  ~Display();

  /* Takes the VT and starts the backend: false when no display can be driven. Every display gets a whole frame. */
  bool start();

  /* The display draws boxes at its next vblank (skip scheduling when already drawing out) */
  void damage(Output &out, const Box *boxes, int count, bool schedule = true);
  /* Every display draws a whole frame at its next vblank */
  void damage_all();

  /* The fds to poll, refreshed when the backend's change */
  const std::vector<Hyprutils::Memory::CSharedPointer<Aquamarine::SPollFD>> &poll_fds();
  bool poll_fds_stale() const { return fds_stale; }

  bool ready() const;         /* some display shows a frame */
  bool first_frames() const;  /* every display got as far as it can with its first frame */
  bool idle() const;          /* every lit display shows what it was last damaged to */
  bool init_failed() const;   /* no displays left, or none lit after all they could try */
  bool any_revealed() const;  /* a displayed or queued frame may reveal the password */
  const Output *pointer_output() const { return pointer_target; }

  /* Whether a GPU went away since the last call and took the last display with it */
  bool lost_last_display();

  /* Leaves the last frames on screen for the next DRM master, see CBackend::handoff */
  void handoff();

  Hyprutils::Memory::CSharedPointer<Aquamarine::CBackend> backend;
  std::vector<std::unique_ptr<Output>> outputs;

 private:
  Display(int forced_scale, PrepareFn prepare, DrawFn draw)
    : forced_scale(forced_scale), prepare(std::move(prepare)), draw(std::move(draw)) {}

  void add_output(Hyprutils::Memory::CSharedPointer<Aquamarine::IOutput> aq);
  void draw_output(Output &out);
  bool use_mode(Output &out, size_t from);
  void damage_whole(Output &out);
  void retry_refused();

  int forced_scale;
  PrepareFn prepare;
  DrawFn draw;
  std::vector<Hyprutils::Memory::CSharedPointer<Aquamarine::SPollFD>> fds;
  bool fds_stale = true;
  size_t gpus = 0;
  bool gpu_removed = false;
  bool removed_revealed = false;
  const Output *pointer_target = nullptr; /* keep it until that output goes away */
  std::vector<Hyprutils::Signal::CHyprSignalListener> listeners;

  int tty_fd = -1;
  int saved_kd_mode = 0;
  long saved_kb_mode = 0;
  bool vt_taken = false;
  void vt_take();
  void vt_restore();
};
