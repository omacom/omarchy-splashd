#include "splash.h"

#include <math.h>
#include <string.h>

static inline double clampd(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static bool point_in_rect(double x, double y, Rect r) {
  return r.w > 0.0 && r.h > 0.0 &&
         x >= r.x && x <= r.x + r.w &&
         y >= r.y && y <= r.y + r.h;
}

typedef struct {
  TouchKeyKind kind;
  const char *label;
  const char *text;
  double weight;
  bool accent;
} KeySpec;

static void add_key(TouchKeyboardLayout *out, const KeySpec *spec,
                    double x, double y, double w, double h, bool active) {
  if (out->key_count >= TOUCH_KBD_MAX_KEYS) return;
  TouchKey *k = &out->keys[out->key_count++];
  k->kind = spec->kind;
  k->label = spec->label;
  k->text = spec->text;
  k->rect = (Rect){ x, y, w, h };
  k->active = active;
  k->accent = spec->accent;
}

static void layout_weighted_row(TouchKeyboardLayout *out,
                                const KeySpec *specs, int count,
                                double x0, double y, double row_w, double key_h,
                                double gap, bool shift_active) {
  double total_weight = 0.0;
  for (int i = 0; i < count; i++) {
    total_weight += specs[i].weight;
  }
  double usable_w = row_w - (double)(count - 1) * gap;
  if (usable_w < 1.0 || total_weight <= 0.0) return;

  double x = x0;
  for (int i = 0; i < count; i++) {
    double kw = usable_w * (specs[i].weight / total_weight);
    bool active = (specs[i].kind == KBD_KEY_SHIFT && shift_active);
    add_key(out, &specs[i], x, y, kw, key_h, active);
    x += kw + gap;
  }
}

static void layout_centered_row(TouchKeyboardLayout *out,
                                const KeySpec *specs, int count,
                                double x0, double y, double inner_w,
                                double key_w, double key_h, double gap) {
  double row_w = (double)count * key_w + (double)(count - 1) * gap;
  double x = x0 + (inner_w - row_w) * 0.5;
  for (int i = 0; i < count; i++) {
    add_key(out, &specs[i], x, y, key_w, key_h, false);
    x += key_w + gap;
  }
}

void touch_kbd_layout(TouchKeyboardLayout *out, double lw, double lh,
                      bool shifted, bool symbols) {
  memset(out, 0, sizeof(*out));
  if (lw <= 0.0 || lh <= 0.0) return;

  double min_dim = fmin(lw, lh);
  double outer_x = clampd(lw * 0.02, 4.0, 24.0);
  double outer_bottom = clampd(lh * 0.02, 6.0, 28.0);
  double pad = clampd(min_dim * 0.015, 5.0, 12.0);
  double gap = clampd(min_dim * 0.010, 3.0, 8.0);

  double kbd_w = fmin(lw - 2.0 * outer_x, 1000.0);
  if (kbd_w < 240.0) kbd_w = fmax(lw - 8.0, 100.0);

  double inner_w = kbd_w - 2.0 * pad;
  double unit_w = (inner_w - 9.0 * gap) / 10.0;

  double key_h = clampd(lh * 0.082, 32.0, 64.0);
  double max_portrait_key_h = fmax(44.0, unit_w * 1.45);
  if (lh > lw && key_h > max_portrait_key_h) {
    key_h = max_portrait_key_h;
  }

  double kbd_h = 5.0 * key_h + 4.0 * gap + 2.0 * pad;
  double max_kbd_h = lh * 0.58;
  if (kbd_h > max_kbd_h && max_kbd_h > 2.0 * pad + 4.0 * gap + 50.0) {
    kbd_h = max_kbd_h;
    key_h = (kbd_h - 2.0 * pad - 4.0 * gap) / 5.0;
  }

  out->panel = (Rect){
    .x = (lw - kbd_w) * 0.5,
    .y = lh - outer_bottom - kbd_h,
    .w = kbd_w,
    .h = kbd_h,
  };
  out->key_height = key_h;
  out->key_radius = clampd(key_h * 0.12, 2.0, 6.0);

  double x0 = out->panel.x + pad;
  double y0 = out->panel.y + pad;

  /* Bottom row shared by alpha and symbol pages */
  KeySpec row4[4] = {
    { KBD_KEY_SYMBOLS, symbols ? "ABC" : "Sym", NULL, 1.6, false },
    { KBD_KEY_HIDE,    "Hide",                  NULL, 1.6, false },
    { KBD_KEY_SPACE,   "Space",                 " ",  4.6, false },
    { KBD_KEY_ENTER,   "Enter",                 NULL, 2.2, true  },
  };

  if (!symbols) {
    static const KeySpec row0_lo[10] = {
      { KBD_KEY_CHAR, "1", "1", 1.0, false }, { KBD_KEY_CHAR, "2", "2", 1.0, false },
      { KBD_KEY_CHAR, "3", "3", 1.0, false }, { KBD_KEY_CHAR, "4", "4", 1.0, false },
      { KBD_KEY_CHAR, "5", "5", 1.0, false }, { KBD_KEY_CHAR, "6", "6", 1.0, false },
      { KBD_KEY_CHAR, "7", "7", 1.0, false }, { KBD_KEY_CHAR, "8", "8", 1.0, false },
      { KBD_KEY_CHAR, "9", "9", 1.0, false }, { KBD_KEY_CHAR, "0", "0", 1.0, false },
    };
    static const KeySpec row0_hi[10] = {
      { KBD_KEY_CHAR, "!", "!", 1.0, false }, { KBD_KEY_CHAR, "@", "@", 1.0, false },
      { KBD_KEY_CHAR, "#", "#", 1.0, false }, { KBD_KEY_CHAR, "$", "$", 1.0, false },
      { KBD_KEY_CHAR, "%", "%", 1.0, false }, { KBD_KEY_CHAR, "^", "^", 1.0, false },
      { KBD_KEY_CHAR, "&", "&", 1.0, false }, { KBD_KEY_CHAR, "*", "*", 1.0, false },
      { KBD_KEY_CHAR, "(", "(", 1.0, false }, { KBD_KEY_CHAR, ")", ")", 1.0, false },
    };
    static const KeySpec row1_lo[10] = {
      { KBD_KEY_CHAR, "q", "q", 1.0, false }, { KBD_KEY_CHAR, "w", "w", 1.0, false },
      { KBD_KEY_CHAR, "e", "e", 1.0, false }, { KBD_KEY_CHAR, "r", "r", 1.0, false },
      { KBD_KEY_CHAR, "t", "t", 1.0, false }, { KBD_KEY_CHAR, "y", "y", 1.0, false },
      { KBD_KEY_CHAR, "u", "u", 1.0, false }, { KBD_KEY_CHAR, "i", "i", 1.0, false },
      { KBD_KEY_CHAR, "o", "o", 1.0, false }, { KBD_KEY_CHAR, "p", "p", 1.0, false },
    };
    static const KeySpec row1_hi[10] = {
      { KBD_KEY_CHAR, "Q", "Q", 1.0, false }, { KBD_KEY_CHAR, "W", "W", 1.0, false },
      { KBD_KEY_CHAR, "E", "E", 1.0, false }, { KBD_KEY_CHAR, "R", "R", 1.0, false },
      { KBD_KEY_CHAR, "T", "T", 1.0, false }, { KBD_KEY_CHAR, "Y", "Y", 1.0, false },
      { KBD_KEY_CHAR, "U", "U", 1.0, false }, { KBD_KEY_CHAR, "I", "I", 1.0, false },
      { KBD_KEY_CHAR, "O", "O", 1.0, false }, { KBD_KEY_CHAR, "P", "P", 1.0, false },
    };
    static const KeySpec row2_lo[9] = {
      { KBD_KEY_CHAR, "a", "a", 1.0, false }, { KBD_KEY_CHAR, "s", "s", 1.0, false },
      { KBD_KEY_CHAR, "d", "d", 1.0, false }, { KBD_KEY_CHAR, "f", "f", 1.0, false },
      { KBD_KEY_CHAR, "g", "g", 1.0, false }, { KBD_KEY_CHAR, "h", "h", 1.0, false },
      { KBD_KEY_CHAR, "j", "j", 1.0, false }, { KBD_KEY_CHAR, "k", "k", 1.0, false },
      { KBD_KEY_CHAR, "l", "l", 1.0, false },
    };
    static const KeySpec row2_hi[9] = {
      { KBD_KEY_CHAR, "A", "A", 1.0, false }, { KBD_KEY_CHAR, "S", "S", 1.0, false },
      { KBD_KEY_CHAR, "D", "D", 1.0, false }, { KBD_KEY_CHAR, "F", "F", 1.0, false },
      { KBD_KEY_CHAR, "G", "G", 1.0, false }, { KBD_KEY_CHAR, "H", "H", 1.0, false },
      { KBD_KEY_CHAR, "J", "J", 1.0, false }, { KBD_KEY_CHAR, "K", "K", 1.0, false },
      { KBD_KEY_CHAR, "L", "L", 1.0, false },
    };
    static const KeySpec row3_lo[9] = {
      { KBD_KEY_SHIFT,     "Shift", NULL, 1.5, false },
      { KBD_KEY_CHAR,      "z",     "z",  1.0, false },
      { KBD_KEY_CHAR,      "x",     "x",  1.0, false },
      { KBD_KEY_CHAR,      "c",     "c",  1.0, false },
      { KBD_KEY_CHAR,      "v",     "v",  1.0, false },
      { KBD_KEY_CHAR,      "b",     "b",  1.0, false },
      { KBD_KEY_CHAR,      "n",     "n",  1.0, false },
      { KBD_KEY_CHAR,      "m",     "m",  1.0, false },
      { KBD_KEY_BACKSPACE, "Bksp",  NULL, 1.5, false },
    };
    static const KeySpec row3_hi[9] = {
      { KBD_KEY_SHIFT,     "Shift", NULL, 1.5, false },
      { KBD_KEY_CHAR,      "Z",     "Z",  1.0, false },
      { KBD_KEY_CHAR,      "X",     "X",  1.0, false },
      { KBD_KEY_CHAR,      "C",     "C",  1.0, false },
      { KBD_KEY_CHAR,      "V",     "V",  1.0, false },
      { KBD_KEY_CHAR,      "B",     "B",  1.0, false },
      { KBD_KEY_CHAR,      "N",     "N",  1.0, false },
      { KBD_KEY_CHAR,      "M",     "M",  1.0, false },
      { KBD_KEY_BACKSPACE, "Bksp",  NULL, 1.5, false },
    };

    layout_weighted_row(out, shifted ? row0_hi : row0_lo, 10,
                        x0, y0 + 0.0 * (key_h + gap), inner_w, key_h, gap, false);
    layout_weighted_row(out, shifted ? row1_hi : row1_lo, 10,
                        x0, y0 + 1.0 * (key_h + gap), inner_w, key_h, gap, false);
    layout_centered_row(out, shifted ? row2_hi : row2_lo, 9,
                        x0, y0 + 2.0 * (key_h + gap), inner_w, unit_w, key_h, gap);
    layout_weighted_row(out, shifted ? row3_hi : row3_lo, 9,
                        x0, y0 + 3.0 * (key_h + gap), inner_w, key_h, gap, shifted);
    layout_weighted_row(out, row4, 4,
                        x0, y0 + 4.0 * (key_h + gap), inner_w, key_h, gap, false);
  } else {
    /* All 32 printable ASCII punctuation/symbol characters */
    static const KeySpec sym0[10] = {
      { KBD_KEY_CHAR, "!", "!", 1.0, false }, { KBD_KEY_CHAR, "@", "@", 1.0, false },
      { KBD_KEY_CHAR, "#", "#", 1.0, false }, { KBD_KEY_CHAR, "$", "$", 1.0, false },
      { KBD_KEY_CHAR, "%", "%", 1.0, false }, { KBD_KEY_CHAR, "^", "^", 1.0, false },
      { KBD_KEY_CHAR, "&", "&", 1.0, false }, { KBD_KEY_CHAR, "*", "*", 1.0, false },
      { KBD_KEY_CHAR, "(", "(", 1.0, false }, { KBD_KEY_CHAR, ")", ")", 1.0, false },
    };
    static const KeySpec sym1[8] = {
      { KBD_KEY_CHAR, "-", "-", 1.0, false }, { KBD_KEY_CHAR, "_", "_", 1.0, false },
      { KBD_KEY_CHAR, "=", "=", 1.0, false }, { KBD_KEY_CHAR, "+", "+", 1.0, false },
      { KBD_KEY_CHAR, "[", "[", 1.0, false }, { KBD_KEY_CHAR, "]", "]", 1.0, false },
      { KBD_KEY_CHAR, "{", "{", 1.0, false }, { KBD_KEY_CHAR, "}", "}", 1.0, false },
    };
    static const KeySpec sym2[8] = {
      { KBD_KEY_CHAR, "\\", "\\", 1.0, false }, { KBD_KEY_CHAR, "|", "|", 1.0, false },
      { KBD_KEY_CHAR, ";",  ";",  1.0, false }, { KBD_KEY_CHAR, ":", ":", 1.0, false },
      { KBD_KEY_CHAR, "'",  "'",  1.0, false }, { KBD_KEY_CHAR, "\"", "\"", 1.0, false },
      { KBD_KEY_CHAR, "<",  "<",  1.0, false }, { KBD_KEY_CHAR, ">", ">", 1.0, false },
    };
    static const KeySpec sym3_chars[6] = {
      { KBD_KEY_CHAR, ",", ",", 1.0, false }, { KBD_KEY_CHAR, ".", ".", 1.0, false },
      { KBD_KEY_CHAR, "/", "/", 1.0, false }, { KBD_KEY_CHAR, "?", "?", 1.0, false },
      { KBD_KEY_CHAR, "`", "`", 1.0, false }, { KBD_KEY_CHAR, "~", "~", 1.0, false },
    };
    static const KeySpec sym3_bksp = { KBD_KEY_BACKSPACE, "Bksp", NULL, 1.5, false };

    layout_weighted_row(out, sym0, 10,
                        x0, y0 + 0.0 * (key_h + gap), inner_w, key_h, gap, false);
    layout_weighted_row(out, sym1, 8,
                        x0, y0 + 1.0 * (key_h + gap), inner_w, key_h, gap, false);
    layout_weighted_row(out, sym2, 8,
                        x0, y0 + 2.0 * (key_h + gap), inner_w, key_h, gap, false);

    /* Keep Backspace aligned with the alpha page */
    double bksp_w = (inner_w - 8.0 * gap) * 0.15;
    double left_w = inner_w - bksp_w - gap;
    double row3_y = y0 + 3.0 * (key_h + gap);
    layout_weighted_row(out, sym3_chars, 6, x0, row3_y, left_w, key_h, gap, false);
    add_key(out, &sym3_bksp, x0 + left_w + gap, row3_y, bksp_w, key_h, false);

    layout_weighted_row(out, row4, 4,
                        x0, y0 + 4.0 * (key_h + gap), inner_w, key_h, gap, false);
  }
}

const TouchKey *touch_kbd_hit_test(const TouchKeyboardLayout *layout,
                                   double lx, double ly) {
  if (!layout || !point_in_rect(lx, ly, layout->panel)) return NULL;
  for (int i = 0; i < layout->key_count; i++) {
    if (point_in_rect(lx, ly, layout->keys[i].rect)) {
      return &layout->keys[i];
    }
  }
  return NULL;
}

void touch_kbd_close(SplashState *state) {
  if (!state) return;
  state->keyboard_visible = false;
  state->keyboard_shift = false;
  state->keyboard_symbols = false;
}

void touch_kbd_set_phase(SplashState *state, SplashPhase phase) {
  if (!state) return;
  state->phase = phase;
  if (phase != PHASE_PASSWORD) {
    touch_kbd_close(state);
  }
}

bool touch_kbd_handle_hit(SplashState *state, double lw, double lh,
                          Rect eye_rect, Rect layout_rect, Rect field_rect,
                          double lx, double ly, bool is_touch,
                          const TouchKbdActions *actions, void *ctx) {
  if (!state || state->phase != PHASE_PASSWORD) return false;

  if (state->keyboard_visible) {
    TouchKeyboardLayout layout;
    touch_kbd_layout(&layout, lw, lh, state->keyboard_shift, state->keyboard_symbols);
    const TouchKey *key = touch_kbd_hit_test(&layout, lx, ly);
    if (key) {
      switch (key->kind) {
        case KBD_KEY_CHAR:
          if (key->text && actions && actions->on_append) {
            actions->on_append(ctx, key->text);
          }
          if (state->keyboard_shift && !state->keyboard_symbols) {
            state->keyboard_shift = false;
            if (actions && actions->on_state_changed) {
              actions->on_state_changed(ctx, is_touch, false);
            }
          }
          break;
        case KBD_KEY_SPACE:
          if (key->text && actions && actions->on_append) {
            actions->on_append(ctx, key->text);
          }
          break;
        case KBD_KEY_SHIFT:
          state->keyboard_shift = !state->keyboard_shift;
          if (actions && actions->on_state_changed) {
            actions->on_state_changed(ctx, is_touch, true);
          }
          break;
        case KBD_KEY_BACKSPACE:
          if (actions && actions->on_remove_last) {
            actions->on_remove_last(ctx);
          }
          break;
        case KBD_KEY_SYMBOLS:
          state->keyboard_symbols = !state->keyboard_symbols;
          state->keyboard_shift = false;
          if (actions && actions->on_state_changed) {
            actions->on_state_changed(ctx, is_touch, true);
          }
          break;
        case KBD_KEY_HIDE:
          touch_kbd_close(state);
          if (actions && actions->on_state_changed) {
            actions->on_state_changed(ctx, is_touch, false);
          }
          break;
        case KBD_KEY_ENTER:
          if (actions && actions->on_submit) {
            actions->on_submit(ctx);
          }
          break;
      }
      return true;
    }
    if (point_in_rect(lx, ly, layout.panel)) {
      return true;
    }
  }

  if (point_in_rect(lx, ly, eye_rect)) {
    if (actions && actions->on_toggle_reveal) actions->on_toggle_reveal(ctx);
    return true;
  }

  if (point_in_rect(lx, ly, layout_rect)) {
    if (actions && actions->on_next_layout) actions->on_next_layout(ctx);
    return true;
  }

  if (is_touch && !state->keyboard_visible && point_in_rect(lx, ly, field_rect)) {
    state->keyboard_visible = true;
    state->keyboard_shift = false;
    state->keyboard_symbols = false;
    if (actions && actions->on_state_changed) {
      actions->on_state_changed(ctx, true, true);
    }
    return true;
  }

  return false;
}
