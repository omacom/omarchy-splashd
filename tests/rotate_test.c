#include "splash.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_rotation(int rotation, const uint32_t *expect, int ew, int eh) {
  const int sw = 3, sh = 2, sstride = 5, dstride = 4;
  uint32_t src[2 * 5];
  memset(src, 0xff, sizeof(src));
  for (int y = 0; y < sh; y++)
    for (int x = 0; x < sw; x++) src[y * sstride + x] = (uint32_t)(y * sw + x + 1);

  uint32_t dst[3 * 4];
  memset(dst, 0xee, sizeof(dst));
  splash_rotate_blit(dst, dstride, ew, eh, src, sstride, sw, sh, rotation);

  for (int y = 0; y < eh; y++)
    for (int x = 0; x < ew; x++) {
      uint32_t got = dst[y * dstride + x];
      uint32_t want = expect[y * ew + x];
      if (got != want) {
        fprintf(stderr, "rot %d: at (%d,%d) got %u want %u\n", rotation, x, y, got, want);
        assert(0);
      }
    }
  for (int y = 0; y < eh; y++)
    for (int x = ew; x < dstride; x++) {
      if (dst[y * dstride + x] != 0xeeeeeeee) {
        fprintf(stderr, "rot %d: wrote past width at (%d,%d)\n", rotation, x, y);
        assert(0);
      }
    }
}

static void test_input_matches_blit(int rotation) {
  /* An absolute pointer event arrives in panel axes; after the input mapping it
   * must land on the source pixel that the blit put at that destination spot. */
  const int sw = 4, sh = 3;
  uint32_t src[sh * sw];
  for (int y = 0; y < sh; y++)
    for (int x = 0; x < sw; x++) src[y * sw + x] = (uint32_t)(y * sw + x + 1);

  int dw = sw, dh = sh;
  if (rotation == SPLASH_ROTATE_CW || rotation == SPLASH_ROTATE_CCW) {
    dw = sh;
    dh = sw;
  }
  uint32_t dst[dh * dw];
  if (rotation == SPLASH_ROTATE_NONE) {
    for (int y = 0; y < sh; y++)
      for (int x = 0; x < sw; x++) dst[y * dw + x] = src[y * sw + x];
  } else {
    splash_rotate_blit(dst, dw, dw, dh, src, sw, sw, sh, rotation);
  }

  for (int y = 0; y < dh; y++)
    for (int x = 0; x < dw; x++) {
      double lx, ly;
      splash_input_to_logical(rotation, (x + 0.5) / dw, (y + 0.5) / dh, &lx, &ly);
      int sx = (int)(lx * sw);
      int sy = (int)(ly * sh);
      if (sx < 0) sx = 0;
      if (sy < 0) sy = 0;
      if (sx >= sw) sx = sw - 1;
      if (sy >= sh) sy = sh - 1;
      uint32_t want = src[sy * sw + sx];
      uint32_t got = dst[y * dw + x];
      if (got != want) {
        fprintf(stderr, "rot %d input: phys (%d,%d) -> src (%d,%d) == %u, frame has %u\n",
                rotation, x, y, sx, sy, want, got);
        assert(0);
      }
    }
}

int main(void) {
  const uint32_t cw[] = { 4, 1, 5, 2, 6, 3 };
  const uint32_t ccw[] = { 3, 6, 2, 5, 1, 4 };
  const uint32_t r180[] = { 6, 5, 4, 3, 2, 1 };

  test_rotation(SPLASH_ROTATE_CW, cw, 2, 3);
  test_rotation(SPLASH_ROTATE_CCW, ccw, 2, 3);
  test_rotation(SPLASH_ROTATE_180, r180, 3, 2);

  test_input_matches_blit(SPLASH_ROTATE_NONE);
  test_input_matches_blit(SPLASH_ROTATE_CW);
  test_input_matches_blit(SPLASH_ROTATE_CCW);
  test_input_matches_blit(SPLASH_ROTATE_180);

  assert(splash_rotation_from_name("cw") == SPLASH_ROTATE_CW);
  assert(splash_rotation_from_name("left_side_up") == SPLASH_ROTATE_CCW);
  assert(splash_rotation_from_name("upside_down") == SPLASH_ROTATE_180);
  assert(splash_rotation_from_name("normal") == SPLASH_ROTATE_NONE);
  assert(splash_rotation_from_name("bogus") == -1);

  assert(splash_output_transform(SPLASH_ROTATE_CW) == 3);
  assert(splash_output_transform(SPLASH_ROTATE_CCW) == 1);
  assert(splash_output_transform(SPLASH_ROTATE_180) == 2);
  assert(splash_output_transform(SPLASH_ROTATE_NONE) == 0);

  puts("rotate tests passed");
  return 0;
}
