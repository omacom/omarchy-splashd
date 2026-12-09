#include "splash.h"

#include <string.h>

/* Rotate on the CPU in cache-sized tiles: a whole destination row of a 90/270
 * frame is a column of the source, so rotating row by row would touch a fresh
 * cache line per pixel. Tiles keep both sides of the copy close together. */
#define ROTATE_TILE 64

int splash_rotation_from_name(const char *name) {
  if (!name || !*name) return -1;
  if (strcmp(name, "none") == 0 || strcmp(name, "normal") == 0 || strcmp(name, "0") == 0) {
    return SPLASH_ROTATE_NONE;
  }
  if (strcmp(name, "cw") == 0 || strcmp(name, "clockwise") == 0 ||
      strcmp(name, "right_side_up") == 0 || strcmp(name, "90") == 0) {
    return SPLASH_ROTATE_CW;
  }
  if (strcmp(name, "ccw") == 0 || strcmp(name, "counterclockwise") == 0 ||
      strcmp(name, "left_side_up") == 0 || strcmp(name, "270") == 0) {
    return SPLASH_ROTATE_CCW;
  }
  if (strcmp(name, "180") == 0 || strcmp(name, "upside_down") == 0) {
    return SPLASH_ROTATE_180;
  }
  return -1;
}

int splash_output_transform(int rotation) {
  switch (rotation) {
  case SPLASH_ROTATE_CW:
    return 3; /* WL_OUTPUT_TRANSFORM_270 */
  case SPLASH_ROTATE_CCW:
    return 1; /* WL_OUTPUT_TRANSFORM_90 */
  case SPLASH_ROTATE_180:
    return 2; /* WL_OUTPUT_TRANSFORM_180 */
  default:
    return 0; /* WL_OUTPUT_TRANSFORM_NORMAL */
  }
}

void splash_input_to_logical(int rotation, double nx, double ny, double *lx, double *ly) {
  switch (rotation) {
  case SPLASH_ROTATE_CW:
    *lx = ny;
    *ly = 1.0 - nx;
    break;
  case SPLASH_ROTATE_CCW:
    *lx = 1.0 - ny;
    *ly = nx;
    break;
  case SPLASH_ROTATE_180:
    *lx = 1.0 - nx;
    *ly = 1.0 - ny;
    break;
  default:
    *lx = nx;
    *ly = ny;
    break;
  }
}

void splash_rotate_blit(uint32_t *dst, int dst_stride, int dst_w, int dst_h,
                        const uint32_t *src, int src_stride,
                        int src_w, int src_h, int rotation) {
  if (!dst || !src || dst_stride <= 0 || src_stride <= 0 ||
      dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) {
    return;
  }

  if (rotation == SPLASH_ROTATE_180) {
    if (dst_w != src_w || dst_h != src_h) return;
    for (int y = 0; y < src_h; y++) {
      const uint32_t *s = src + (size_t)(src_h - 1 - y) * src_stride;
      uint32_t *d = dst + (size_t)y * dst_stride;
      for (int x = 0; x < src_w; x++) d[x] = s[src_w - 1 - x];
    }
    return;
  }

  /* dst(x', y') = src(y', src_h - 1 - x') when clockwise, and
   * dst(x', y') = src(src_w - 1 - y', x') when counter-clockwise, so the
   * destination has the source's dimensions swapped. */
  bool cw = rotation == SPLASH_ROTATE_CW;
  bool ccw = rotation == SPLASH_ROTATE_CCW;
  if (!cw && !ccw) return;
  if (dst_w != src_h || dst_h != src_w) return;

  for (int sy0 = 0; sy0 < src_h; sy0 += ROTATE_TILE) {
    int sy1 = sy0 + ROTATE_TILE < src_h ? sy0 + ROTATE_TILE : src_h;
    for (int sx0 = 0; sx0 < src_w; sx0 += ROTATE_TILE) {
      int sx1 = sx0 + ROTATE_TILE < src_w ? sx0 + ROTATE_TILE : src_w;
      for (int y = sy0; y < sy1; y++) {
        const uint32_t *s = src + (size_t)y * src_stride;
        if (cw) {
          int dx = src_h - 1 - y;
          for (int x = sx0; x < sx1; x++) {
            dst[(size_t)x * dst_stride + dx] = s[x];
          }
        } else {
          int dy = src_w - 1;
          for (int x = sx0; x < sx1; x++) {
            dst[(size_t)(dy - x) * dst_stride + y] = s[x];
          }
        }
      }
    }
  }
}
