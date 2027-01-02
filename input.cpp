#include "input.hpp"

#include <dirent.h>
#include <linux/input-event-codes.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <libinput.h>

using Hyprutils::Memory::CSharedPointer;

#define REPEAT_DELAY_MS 250
#define REPEAT_INTERVAL_MS 33

static libinput_led compute_leds(xkb_state *state) {
  int leds = 0;
  if (xkb_state_led_name_is_active(state, XKB_LED_NAME_CAPS) > 0) leds |= LIBINPUT_LED_CAPS_LOCK;
  if (xkb_state_led_name_is_active(state, XKB_LED_NAME_NUM) > 0) leds |= LIBINPUT_LED_NUM_LOCK;
  if (xkb_state_led_name_is_active(state, XKB_LED_NAME_SCROLL) > 0) leds |= LIBINPUT_LED_SCROLL_LOCK;
  return (libinput_led)leds;
}

static bool sys_led_lit(const char *suffix) {
  DIR *d = opendir("/sys/class/leds");
  if (!d) return false;
  size_t slen = strlen(suffix);
  struct dirent *de;
  bool lit = false;
  while ((de = readdir(d)) != NULL) {
    if (strncmp(de->d_name, "input", 5) != 0) continue;
    size_t nlen = strlen(de->d_name);
    if (nlen < slen + 2) continue;
    if (strcmp(de->d_name + nlen - slen, suffix) != 0) continue;
    if (de->d_name[nlen - slen - 1] != ':' || de->d_name[nlen - slen - 2] != ':') continue;
    char path[320];
    snprintf(path, sizeof(path), "/sys/class/leds/%s/brightness", de->d_name);
    FILE *f = fopen(path, "r");
    if (f) {
      int v = 0;
      if (fscanf(f, "%d", &v) == 1 && v != 0) lit = true;
      fclose(f);
    }
    if (lit) break;
  }
  closedir(d);
  return lit;
}

std::unique_ptr<Input> Input::create(const char *model, const char *layout,
                                     const char *variant, const char *options,
                                     InputHandler &handler, const SplashState &ui) {
  std::unique_ptr<Input> in(new Input(handler, ui));

  in->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  if (!in->xkb_ctx) return nullptr;

  xkb_rule_names names = {
    .rules = NULL,
    .model = (model && *model) ? model : NULL,
    .layout = (layout && *layout) ? layout : NULL,
    .variant = (variant && *variant) ? variant : NULL,
    .options = (options && *options) ? options : NULL,
  };
  in->keymap = xkb_keymap_new_from_names(in->xkb_ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (!in->keymap) {
    xkb_rule_names def = {};
    in->keymap = xkb_keymap_new_from_names(in->xkb_ctx, &def, XKB_KEYMAP_COMPILE_NO_FLAGS);
  }
  if (!in->keymap) return nullptr;

  in->state = xkb_state_new(in->keymap);
  if (!in->state) return nullptr;

  /* Mirror console CapsLock / NumLock LED state as Plymouth and session did */
  xkb_mod_mask_t locked = 0;
  xkb_mod_index_t caps = xkb_keymap_mod_get_index(in->keymap, XKB_MOD_NAME_CAPS);
  xkb_mod_index_t num = xkb_keymap_mod_get_index(in->keymap, XKB_MOD_NAME_NUM);
  if (caps != XKB_MOD_INVALID && sys_led_lit("capslock")) locked |= (1u << caps);
  if (num != XKB_MOD_INVALID && sys_led_lit("numlock")) locked |= (1u << num);
  if (locked) xkb_state_update_mask(in->state, 0, 0, locked, 0, 0, 0);

  in->compose_table = xkb_compose_table_new_from_locale(in->xkb_ctx, "C", XKB_COMPOSE_COMPILE_NO_FLAGS);
  if (in->compose_table) {
    in->compose_state = xkb_compose_state_new(in->compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
  }

  return in;
}

Input::~Input() {
  devices.clear();
  backend_listeners.clear();
  if (compose_state) xkb_compose_state_unref(compose_state);
  if (compose_table) xkb_compose_table_unref(compose_table);
  if (state) xkb_state_unref(state);
  if (keymap) xkb_keymap_unref(keymap);
  if (xkb_ctx) xkb_context_unref(xkb_ctx);
}

void Input::watch(Aquamarine::CBackend &backend) {
  backend_listeners.push_back(backend.events.newKeyboard.listen([this](const auto &k) { add_keyboard(k); }));
  backend_listeners.push_back(backend.events.newPointer.listen([this](const auto &p) { add_pointer(p); }));
  backend_listeners.push_back(backend.events.newTouch.listen([this](const auto &t) { add_touch(t); }));
}

void Input::remove_device(const Device *device) {
  std::erase_if(devices, [device](const auto &d) { return d.get() == device; });
}

bool Input::key_held(uint32_t evdev_code) const {
  return std::ranges::any_of(devices, [evdev_code](const auto &d) {
    return std::ranges::contains(d->pressed_keys, evdev_code);
  });
}

/* Remove the keyboard first so LED sync never touches the dying device, then
 * release keys no surviving keyboard still holds. */
void Input::remove_keyboard(const Device *device) {
  std::vector<uint32_t> held;
  auto it = std::ranges::find_if(devices, [device](const auto &d) { return d.get() == device; });
  if (it != devices.end()) {
    held = std::move((*it)->pressed_keys);
    devices.erase(it);
  }

  bool leds_changed = false;
  for (uint32_t evdev_code : held) {
    if (!key_held(evdev_code)) {
      if (xkb_state_update_key(state, evdev_code + 8, XKB_KEY_UP) & XKB_STATE_LEDS) {
        leds_changed = true;
      }
    }
  }

  if (repeat_active && repeat_device == device) {
    repeat_active = false;
    repeat_device = nullptr;
  }

  bool drop_reveal = alt_f8_held && alt_f8_device == device;
  if (drop_reveal) {
    alt_f8_held = false;
    alt_f8_device = nullptr;
    alt_f8_keycode = 0;
  }

  if (leds_changed) sync_keyboard_leds();
  if (drop_reveal) handler.on_hold_reveal(false);
}

void Input::add_keyboard(CSharedPointer<Aquamarine::IKeyboard> keyboard) {
  auto dev = std::make_unique<Device>();
  Device *d = dev.get();
  d->keyboard = keyboard;
  d->listeners.push_back(keyboard->events.key.listen([this, d](const Aquamarine::IKeyboard::SKeyEvent &e) {
    on_key(d, e.key, e.pressed);
  }));
  d->listeners.push_back(keyboard->events.destroy.listen([this, d] {
    remove_keyboard(d);
  }));
  keyboard->updateLEDs(compute_leds(state));
  devices.push_back(std::move(dev));
}

void Input::add_pointer(CSharedPointer<Aquamarine::IPointer> pointer) {
  if (auto *li = pointer->getLibinputHandle(); li && libinput_device_config_tap_get_finger_count(li) > 0) {
    libinput_device_config_tap_set_enabled(li, LIBINPUT_CONFIG_TAP_ENABLED);
  }

  auto dev = std::make_unique<Device>();
  Device *d = dev.get();
  d->listeners.push_back(pointer->events.move.listen([this](const Aquamarine::IPointer::SMoveEvent &e) {
    if (e.delta.x != 0.0 || e.delta.y != 0.0) handler.on_pointer_move(e.delta.x, e.delta.y);
  }));
  d->listeners.push_back(pointer->events.warp.listen([this](const Aquamarine::IPointer::SWarpEvent &e) {
    handler.on_pointer_move_abs(e.absolute.x, e.absolute.y);
  }));
  d->listeners.push_back(pointer->events.button.listen([this](const Aquamarine::IPointer::SButtonEvent &e) {
    if (e.button == BTN_LEFT && e.pressed) handler.on_pointer_click();
  }));
  d->listeners.push_back(pointer->events.destroy.listen([this, d] { remove_device(d); }));
  devices.push_back(std::move(dev));
}

void Input::add_touch(CSharedPointer<Aquamarine::ITouch> touch) {
  auto dev = std::make_unique<Device>();
  Device *d = dev.get();
  d->listeners.push_back(touch->events.down.listen([this](const Aquamarine::ITouch::SDownEvent &e) {
    handler.on_touch_tap(e.pos.x, e.pos.y);
  }));
  d->listeners.push_back(touch->events.destroy.listen([this, d] { remove_device(d); }));
  devices.push_back(std::move(dev));
}

void Input::sync_keyboard_leds() {
  libinput_led leds = compute_leds(state);
  for (const auto &d : devices) {
    if (auto k = d->keyboard.lock()) k->updateLEDs(leds);
  }
}

void Input::set_layout_index(int index) {
  xkb_layout_index_t num = xkb_keymap_num_layouts(keymap);
  if (num == 0) return;
  xkb_layout_index_t idx = (xkb_layout_index_t)(index % (int)num);
  xkb_mod_mask_t depressed = xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED);
  xkb_mod_mask_t latched = xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED);
  xkb_mod_mask_t locked = xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED);
  xkb_state_update_mask(state, depressed, latched, locked, 0, 0, idx);
}

void Input::reset_compose() {
  if (compose_state) xkb_compose_state_reset(compose_state);
}

static bool has_printable_text(const char *s) {
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    if (*p >= 0x20 && *p != 0x7f) return true;
  }
  return false;
}

void Input::handle_key_action(const Device *device, uint32_t xkb_kc, bool is_repeat) {
  xkb_keysym_t sym = xkb_state_key_get_one_sym(state, xkb_kc);
  bool ctrl = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
  bool alt = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;
  bool meta = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0;
  bool shift = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
  bool extra_mod = ctrl || alt || meta;
  bool field = field_visible();

  /* Backtab / Shift+Tab -> cycle layout */
  if ((sym == XKB_KEY_ISO_Left_Tab || (sym == XKB_KEY_Tab && shift)) && !extra_mod) {
    if (!is_repeat && field && ui.layout_count > 1) handler.on_next_layout();
    return;
  }

  /* Tab -> toggle reveal */
  if (sym == XKB_KEY_Tab && !extra_mod) {
    if (!is_repeat && field) handler.on_toggle_reveal();
    return;
  }

  /* Alt+F8 -> hold reveal */
  if (sym == XKB_KEY_F8 && alt) {
    if (!is_repeat && field) {
      alt_f8_held = true;
      alt_f8_device = device;
      alt_f8_keycode = xkb_kc;
      handler.on_hold_reveal(true);
    }
    return;
  }

  unsigned char ctrl_byte = 0;
  if (ctrl) {
    char cbuf[8] = { 0 };
    if (xkb_state_key_get_utf8(state, xkb_kc, cbuf, sizeof(cbuf)) == 1) {
      ctrl_byte = (unsigned char)cbuf[0];
    }
  }

  /* Escape or Ctrl+[ -> dismiss to console (including on non-Latin layouts) */
  if (sym == XKB_KEY_Escape || (ctrl && (sym == XKB_KEY_bracketleft || ctrl_byte == 0x1b))) {
    if (!is_repeat) handler.on_dismiss();
    return;
  }

  /* Enter -> submit */
  if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
    if (!is_repeat && field) {
      reset_compose();
      handler.on_submit();
    }
    return;
  }

  /* Backspace / Delete -> remove last codepoint */
  if (sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete || sym == XKB_KEY_KP_Delete) {
    if (field) {
      reset_compose();
      handler.on_remove_last();
    }
    return;
  }

  /* Ctrl+U / Ctrl+W / Ctrl+C / Ctrl+D -> clear (including on non-Latin layouts) */
  if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U ||
               sym == XKB_KEY_w || sym == XKB_KEY_W ||
               sym == XKB_KEY_c || sym == XKB_KEY_C ||
               sym == XKB_KEY_d || sym == XKB_KEY_D ||
               ctrl_byte == 0x15 || ctrl_byte == 0x17 ||
               ctrl_byte == 0x03 || ctrl_byte == 0x04)) {
    if (field) {
      reset_compose();
      handler.on_clear();
    }
    return;
  }

  if (!field || ctrl || alt || meta) return;

  /* Compose dead keys + UTF-8 translation */
  char buf[64] = { 0 };
  if (compose_state && xkb_compose_state_feed(compose_state, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
    switch (xkb_compose_state_get_status(compose_state)) {
      case XKB_COMPOSE_COMPOSING:
        return;
      case XKB_COMPOSE_COMPOSED:
        xkb_compose_state_get_utf8(compose_state, buf, sizeof(buf));
        xkb_compose_state_reset(compose_state);
        break;
      case XKB_COMPOSE_CANCELLED:
        xkb_compose_state_reset(compose_state);
        return;
      case XKB_COMPOSE_NOTHING:
        xkb_state_key_get_utf8(state, xkb_kc, buf, sizeof(buf));
        break;
    }
  } else {
    xkb_state_key_get_utf8(state, xkb_kc, buf, sizeof(buf));
  }

  if (has_printable_text(buf)) handler.on_append(buf);
}

void Input::on_key(Device *device, uint32_t evdev_code, bool pressed) {
  uint32_t xkb_kc = evdev_code + 8;

  if (evdev_code == KEY_POWER) {
    if (pressed) handler.on_power_button();
    return;
  }

  if (pressed) {
    if (std::ranges::contains(device->pressed_keys, evdev_code)) return;
    bool already_held = key_held(evdev_code);
    device->pressed_keys.push_back(evdev_code);
    if (!already_held) {
      xkb_state_component changed = xkb_state_update_key(state, xkb_kc, XKB_KEY_DOWN);
      if (changed & XKB_STATE_LEDS) sync_keyboard_leds();
    }
    handle_key_action(device, xkb_kc, false);
    if (xkb_keymap_key_repeats(keymap, xkb_kc)) {
      repeat_active = true;
      repeat_device = device;
      repeat_keycode = xkb_kc;
      repeat_next_ms = now_ms() + REPEAT_DELAY_MS;
    }
    return;
  }

  if (std::erase(device->pressed_keys, evdev_code) == 0) return;
  if (!key_held(evdev_code)) {
    xkb_state_component changed = xkb_state_update_key(state, xkb_kc, XKB_KEY_UP);
    if (changed & XKB_STATE_LEDS) sync_keyboard_leds();
  }
  if (repeat_active && repeat_device == device && repeat_keycode == xkb_kc) {
    repeat_active = false;
    repeat_device = nullptr;
  }
  if (alt_f8_held && alt_f8_device == device && xkb_kc == alt_f8_keycode) {
    alt_f8_held = false;
    alt_f8_device = nullptr;
    alt_f8_keycode = 0;
    handler.on_hold_reveal(false);
  }
}

uint64_t Input::next_repeat_ms() const {
  return repeat_active ? repeat_next_ms : 0;
}

void Input::handle_repeat(uint64_t now) {
  if (!repeat_active || now < repeat_next_ms) return;
  repeat_next_ms = now + REPEAT_INTERVAL_MS;
  handle_key_action(repeat_device, repeat_keycode, true);
}
