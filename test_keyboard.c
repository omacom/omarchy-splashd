#include "splash.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

typedef struct {
  int w;
  int h;
  int scale;
  const char *name;
} Resolution;

static const Resolution RESOLUTIONS[] = {
  { 1920, 1080, 1, "1920x1080" },
  { 1920, 1080, 2, "1920x1080@2x" },
  { 960,  540,  1, "960x540" },
  { 640,  360,  1, "640x360" },
  { 480,  800,  1, "480x800" },
  { 360,  640,  1, "360x640" },
};

static bool rects_overlap(Rect a, Rect b) {
  return a.w > 0.0 && a.h > 0.0 && b.w > 0.0 && b.h > 0.0 &&
         a.x < b.x + b.w && a.x + a.w > b.x &&
         a.y < b.y + b.h && a.y + a.h > b.y;
}

static bool rect_contains(Rect outer, Rect inner, double eps) {
  return inner.x >= outer.x - eps &&
         inner.y >= outer.y - eps &&
         inner.x + inner.w <= outer.x + outer.w + eps &&
         inner.y + inner.h <= outer.y + outer.h + eps;
}

typedef struct {
  SplashState ui;
  int submit_count;
  int reveal_toggles;
  int layout_cycles;
  int state_changes;
  int pointer_hides;
  int reveal_touches;
} Harness;

static void h_append(void *ctx, const char *utf8) {
  Harness *h = ctx;
  size_t len = strlen(utf8);
  assert(h->ui.password_len + len < MAX_PASSWORD_BYTES);
  memcpy(h->ui.password + h->ui.password_len, utf8, len);
  h->ui.password_len += len;
  h->ui.password[h->ui.password_len] = '\0';
}

static void h_remove_last(void *ctx) {
  Harness *h = ctx;
  if (h->ui.password_len > 0) {
    h->ui.password[--h->ui.password_len] = '\0';
  }
}

static void h_submit(void *ctx) {
  Harness *h = ctx;
  h->submit_count++;
  touch_kbd_set_phase(&h->ui, PHASE_PROGRESS);
}

static void h_toggle_reveal(void *ctx) {
  Harness *h = ctx;
  h->reveal_toggles++;
  h->ui.password_revealed = !h->ui.password_revealed;
}

static void h_next_layout(void *ctx) {
  Harness *h = ctx;
  h->layout_cycles++;
  if (h->ui.layout_count > 1) {
    h->ui.layout_index = (h->ui.layout_index + 1) % h->ui.layout_count;
  }
}

static void h_state_changed(void *ctx, bool hide_pointer, bool touch_reveal) {
  Harness *h = ctx;
  h->state_changes++;
  if (hide_pointer) h->pointer_hides++;
  if (touch_reveal) h->reveal_touches++;
}

static const TouchKbdActions H_ACTIONS = {
  .on_append = h_append,
  .on_remove_last = h_remove_last,
  .on_submit = h_submit,
  .on_toggle_reveal = h_toggle_reveal,
  .on_next_layout = h_next_layout,
  .on_state_changed = h_state_changed,
};

static const TouchKey *find_key_by_label(const TouchKeyboardLayout *layout, const char *label) {
  for (int i = 0; i < layout->key_count; i++) {
    if (strcmp(layout->keys[i].label, label) == 0) {
      return &layout->keys[i];
    }
  }
  return NULL;
}

static void test_ascii_coverage(void) {
  bool seen[128] = { false };
  struct { bool shifted; bool symbols; } pages[3] = {
    { false, false },
    { true,  false },
    { false, true  },
  };

  for (int p = 0; p < 3; p++) {
    TouchKeyboardLayout layout;
    touch_kbd_layout(&layout, 1920.0, 1080.0, pages[p].shifted, pages[p].symbols);
    for (int i = 0; i < layout.key_count; i++) {
      const TouchKey *k = &layout.keys[i];
      if ((k->kind == KBD_KEY_CHAR || k->kind == KBD_KEY_SPACE) && k->text) {
        assert(strlen(k->text) == 1);
        unsigned char c = (unsigned char)k->text[0];
        assert(c >= 0x20 && c <= 0x7e);
        seen[c] = true;
      }
    }
  }

  for (int c = 0x20; c <= 0x7e; c++) {
    if (!seen[c]) {
      fprintf(stderr, "FAIL: missing printable ASCII 0x%02x ('%c')\n", c, (char)c);
      abort();
    }
  }
  printf("PASS: ascii_coverage (all 95 printable ASCII characters 0x20..0x7E reachable)\n");
}

static void test_geometry_and_hit_testing(void) {
  struct { bool shifted; bool symbols; const char *name; } pages[3] = {
    { false, false, "alpha" },
    { true,  false, "shift" },
    { false, true,  "symbols" },
  };

  Renderer *r = renderer_create(SPLASH_FONT_PATH);
  assert(r != NULL);

  for (size_t ri = 0; ri < sizeof(RESOLUTIONS) / sizeof(RESOLUTIONS[0]); ri++) {
    const Resolution *res = &RESOLUTIONS[ri];
    double lw = (double)res->w / res->scale;
    double lh = (double)res->h / res->scale;
    Rect screen = { 0.0, 0.0, lw, lh };

    uint32_t *buf = calloc((size_t)res->w * (size_t)res->h, sizeof(uint32_t));
    assert(buf != NULL);

    for (int p = 0; p < 3; p++) {
      TouchKeyboardLayout layout;
      touch_kbd_layout(&layout, lw, lh, pages[p].shifted, pages[p].symbols);

      assert(layout.key_count > 0);
      assert(rect_contains(screen, layout.panel, 0.01));

      /* Verify required control keys exist */
      assert(find_key_by_label(&layout, "Hide") != NULL);
      assert(find_key_by_label(&layout, "Bksp") != NULL);
      assert(find_key_by_label(&layout, "Space") != NULL);
      assert(find_key_by_label(&layout, "Enter") != NULL);
      if (pages[p].symbols) {
        assert(find_key_by_label(&layout, "ABC") != NULL);
      } else {
        assert(find_key_by_label(&layout, "Sym") != NULL);
        const TouchKey *sh = find_key_by_label(&layout, "Shift");
        assert(sh != NULL);
        assert(sh->active == pages[p].shifted);
      }

      /* Verify every key inside panel, non-overlapping, and center hits itself */
      for (int i = 0; i < layout.key_count; i++) {
        Rect kr = layout.keys[i].rect;
        assert(kr.w > 10.0 && kr.h > 10.0);
        assert(rect_contains(layout.panel, kr, 0.01));
        for (int j = i + 1; j < layout.key_count; j++) {
          assert(!rects_overlap(kr, layout.keys[j].rect));
        }
        const TouchKey *hit = touch_kbd_hit_test(&layout, kr.x + kr.w * 0.5, kr.y + kr.h * 0.5);
        assert(hit == &layout.keys[i]);
      }

      /* Point above panel does not hit any key */
      assert(touch_kbd_hit_test(&layout, lw * 0.5, layout.panel.y - 5.0) == NULL);

      /* Render full frame and verify UI rects do not collide with keyboard */
      SplashState st;
      memset(&st, 0, sizeof(st));
      splash_colors_defaults(&st.colors);
      st.phase = PHASE_PASSWORD;
      st.keyboard_visible = true;
      st.keyboard_shift = pages[p].shifted;
      st.keyboard_symbols = pages[p].symbols;
      st.layout_count = 2;
      strcpy(st.layout_labels[0], "US");
      strcpy(st.layout_labels[1], "ES");
      strcpy(st.password, "secret");
      st.password_len = 6;

      Rect eye_r, lay_r, field_r;
      renderer_draw(r, buf, res->w, res->h, res->w, res->scale, &st, false,
                    &eye_r, &lay_r, &field_r);

      assert(rect_contains(screen, field_r, 0.01));
      assert(!rects_overlap(field_r, layout.panel));
      assert(!rects_overlap(eye_r, layout.panel));
      assert(!rects_overlap(lay_r, layout.panel));

      /* Verify lock icon stays inside the left edge */
      double lock_w = (field_r.h * 0.8) * 84.0 / 96.0;
      double lock_x = field_r.x - 15.0 - lock_w;
      assert(lock_x >= 0.0);
    }

    free(buf);
  }

  renderer_destroy(r);
  printf("PASS: geometry_and_hit_testing (6 resolutions x 3 pages, zero overlaps)\n");
}

static double measure_ft_advance(FT_Face face, const char *text, int px) {
  FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px);
  double pen = 0.0;
  for (const char *p = text; *p; p++) {
    if (FT_Load_Char(face, (unsigned char)*p, FT_LOAD_DEFAULT) == 0) {
      pen += face->glyph->advance.x / 64.0;
    }
  }
  return pen;
}

static int compute_key_px(FT_Face face, const TouchKey *key, int scale) {
  double s = (double)scale;
  bool is_single = (key->label[0] != '\0' && key->label[1] == '\0');
  double ratio = is_single ? 0.46 : 0.36;
  double max_logical = is_single ? 24.0 : 18.0;
  double clamped = key->rect.h * ratio;
  if (clamped < 9.0) clamped = 9.0;
  if (clamped > max_logical) clamped = max_logical;
  int px = (int)lround(clamped * s);
  double hpad = key->rect.w * 0.10;
  if (hpad < 3.0) hpad = 3.0;
  if (hpad > 10.0) hpad = 10.0;
  double max_w = (key->rect.w - 2.0 * hpad) * s;
  if (max_w < 4.0) max_w = 4.0;
  int min_px = (int)lround(8.0 * s);
  if (min_px < 8) min_px = 8;
  while (px > min_px && measure_ft_advance(face, key->label, px) > max_w) {
    px--;
  }
  return px;
}

static void test_freetype_label_fit(void) {
  FT_Library ft = NULL;
  FT_Face face = NULL;
  assert(FT_Init_FreeType(&ft) == 0);
  assert(FT_New_Face(ft, SPLASH_FONT_PATH, 0, &face) == 0);

  struct { bool shifted; bool symbols; const char *name; } pages[3] = {
    { false, false, "alpha" },
    { true,  false, "shift" },
    { false, true,  "symbols" },
  };

  int checked_keys = 0;

  for (size_t ri = 0; ri < sizeof(RESOLUTIONS) / sizeof(RESOLUTIONS[0]); ri++) {
    const Resolution *res = &RESOLUTIONS[ri];
    double s = (double)res->scale;
    double lw = (double)res->w / s;
    double lh = (double)res->h / s;

    for (int p = 0; p < 3; p++) {
      TouchKeyboardLayout layout;
      touch_kbd_layout(&layout, lw, lh, pages[p].shifted, pages[p].symbols);

      int char_px = 0, label_px = 0;
      for (int i = 0; i < layout.key_count; i++) {
        const TouchKey *k = &layout.keys[i];
        bool is_single = (k->label[0] != '\0' && k->label[1] == '\0');
        int px = compute_key_px(face, k, res->scale);
        if (is_single) {
          if (char_px == 0 || px < char_px) char_px = px;
        } else {
          if (label_px == 0 || px < label_px) label_px = px;
        }
      }

      for (int i = 0; i < layout.key_count; i++) {
        const TouchKey *k = &layout.keys[i];
        bool is_single = (k->label[0] != '\0' && k->label[1] == '\0');
        int px = is_single ? char_px : label_px;
        double bw = (k->active ? 1.5 : 1.0) * s;

        double kx = k->rect.x * s;
        double ky = k->rect.y * s;
        double kw = k->rect.w * s;
        double kh = k->rect.h * s;

        double tw = measure_ft_advance(face, k->label, px);
        double tx = kx + (kw - tw) * 0.5;
        double ty = ky + kh * 0.5;

        FT_Set_Pixel_Sizes(face, 0, (FT_UInt)px);
        double asc = face->size->metrics.ascender / 64.0;
        double desc = face->size->metrics.descender / 64.0;
        double baseline = ty + (asc + desc) * 0.5 - desc * 0.15;

        double pen_x = tx;
        int min_x = 1000000, max_x = -1000000;
        int min_y = 1000000, max_y = -1000000;
        for (const char *c = k->label; *c; c++) {
          assert(FT_Load_Char(face, (unsigned char)*c, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) == 0);
          FT_GlyphSlot g = face->glyph;
          FT_Bitmap *bm = &g->bitmap;
          int gx = (int)lround(pen_x) + g->bitmap_left;
          int gy = (int)lround(baseline) - g->bitmap_top;
          if (bm->width > 0 && bm->rows > 0) {
            if (gx < min_x) min_x = gx;
            if (gx + (int)bm->width > max_x) max_x = gx + (int)bm->width;
            if (gy < min_y) min_y = gy;
            if (gy + (int)bm->rows > max_y) max_y = gy + (int)bm->rows;
          }
          pen_x += g->advance.x / 64.0;
        }

        double inner_x0 = kx + bw;
        double inner_y0 = ky + bw;
        double inner_x1 = kx + kw - bw;
        double inner_y1 = ky + kh - bw;

        if (min_x < floor(inner_x0) || max_x > ceil(inner_x1) ||
            min_y < floor(inner_y0) || max_y > ceil(inner_y1)) {
          fprintf(stderr,
                  "FAIL: label '%s' overflows key at %s (%s): ink=[%d..%d, %d..%d] key=[%.1f..%.1f, %.1f..%.1f] px=%d\n",
                  k->label, res->name, pages[p].name,
                  min_x, max_x, min_y, max_y,
                  inner_x0, inner_x1, inner_y0, inner_y1, px);
          abort();
        }
        checked_keys++;
      }
    }
  }

  FT_Done_Face(face);
  FT_Done_FreeType(ft);
  printf("PASS: freetype_label_fit (%d rendered key labels verified strictly inside key bounds)\n",
         checked_keys);
}

static void tap_key_label(Harness *h, double lw, double lh, Rect eye_r, Rect lay_r, Rect field_r,
                          const char *label) {
  TouchKeyboardLayout layout;
  touch_kbd_layout(&layout, lw, lh, h->ui.keyboard_shift, h->ui.keyboard_symbols);
  const TouchKey *k = find_key_by_label(&layout, label);
  assert(k != NULL);
  bool consumed = touch_kbd_handle_hit(&h->ui, lw, lh, eye_r, lay_r, field_r,
                                       k->rect.x + k->rect.w * 0.5,
                                       k->rect.y + k->rect.h * 0.5,
                                       true, &H_ACTIONS, h);
  assert(consumed);
}

static void test_interactions_and_lifecycle(void) {
  Renderer *r = renderer_create(SPLASH_FONT_PATH);
  assert(r != NULL);
  const int w = 960, h_px = 540, scale = 1;
  uint32_t *buf = calloc((size_t)w * (size_t)h_px, sizeof(uint32_t));
  assert(buf != NULL);

  Harness h;
  memset(&h, 0, sizeof(h));
  splash_colors_defaults(&h.ui.colors);
  h.ui.phase = PHASE_PASSWORD;
  h.ui.layout_count = 2;
  strcpy(h.ui.layout_labels[0], "US");
  strcpy(h.ui.layout_labels[1], "ES");

  Rect eye_r, lay_r, field_r;
  renderer_draw(r, buf, w, h_px, w, scale, &h.ui, false, &eye_r, &lay_r, &field_r);

  double field_cx = field_r.x + 30.0;
  double field_cy = field_r.y + field_r.h * 0.5;
  double eye_cx = eye_r.x + eye_r.w * 0.5;
  double eye_cy = eye_r.y + eye_r.h * 0.5;
  double lay_cx = lay_r.x + lay_r.w * 0.5;
  double lay_cy = lay_r.y + lay_r.h * 0.5;

  /* 1. Mouse/touchpad click on password field MUST NOT open keyboard */
  bool hit = touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                                  field_cx, field_cy, false, &H_ACTIONS, &h);
  assert(!hit);
  assert(!h.ui.keyboard_visible);

  /* 2. Mouse click on eye and layout still works without opening keyboard */
  assert(touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                              eye_cx, eye_cy, false, &H_ACTIONS, &h));
  assert(h.reveal_toggles == 1 && !h.ui.keyboard_visible);
  assert(touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                              lay_cx, lay_cy, false, &H_ACTIONS, &h));
  assert(h.layout_cycles == 1 && !h.ui.keyboard_visible);

  /* 3. Touch tap on eye toggles reveal without opening keyboard */
  assert(touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                              eye_cx, eye_cy, true, &H_ACTIONS, &h));
  assert(h.reveal_toggles == 2 && !h.ui.keyboard_visible);

  /* 4. Touch tap on password field OPENS keyboard */
  assert(touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                              field_cx, field_cy, true, &H_ACTIONS, &h));
  assert(h.ui.keyboard_visible && !h.ui.keyboard_shift && !h.ui.keyboard_symbols);
  assert(h.pointer_hides == 1);

  /* Re-render to get shifted field/eye/layout rects while keyboard is visible */
  renderer_draw(r, buf, w, h_px, w, scale, &h.ui, false, &eye_r, &lay_r, &field_r);

  /* 5. Shift one-shot + toggle + typing + symbols + space + backspace */
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Shift");
  assert(h.ui.keyboard_shift);
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Shift");
  assert(!h.ui.keyboard_shift);
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Shift");
  assert(h.ui.keyboard_shift);
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "P");
  assert(!h.ui.keyboard_shift); /* auto-released after char */
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "w");
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "9");
  assert(strcmp(h.ui.password, "Pw9") == 0);

  /* Switch to symbols */
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Sym");
  assert(h.ui.keyboard_symbols && !h.ui.keyboard_shift);
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "@");
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "~");
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "\\");
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Bksp");
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Space");
  assert(strcmp(h.ui.password, "Pw9@~ ") == 0);

  /* Switch back to alpha */
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "ABC");
  assert(!h.ui.keyboard_symbols);

  /* 6. Physical keyboard continues working while touch keyboard is open */
  h_append(&h, "!");
  assert(strcmp(h.ui.password, "Pw9@~ !") == 0);
  assert(h.ui.keyboard_visible);

  /* 7. Hide closes keyboard and preserves password */
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Hide");
  assert(!h.ui.keyboard_visible && !h.ui.keyboard_shift && !h.ui.keyboard_symbols);
  assert(strcmp(h.ui.password, "Pw9@~ !") == 0);

  /* 8. Re-open, then Enter submits and phase transition auto-closes keyboard */
  renderer_draw(r, buf, w, h_px, w, scale, &h.ui, false, &eye_r, &lay_r, &field_r);
  assert(touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                              field_r.x + 30.0, field_r.y + field_r.h * 0.5,
                              true, &H_ACTIONS, &h));
  assert(h.ui.keyboard_visible);
  tap_key_label(&h, w, h_px, eye_r, lay_r, field_r, "Enter");
  assert(h.submit_count == 1);
  assert(h.ui.phase == PHASE_PROGRESS);
  assert(!h.ui.keyboard_visible);

  /* 9. Touch tap outside PHASE_PASSWORD does not open keyboard */
  assert(!touch_kbd_handle_hit(&h.ui, w, h_px, eye_r, lay_r, field_r,
                               field_r.x + 30.0, field_r.y + field_r.h * 0.5,
                               true, &H_ACTIONS, &h));
  assert(!h.ui.keyboard_visible);

  /* 10. Leaving PHASE_PASSWORD to PHASE_SPLASH also auto-closes keyboard */
  touch_kbd_set_phase(&h.ui, PHASE_PASSWORD);
  h.ui.keyboard_visible = true;
  h.ui.keyboard_shift = true;
  h.ui.keyboard_symbols = true;
  touch_kbd_set_phase(&h.ui, PHASE_SPLASH);
  assert(!h.ui.keyboard_visible && !h.ui.keyboard_shift && !h.ui.keyboard_symbols);

  /* 11. Keyboard never renders in PHASE_SPLASH even if flag were set */
  SplashState s1, s2;
  memset(&s1, 0, sizeof(s1));
  splash_colors_defaults(&s1.colors);
  s1.phase = PHASE_SPLASH;
  s2 = s1;
  s2.keyboard_visible = true;
  uint32_t *buf2 = calloc((size_t)w * (size_t)h_px, sizeof(uint32_t));
  assert(buf2 != NULL);
  renderer_draw(r, buf, w, h_px, w, scale, &s1, false, NULL, NULL, NULL);
  renderer_draw(r, buf2, w, h_px, w, scale, &s2, false, NULL, NULL, NULL);
  assert(memcmp(buf, buf2, (size_t)w * (size_t)h_px * sizeof(uint32_t)) == 0);

  free(buf2);
  free(buf);
  renderer_destroy(r);
  printf("PASS: interactions_and_lifecycle (touch-only open, Shift/Sym/Hide, Enter, auto-close, physical input)\n");
}

int main(void) {
  test_ascii_coverage();
  test_geometry_and_hit_testing();
  test_freetype_label_fit();
  test_interactions_and_lifecycle();
  printf("ALL TESTS PASSED\n");
  return 0;
}
