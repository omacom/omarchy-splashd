#pragma once

#include "splash.h"

#include <aquamarine/backend/Backend.hpp>
#include <aquamarine/input/Input.hpp>

#include <memory>
#include <vector>

#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

class InputHandler {
 public:
  virtual ~InputHandler() = default;
  virtual void on_append(const char *utf8) = 0;
  virtual void on_remove_last() = 0;
  virtual void on_clear() = 0;
  virtual void on_submit() = 0;
  virtual void on_dismiss() = 0;
  virtual void on_toggle_reveal() = 0;
  virtual void on_hold_reveal(bool down) = 0;
  virtual void on_next_layout() = 0;
  virtual void on_pointer_move(double dx, double dy) = 0;
  virtual void on_pointer_move_abs(double nx, double ny) = 0;
  virtual void on_pointer_click() = 0;
  virtual void on_touch_tap(double nx, double ny) = 0;
  virtual void on_power_button() = 0;
};

/* Keys through xkbcommon (keymap, compose, repeat, LEDs), pointer and touch,
 * from the input devices aquamarine's session finds. */
class Input {
 public:
  /* nullptr when no keymap compiles, not even libxkbcommon's default */
  static std::unique_ptr<Input> create(const char *model, const char *layout,
                                       const char *variant, const char *options,
                                       InputHandler &handler, const SplashState &ui);
  ~Input();

  /* Takes every device the backend announces from now on */
  void watch(Aquamarine::CBackend &backend);

  void set_layout_index(int index);
  void reset_compose();
  uint64_t next_repeat_ms() const;
  void handle_repeat(uint64_t now);

 private:
  Input(InputHandler &handler, const SplashState &ui) : handler(handler), ui(ui) {}

  struct Device {
    Hyprutils::Memory::CWeakPointer<Aquamarine::IKeyboard> keyboard; /* for LEDs */
    std::vector<uint32_t> pressed_keys; /* evdev codes held on this keyboard */
    std::vector<Hyprutils::Signal::CHyprSignalListener> listeners;
  };

  void add_keyboard(Hyprutils::Memory::CSharedPointer<Aquamarine::IKeyboard> keyboard);
  void add_pointer(Hyprutils::Memory::CSharedPointer<Aquamarine::IPointer> pointer);
  void add_touch(Hyprutils::Memory::CSharedPointer<Aquamarine::ITouch> touch);
  void remove_device(const Device *device);
  void remove_keyboard(const Device *device);
  bool key_held(uint32_t evdev_code) const;
  void on_key(Device *device, uint32_t evdev_code, bool pressed);
  void handle_key_action(const Device *device, uint32_t xkb_kc, bool is_repeat);
  void sync_keyboard_leds();
  bool field_visible() const { return ui.phase == PHASE_PASSWORD; }

  InputHandler &handler;
  const SplashState &ui;

  xkb_context *xkb_ctx = nullptr;
  xkb_keymap *keymap = nullptr;
  xkb_state *state = nullptr;
  xkb_compose_table *compose_table = nullptr;
  xkb_compose_state *compose_state = nullptr;

  std::vector<std::unique_ptr<Device>> devices;
  std::vector<Hyprutils::Signal::CHyprSignalListener> backend_listeners;

  bool repeat_active = false;
  const Device *repeat_device = nullptr;
  uint32_t repeat_keycode = 0;
  uint64_t repeat_next_ms = 0;
  bool alt_f8_held = false;
  const Device *alt_f8_device = nullptr;
  uint32_t alt_f8_keycode = 0;
};
