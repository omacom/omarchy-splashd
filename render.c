#include "splash.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H

/* Exact 81x19 pixel grid of the Omarchy wordmark from default/splash/ui/Logo.qml */
static const char *const LOGO_GRID[19] = {
  ".................###.............................................................",
  "..#####......###########......#######....#######....#######....#...#......#...#..",
  ".#######....#############....########...########...########...##...##....##...##.",
  "###...###..###...###...###..###...###..###...###..###...###..###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###...###..###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###...##...###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###...#....###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###........###...###..###...###",
  "###...###..###...###...###.##########.#########...###.......###########.#########",
  "###...###..###...###...###.##########.########....###......###########..#########",
  "###...###..###...###...###..###...###..###........###........###...###........###",
  "###...###..###...###...###..###...###.##########..###...#....###...###...##...###",
  "###...###..###...###...###..###...###.##########..###...##...###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###...###..###...###..###...###",
  "###...###..###...###...###..###...###..###...###..###...###..###...###..###...###",
  ".#######....##...###...##...###...##...###...###..########...###...##....#######.",
  "..#####......#...###...#....###...#....###...###..#######....###...#......#####..",
  ".......................................###...##..................................",
  ".......................................###...#..................................."
};

struct Renderer {
  FT_Library ft;
  FT_Face face;
  bool has_font;
  SplashPicture picture;
};

static inline double clampd(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t pack_xrgb(Color c) {
  return ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.b;
}

static inline Color blend_color(Color bg, Color fg, double a) {
  a = clampd(a, 0.0, 1.0);
  double inv = 1.0 - a;
  Color out;
  out.r = (uint8_t)lround(bg.r * inv + fg.r * a);
  out.g = (uint8_t)lround(bg.g * inv + fg.g * a);
  out.b = (uint8_t)lround(bg.b * inv + fg.b * a);
  return out;
}

Color color_from_hex(const char *hex, Color fallback) {
  if (!hex || hex[0] != '#' || strlen(hex) != 7) return fallback;
  for (int i = 1; i < 7; i++) {
    if (!isxdigit((unsigned char)hex[i])) return fallback;
  }
  unsigned int r = 0, g = 0, b = 0;
  if (sscanf(hex + 1, "%2x%2x%2x", &r, &g, &b) != 3) return fallback;
  return (Color){ (uint8_t)r, (uint8_t)g, (uint8_t)b };
}

void splash_colors_defaults(SplashColors *c) {
  c->background = (Color){ 0x1a, 0x1b, 0x26 };
  c->foreground = (Color){ 0xc0, 0xca, 0xf5 };
  c->accent = (Color){ 0xa8, 0xcd, 0x76 };
  c->error = (Color){ 0xf7, 0x76, 0x8e };
}

void splash_colors_load(SplashColors *c, const char *path) {
  splash_colors_defaults(c);
  if (!path) return;
  FILE *f = fopen(path, "r");
  if (!f) return;
  char line[128];
  while (fgets(line, sizeof(line), f)) {
    char *nl = strpbrk(line, "\r\n");
    if (nl) *nl = '\0';
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = '\0';
    const char *key = line;
    const char *val = eq + 1;
    if (strcmp(key, "background") == 0) c->background = color_from_hex(val, c->background);
    else if (strcmp(key, "foreground") == 0) c->foreground = color_from_hex(val, c->foreground);
    else if (strcmp(key, "accent") == 0) c->accent = color_from_hex(val, c->accent);
    else if (strcmp(key, "error") == 0) c->error = color_from_hex(val, c->error);
  }
  fclose(f);
}

/* RGB <-> HSL matching Qt's QColor HSL model (h in [0,1), s in [0,1], l in [0,1]) */
static void rgb_to_hsl(Color c, double *h_out, double *s_out, double *l_out) {
  double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
  double mx = fmax(r, fmax(g, b));
  double mn = fmin(r, fmin(g, b));
  double l = (mx + mn) * 0.5;
  double d = mx - mn;
  double h = 0.0, s = 0.0;
  if (d > 1e-9) {
    s = l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
    if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
    else if (mx == g) h = (b - r) / d + 2.0;
    else h = (r - g) / d + 4.0;
    h /= 6.0;
  }
  *h_out = h;
  *s_out = s;
  *l_out = l;
}

static double hue_to_rgb(double p, double q, double t) {
  if (t < 0.0) t += 1.0;
  if (t > 1.0) t -= 1.0;
  if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
  if (t < 0.5) return q;
  if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
  return p;
}

static Color hsl_to_rgb(double h, double s, double l) {
  double r, g, b;
  if (s <= 1e-9) {
    r = g = b = l;
  } else {
    double q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
    double p = 2.0 * l - q;
    r = hue_to_rgb(p, q, h + 1.0 / 3.0);
    g = hue_to_rgb(p, q, h);
    b = hue_to_rgb(p, q, h - 1.0 / 3.0);
  }
  return (Color){
    (uint8_t)lround(clampd(r, 0.0, 1.0) * 255.0),
    (uint8_t)lround(clampd(g, 0.0, 1.0) * 255.0),
    (uint8_t)lround(clampd(b, 0.0, 1.0) * 255.0),
  };
}

/* Pixel surface helper */
typedef struct {
  uint32_t *px;
  int w;
  int h;
  int stride;
  int clip_x0, clip_y0, clip_x1, clip_y1;
} Canvas;

static inline void blend_pixel(Canvas *cv, int x, int y, Color fg, double a) {
  if (x < cv->clip_x0 || x >= cv->clip_x1 || y < cv->clip_y0 || y >= cv->clip_y1) return;
  if (a <= 0.001) return;
  uint32_t *dst = &cv->px[y * cv->stride + x];
  if (a >= 0.999) {
    *dst = pack_xrgb(fg);
    return;
  }
  uint32_t bgp = *dst;
  Color bg = { (uint8_t)((bgp >> 16) & 0xff), (uint8_t)((bgp >> 8) & 0xff), (uint8_t)(bgp & 0xff) };
  *dst = pack_xrgb(blend_color(bg, fg, a));
}

static void fill_rect(Canvas *cv, double x, double y, double w, double h, Color c, double alpha) {
  int x0 = (int)floor(x), y0 = (int)floor(y);
  int x1 = (int)ceil(x + w), y1 = (int)ceil(y + h);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  for (int py = y0; py < y1; py++) {
    double cov_y = fmin((double)(py + 1), y + h) - fmax((double)py, y);
    if (cov_y <= 0.0) continue;
    for (int px = x0; px < x1; px++) {
      double cov_x = fmin((double)(px + 1), x + w) - fmax((double)px, x);
      if (cov_x <= 0.0) continue;
      blend_pixel(cv, px, py, c, alpha * cov_x * cov_y);
    }
  }
}

/* SDF rounded rectangle (r = corner radius) */
static double sdf_rrect(double px, double py, double x, double y, double w, double h, double r) {
  double cx = x + w * 0.5;
  double cy = y + h * 0.5;
  double hx = w * 0.5 - r;
  double hy = h * 0.5 - r;
  if (hx < 0.0) hx = 0.0;
  if (hy < 0.0) hy = 0.0;
  double dx = fabs(px - cx) - hx;
  double dy = fabs(py - cy) - hy;
  double ox = dx > 0.0 ? dx : 0.0;
  double oy = dy > 0.0 ? dy : 0.0;
  double inside = fmin(fmax(dx, dy), 0.0);
  return hypot(ox, oy) + inside - r;
}

static void fill_rrect(Canvas *cv, double x, double y, double w, double h, double r, Color c) {
  int x0 = (int)floor(x - 1.0), y0 = (int)floor(y - 1.0);
  int x1 = (int)ceil(x + w + 1.0), y1 = (int)ceil(y + h + 1.0);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  for (int py = y0; py < y1; py++) {
    for (int px = x0; px < x1; px++) {
      double d = sdf_rrect(px + 0.5, py + 0.5, x, y, w, h, r);
      double cov = clampd(0.5 - d, 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, c, cov);
    }
  }
}

static void stroke_rrect_inside(Canvas *cv, double x, double y, double w, double h,
                                double r, double bw, Color c) {
  int x0 = (int)floor(x - 1.0), y0 = (int)floor(y - 1.0);
  int x1 = (int)ceil(x + w + 1.0), y1 = (int)ceil(y + h + 1.0);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  double ir = fmax(0.0, r - bw);
  for (int py = y0; py < y1; py++) {
    for (int px = x0; px < x1; px++) {
      double d_out = sdf_rrect(px + 0.5, py + 0.5, x, y, w, h, r);
      double d_in = sdf_rrect(px + 0.5, py + 0.5, x + bw, y + bw, w - 2.0 * bw, h - 2.0 * bw, ir);
      double cov = clampd(0.5 - fmax(d_out, -d_in), 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, c, cov);
    }
  }
}

static void fill_circle(Canvas *cv, double cx, double cy, double r, Color c) {
  int x0 = (int)floor(cx - r - 1.0), y0 = (int)floor(cy - r - 1.0);
  int x1 = (int)ceil(cx + r + 1.0), y1 = (int)ceil(cy + r + 1.0);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  for (int py = y0; py < y1; py++) {
    double dy = (py + 0.5) - cy;
    for (int px = x0; px < x1; px++) {
      double dx = (px + 0.5) - cx;
      double d = hypot(dx, dy) - r;
      double cov = clampd(0.5 - d, 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, c, cov);
    }
  }
}

static double dist_segment(double px, double py, double ax, double ay, double bx, double by) {
  double vx = bx - ax, vy = by - ay;
  double wx = px - ax, wy = py - ay;
  double len2 = vx * vx + vy * vy;
  double t = len2 > 1e-12 ? clampd((wx * vx + wy * vy) / len2, 0.0, 1.0) : 0.0;
  return hypot(px - (ax + t * vx), py - (ay + t * vy));
}

static void stroke_segment_round(Canvas *cv, double ax, double ay, double bx, double by,
                                 double width, Color c) {
  double r = width * 0.5;
  int x0 = (int)floor(fmin(ax, bx) - r - 1.0);
  int y0 = (int)floor(fmin(ay, by) - r - 1.0);
  int x1 = (int)ceil(fmax(ax, bx) + r + 1.0);
  int y1 = (int)ceil(fmax(ay, by) + r + 1.0);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  for (int py = y0; py < y1; py++) {
    for (int px = x0; px < x1; px++) {
      double d = dist_segment(px + 0.5, py + 0.5, ax, ay, bx, by) - r;
      double cov = clampd(0.5 - d, 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, c, cov);
    }
  }
}

/* The wordmark's five bands, shaded from one color as Logo.qml does */
static void logo_bands(Color color, Color bands[5]) {
  double hh, ss, ll;
  rgb_to_hsl(color, &hh, &ss, &ll);
  double mid = clampd(ll, 0.45, 0.72);
  double l0 = fmin(0.92, mid + (1.0 - mid) * 0.62);
  double l1 = fmin(0.84, mid + (1.0 - mid) * 0.30);
  double l3 = fmax(0.28, mid * 0.66);
  double l4 = fmax(0.18, mid * 0.38);

  bands[0] = hsl_to_rgb(hh, ss, l0);
  bands[1] = hsl_to_rgb(hh, ss, l1);
  bands[2] = hsl_to_rgb(hh, ss, mid);
  bands[3] = hsl_to_rgb(hh, ss * 0.65, l3);
  bands[4] = hsl_to_rgb(hh, ss * 0.50, l4);
}

/* Which of the five bands a row of the 81x19 grid is in */
static int logo_band(int row) {
  if (row < 5) return 0;
  if (row < 7) return 1;
  if (row < 11) return 2;
  if (row < 14) return 3;
  return 4;
}

/* Draw Omarchy 5-band wordmark matching Logo.qml. Its bars roll down over it, a row a step, coming
 * back in at the top, and roll_level fades between that and the bars at rest. */
static void draw_logo(Canvas *cv, double x, double y, double w, double h, const SplashState *state) {
  Color bands[5];
  logo_bands(state->colors.accent, bands);

  for (int row = 0; row < 19; row++) {
    Color rolled = bands[logo_band((row + ROLL_STEPS - state->roll_step) % ROLL_STEPS)];
    Color col = blend_color(bands[logo_band(row)], rolled, (double)state->roll_level / ROLL_LEVEL_MAX);

    double ry0 = y + h * row / 19.0;
    double ry1 = y + h * (row + 1) / 19.0;

    int c = 0;
    while (c < 81) {
      if (LOGO_GRID[row][c] != '#') { c++; continue; }
      int start = c;
      while (c < 81 && LOGO_GRID[row][c] == '#') c++;
      double rx0 = x + w * start / 81.0;
      double rx1 = x + w * c / 81.0;
      fill_rect(cv, rx0, ry0, rx1 - rx0, ry1 - ry0, col, 1.0);
    }
  }
}

static inline bool picture_is_pixel_art(const SplashPicture *p) {
  return p->width <= PICTURE_PIXEL_MAX_WIDTH && p->height <= PICTURE_PIXEL_MAX_HEIGHT;
}

static inline Color sample_bilinear(const SplashPicture *p, double fx, double fy) {
  if (fx < 0.0) fx = 0.0;
  if (fy < 0.0) fy = 0.0;
  int x0 = (int)fx, y0 = (int)fy;
  int x1 = x0 + 1, y1 = y0 + 1;
  if (x0 >= p->width - 1) { x0 = x1 = p->width - 1; fx = x0; }
  if (y0 >= p->height - 1) { y0 = y1 = p->height - 1; fy = y0; }
  double tx = fx - x0, ty = fy - y0;
  Color c00 = p->pixels[(size_t)y0 * (size_t)p->width + (size_t)x0];
  Color c10 = p->pixels[(size_t)y0 * (size_t)p->width + (size_t)x1];
  Color c01 = p->pixels[(size_t)y1 * (size_t)p->width + (size_t)x0];
  Color c11 = p->pixels[(size_t)y1 * (size_t)p->width + (size_t)x1];
  double w00 = (1.0 - tx) * (1.0 - ty);
  double w10 = tx * (1.0 - ty);
  double w01 = (1.0 - tx) * ty;
  double w11 = tx * ty;
  return (Color){
    .r = (uint8_t)lround(c00.r * w00 + c10.r * w10 + c01.r * w01 + c11.r * w11),
    .g = (uint8_t)lround(c00.g * w00 + c10.g * w10 + c01.g * w01 + c11.g * w11),
    .b = (uint8_t)lround(c00.b * w00 + c10.b * w10 + c01.b * w01 + c11.b * w11),
  };
}

/* Pixel art is drawn in exact integer device-pixel squares; high-res pictures
 * blit 1:1 at native size, box-filter when downscaling, and bilinear-filter
 * when upscaling. */
static void draw_picture(Canvas *cv, const SplashPicture *picture, int frame, double x, double y, double w, double h) {
  SplashPicture shown = *picture;
  const SplashPicture *p = &shown;
  if (shown.pixels) shown.pixels += (size_t)(frame % shown.frames) * (size_t)shown.width * (size_t)shown.height;

  int dx0 = (int)lround(x), dy0 = (int)lround(y);
  int dw = (int)lround(w), dh = (int)lround(h);
  if (dw <= 0 || dh <= 0 || !p->pixels) return;

  int cx0 = dx0 < cv->clip_x0 ? cv->clip_x0 : dx0;
  int cy0 = dy0 < cv->clip_y0 ? cv->clip_y0 : dy0;
  int cx1 = dx0 + dw > cv->clip_x1 ? cv->clip_x1 : dx0 + dw;
  int cy1 = dy0 + dh > cv->clip_y1 ? cv->clip_y1 : dy0 + dh;
  if (cx0 >= cx1 || cy0 >= cy1) return;

  if (dw == p->width && dh == p->height) {
    for (int py = cy0; py < cy1; py++) {
      const Color *src = p->pixels + (size_t)(py - dy0) * (size_t)p->width;
      uint32_t *dst = cv->px + (size_t)py * (size_t)cv->stride;
      for (int px = cx0; px < cx1; px++) {
        dst[px] = pack_xrgb(src[px - dx0]);
      }
    }
    return;
  }

  if (picture_is_pixel_art(p)) {
    for (int py = cy0; py < cy1; py++) {
      int sy = (int)(((int64_t)(py - dy0) * p->height) / dh);
      const Color *src = p->pixels + (size_t)sy * (size_t)p->width;
      uint32_t *dst = cv->px + (size_t)py * (size_t)cv->stride;
      for (int px = cx0; px < cx1; px++) {
        int sx = (int)(((int64_t)(px - dx0) * p->width) / dw);
        dst[px] = pack_xrgb(src[sx]);
      }
    }
    return;
  }

  if (dw <= p->width && dh <= p->height) {
    double scale_x = (double)p->width / (double)dw;
    double scale_y = (double)p->height / (double)dh;
    double inv_area = 1.0 / (scale_x * scale_y);
    for (int py = cy0; py < cy1; py++) {
      double fy0 = (double)(py - dy0) * scale_y;
      double fy1 = fy0 + scale_y;
      int sy0 = (int)floor(fy0);
      int sy1 = (int)ceil(fy1);
      if (sy0 < 0) sy0 = 0;
      if (sy1 > p->height) sy1 = p->height;
      uint32_t *dst = cv->px + (size_t)py * (size_t)cv->stride;
      for (int px = cx0; px < cx1; px++) {
        double fx0 = (double)(px - dx0) * scale_x;
        double fx1 = fx0 + scale_x;
        int sx0 = (int)floor(fx0);
        int sx1 = (int)ceil(fx1);
        if (sx0 < 0) sx0 = 0;
        if (sx1 > p->width) sx1 = p->width;
        double rr = 0.0, gg = 0.0, bb = 0.0;
        for (int sy = sy0; sy < sy1; sy++) {
          double wy = fmin(fy1, (double)(sy + 1)) - fmax(fy0, (double)sy);
          const Color *src = p->pixels + (size_t)sy * (size_t)p->width;
          for (int sx = sx0; sx < sx1; sx++) {
            double wx = fmin(fx1, (double)(sx + 1)) - fmax(fx0, (double)sx);
            double wt = wx * wy;
            rr += src[sx].r * wt;
            gg += src[sx].g * wt;
            bb += src[sx].b * wt;
          }
        }
        Color c = {
          .r = (uint8_t)lround(clampd(rr * inv_area, 0.0, 255.0)),
          .g = (uint8_t)lround(clampd(gg * inv_area, 0.0, 255.0)),
          .b = (uint8_t)lround(clampd(bb * inv_area, 0.0, 255.0)),
        };
        dst[px] = pack_xrgb(c);
      }
    }
    return;
  }

  double scale_x = (double)p->width / (double)dw;
  double scale_y = (double)p->height / (double)dh;
  for (int py = cy0; py < cy1; py++) {
    double fy = ((double)(py - dy0) + 0.5) * scale_y - 0.5;
    uint32_t *dst = cv->px + (size_t)py * (size_t)cv->stride;
    for (int px = cx0; px < cx1; px++) {
      double fx = ((double)(px - dx0) + 0.5) * scale_x - 0.5;
      dst[px] = pack_xrgb(sample_bilinear(p, fx, fy));
    }
  }
}

/* Padlock on 84x96 grid matching Lock.qml */
static void draw_lock(Canvas *cv, double x, double y, double height, Color color, Color cutout) {
  double u = height / 96.0;
  double w = 84.0 * u;

  /* Shackle: legs x=20 & x=64 from y=28..46, top semicircle center (42,28) r=22, stroke=12 */
  double cx = x + 42.0 * u;
  double cy = y + 28.0 * u;
  double rad = 22.0 * u;
  double half_sw = 6.0 * u;
  int x0 = (int)floor(x + 12.0 * u), y0 = (int)floor(y);
  int x1 = (int)ceil(x + 72.0 * u), y1 = (int)ceil(y + 48.0 * u);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;
  for (int py = y0; py < y1; py++) {
    double sy = py + 0.5;
    for (int px = x0; px < x1; px++) {
      double sx = px + 0.5;
      double d = 1e9;
      if (sy <= cy) {
        d = fabs(hypot(sx - cx, sy - cy) - rad) - half_sw;
      } else if (sy <= y + 46.0 * u) {
        double dl = fabs(sx - (x + 20.0 * u)) - half_sw;
        double dr = fabs(sx - (x + 64.0 * u)) - half_sw;
        d = fmin(dl, dr);
      }
      double cov = clampd(0.5 - d, 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, color, cov);
    }
  }

  /* Body */
  fill_rrect(cv, x, y + 40.0 * u, w, 56.0 * u, 12.0 * u, color);
  /* Keyhole cutout */
  fill_rrect(cv, x + 38.0 * u, y + 58.0 * u, 8.0 * u, 22.0 * u, 4.0 * u, cutout);
}

/* Distance to quadratic Bezier via polyline approximation (24 segments) */
static double dist_quad_bezier(double px, double py,
                               double x0, double y0, double cx, double cy, double x1, double y1) {
  const int N = 24;
  double best = 1e9;
  double ax = x0, ay = y0;
  for (int i = 1; i <= N; i++) {
    double t = (double)i / N;
    double it = 1.0 - t;
    double bx = it * it * x0 + 2.0 * it * t * cx + t * t * x1;
    double by = it * it * y0 + 2.0 * it * t * cy + t * t * y1;
    double d = dist_segment(px, py, ax, ay, bx, by);
    if (d < best) best = d;
    ax = bx;
    ay = by;
  }
  return best;
}

/* Eye icon on 96x64 grid matching Eye.qml */
static void draw_eye(Canvas *cv, double x, double y, double height,
                     Color color, Color cutout, bool crossed) {
  double u = height / 64.0;
  double w = 96.0 * u;
  double half_sw = 4.0 * u;

  int bx0 = (int)floor(x - 2.0), by0 = (int)floor(y - 2.0);
  int bx1 = (int)ceil(x + w + 2.0), by1 = (int)ceil(y + height + 2.0);
  if (bx0 < cv->clip_x0) bx0 = cv->clip_x0;
  if (by0 < cv->clip_y0) by0 = cv->clip_y0;
  if (bx1 > cv->clip_x1) bx1 = cv->clip_x1;
  if (by1 > cv->clip_y1) by1 = cv->clip_y1;

  double p0x = x + 4.0 * u, p0y = y + 32.0 * u;
  double p1x = x + 92.0 * u, p1y = y + 32.0 * u;
  double ctop_x = x + 48.0 * u, ctop_y = y - 14.0 * u;
  double cbot_x = x + 48.0 * u, cbot_y = y + 78.0 * u;

  for (int py = by0; py < by1; py++) {
    for (int px = bx0; px < bx1; px++) {
      double d1 = dist_quad_bezier(px + 0.5, py + 0.5, p0x, p0y, ctop_x, ctop_y, p1x, p1y);
      double d2 = dist_quad_bezier(px + 0.5, py + 0.5, p0x, p0y, cbot_x, cbot_y, p1x, p1y);
      double d = fmin(d1, d2) - half_sw;
      double cov = clampd(0.5 - d, 0.0, 1.0);
      if (cov > 0.0) blend_pixel(cv, px, py, color, cov);
    }
  }

  /* Pupil */
  fill_circle(cv, x + 48.0 * u, y + 32.0 * u, 13.0 * u, color);

  if (crossed) {
    stroke_segment_round(cv, x + 16.0 * u, y + 60.0 * u, x + 80.0 * u, y + 4.0 * u, 20.0 * u, cutout);
    stroke_segment_round(cv, x + 16.0 * u, y + 60.0 * u, x + 80.0 * u, y + 4.0 * u, 8.0 * u, color);
  }
}

/* Keyboard icon on 20x14 grid matching Keyboard.qml */
static void draw_keyboard(Canvas *cv, double x, double y, double height, Color color) {
  double u = height / 14.0;
  double w = 20.0 * u;
  stroke_rrect_inside(cv, x, y, w, height, 2.0 * u, 2.0 * u, color);
  for (int idx = 0; idx < 10; idx++) {
    double kx = x + (3.0 + (idx % 5) * 3.0) * u;
    double ky = y + (3.0 + (idx / 5) * 3.0) * u;
    fill_rect(cv, kx, ky, 2.0 * u, 2.0 * u, color, 1.0);
  }
  fill_rect(cv, x + 6.0 * u, y + 9.0 * u, 8.0 * u, 2.0 * u, color, 1.0);
}

/* Simple crisp arrow cursor */
static void draw_cursor_arrow(Canvas *cv, double x, double y, int scale) {
  static const double pts[7][2] = {
    { 0, 0 }, { 0, 17 }, { 4.2, 13.0 }, { 7.5, 19.5 }, { 10.2, 18.2 }, { 7.0, 11.8 }, { 12.2, 11.8 }
  };
  double s = (double)scale;
  double poly[7][2];
  double minx = 1e9, miny = 1e9, maxx = -1e9, maxy = -1e9;
  for (int i = 0; i < 7; i++) {
    poly[i][0] = x + pts[i][0] * s;
    poly[i][1] = y + pts[i][1] * s;
    if (poly[i][0] < minx) minx = poly[i][0];
    if (poly[i][1] < miny) miny = poly[i][1];
    if (poly[i][0] > maxx) maxx = poly[i][0];
    if (poly[i][1] > maxy) maxy = poly[i][1];
  }
  Color outline = { 0x10, 0x10, 0x16 };
  Color white = { 0xf5, 0xf5, 0xfa };
  int x0 = (int)floor(minx - 2.0 * s), y0 = (int)floor(miny - 2.0 * s);
  int x1 = (int)ceil(maxx + 2.0 * s), y1 = (int)ceil(maxy + 2.0 * s);
  if (x0 < cv->clip_x0) x0 = cv->clip_x0;
  if (y0 < cv->clip_y0) y0 = cv->clip_y0;
  if (x1 > cv->clip_x1) x1 = cv->clip_x1;
  if (y1 > cv->clip_y1) y1 = cv->clip_y1;

  for (int py = y0; py < y1; py++) {
    double sy = py + 0.5;
    for (int px = x0; px < x1; px++) {
      double sx = px + 0.5;
      bool inside = false;
      double edge_d = 1e9;
      for (int i = 0, j = 6; i < 7; j = i++) {
        double xi = poly[i][0], yi = poly[i][1];
        double xj = poly[j][0], yj = poly[j][1];
        if ((yi > sy) != (yj > sy) && sx < (xj - xi) * (sy - yi) / (yj - yi) + xi) {
          inside = !inside;
        }
        double d = dist_segment(sx, sy, xi, yi, xj, yj);
        if (d < edge_d) edge_d = d;
      }
      double sd = inside ? -edge_d : edge_d;
      double out_cov = clampd(0.5 - (sd - 1.1 * s), 0.0, 1.0);
      if (out_cov > 0.0) blend_pixel(cv, px, py, outline, out_cov);
      double in_cov = clampd(0.5 - sd, 0.0, 1.0);
      if (in_cov > 0.0) blend_pixel(cv, px, py, white, in_cov);
    }
  }
}

/* UTF-8 decoder */
static uint32_t utf8_next(const char **p) {
  const unsigned char *s = (const unsigned char *)*p;
  if (!*s) return 0;
  uint32_t cp;
  if (s[0] < 0x80) {
    cp = s[0];
    *p += 1;
  } else if ((s[0] & 0xe0) == 0xc0 && s[1]) {
    cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
    *p += 2;
  } else if ((s[0] & 0xf0) == 0xe0 && s[1] && s[2]) {
    cp = ((uint32_t)(s[0] & 0x0f) << 12) | ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
    *p += 3;
  } else if ((s[0] & 0xf8) == 0xf0 && s[1] && s[2] && s[3]) {
    cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3f) << 12) |
         ((uint32_t)(s[2] & 0x3f) << 6) | (s[3] & 0x3f);
    *p += 4;
  } else {
    cp = 0xfffd;
    *p += 1;
  }
  return cp;
}

static size_t utf8_count(const char *s) {
  size_t n = 0;
  while (*s) {
    utf8_next(&s);
    n++;
  }
  return n;
}

static double measure_text_px(Renderer *r, const char *text, int px_size) {
  if (!r || !r->has_font || !text || !*text) return 0.0;
  FT_Set_Pixel_Sizes(r->face, 0, (FT_UInt)px_size);
  double pen = 0.0;
  const char *p = text;
  while (*p) {
    uint32_t cp = utf8_next(&p);
    if (FT_Load_Char(r->face, cp, FT_LOAD_DEFAULT) == 0) {
      pen += r->face->glyph->advance.x / 64.0;
    }
  }
  return pen;
}

static void draw_text_px(Renderer *r, Canvas *cv, const char *text, int px_size,
                         double x, double cy, Color color) {
  if (!r || !r->has_font || !text || !*text) return;
  FT_Set_Pixel_Sizes(r->face, 0, (FT_UInt)px_size);
  /* Vertically center cap height on cy */
  double asc = r->face->size->metrics.ascender / 64.0;
  double desc = r->face->size->metrics.descender / 64.0;
  double baseline = cy + (asc + desc) * 0.5 - desc * 0.15;
  double pen_x = x;

  const char *p = text;
  while (*p) {
    uint32_t cp = utf8_next(&p);
    if (FT_Load_Char(r->face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) continue;
    FT_GlyphSlot g = r->face->glyph;
    FT_Bitmap *bm = &g->bitmap;
    int gx = (int)lround(pen_x) + g->bitmap_left;
    int gy = (int)lround(baseline) - g->bitmap_top;
    for (unsigned int row = 0; row < bm->rows; row++) {
      int py = gy + (int)row;
      if (py < cv->clip_y0 || py >= cv->clip_y1) continue;
      for (unsigned int col = 0; col < bm->width; col++) {
        int px = gx + (int)col;
        if (px < cv->clip_x0 || px >= cv->clip_x1) continue;
        uint8_t v = bm->buffer[row * (unsigned int)bm->pitch + col];
        if (v > 0) blend_pixel(cv, px, py, color, v / 255.0);
      }
    }
    pen_x += g->advance.x / 64.0;
  }
}

Renderer *renderer_create(const char *font_path) {
  Renderer *r = calloc(1, sizeof(*r));
  if (!r) return NULL;
  if (FT_Init_FreeType(&r->ft) == 0) {
    if (font_path && FT_New_Face(r->ft, font_path, 0, &r->face) == 0) {
      r->has_font = true;
    }
  }
  return r;
}

/* Adds a decoded frame, which has to be of the size of those before it */
static bool add_frame(SplashPicture *p, int width, int height, Color *pixels) {
  size_t count = (size_t)width * (size_t)height;
  bool fits = p->frames == 0 || (p->width == width && p->height == height);
  fits = fits && p->frames < PICTURE_MAX_FRAMES && (size_t)(p->frames + 1) * count <= PICTURE_MAX_PIXELS;
  Color *all = fits ? realloc(p->pixels, (size_t)(p->frames + 1) * count * sizeof(Color)) : NULL;
  if (all) {
    memcpy(all + (size_t)p->frames * count, pixels, count * sizeof(Color));
    p->width = width;
    p->height = height;
    p->pixels = all;
    p->frames++;
  }
  free(pixels);
  return all != NULL;
}

/* Both decode one frame at the start of buf: the bytes it takes, or 0 for anything off */
static size_t decode_qoi_frame(const uint8_t *buf, size_t len, SplashPicture *out) {
  static const uint8_t trailer[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
  if (len < 14 + 8) return 0;
  if (buf[0] != 'q' || buf[1] != 'o' || buf[2] != 'i' || buf[3] != 'f') return 0;
  uint32_t w = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) | ((uint32_t)buf[6] << 8) | buf[7];
  uint32_t h = ((uint32_t)buf[8] << 24) | ((uint32_t)buf[9] << 16) | ((uint32_t)buf[10] << 8) | buf[11];
  uint8_t channels = buf[12], colorspace = buf[13];
  if (w == 0 || w > PICTURE_MAX_WIDTH || h == 0 || h > PICTURE_MAX_HEIGHT) return 0;
  if (channels != 3 || colorspace > 1) return 0;

  size_t count = (size_t)w * (size_t)h;
  Color *pixels = malloc(count * sizeof(Color));
  if (!pixels) return 0;

  uint8_t index[64][4];
  memset(index, 0, sizeof(index));
  uint8_t r = 0, g = 0, b = 0, a = 255;
  size_t pos = 14, end = len - 8, px = 0;

  while (px < count) {
    if (pos >= end) { free(pixels); return 0; }
    uint8_t b1 = buf[pos++];
    if (b1 == 0xfe) {
      if (end - pos < 3) { free(pixels); return 0; }
      r = buf[pos++];
      g = buf[pos++];
      b = buf[pos++];
    } else if (b1 == 0xff) {
      free(pixels);
      return 0;
    } else if ((b1 & 0xc0) == 0x00) {
      r = index[b1][0];
      g = index[b1][1];
      b = index[b1][2];
      a = index[b1][3];
    } else if ((b1 & 0xc0) == 0x40) {
      r = (uint8_t)(r + ((b1 >> 4) & 3) - 2);
      g = (uint8_t)(g + ((b1 >> 2) & 3) - 2);
      b = (uint8_t)(b + (b1 & 3) - 2);
    } else if ((b1 & 0xc0) == 0x80) {
      if (pos >= end) { free(pixels); return 0; }
      uint8_t b2 = buf[pos++];
      int vg = (int)(b1 & 0x3f) - 32;
      r = (uint8_t)(r + vg - 8 + ((b2 >> 4) & 0x0f));
      g = (uint8_t)(g + vg);
      b = (uint8_t)(b + vg - 8 + (b2 & 0x0f));
    } else {
      size_t run = (size_t)(b1 & 0x3f) + 1;
      if (run > count - px) { free(pixels); return 0; }
      Color cur = { r, g, b };
      for (size_t i = 0; i < run; i++) pixels[px++] = cur;
      continue;
    }

    unsigned int hash = ((unsigned int)r * 3 + (unsigned int)g * 5 + (unsigned int)b * 7 + (unsigned int)a * 11) & 63;
    index[hash][0] = r;
    index[hash][1] = g;
    index[hash][2] = b;
    index[hash][3] = a;
    pixels[px++] = (Color){ r, g, b };
  }

  if (memcmp(buf + pos, trailer, 8) != 0) {
    free(pixels);
    return 0;
  }
  return add_frame(out, (int)w, (int)h, pixels) ? pos + 8 : 0;
}

static size_t decode_grid_frame(const uint8_t *buf, size_t len, SplashPicture *out) {
  size_t header = 4 + PICTURE_COLORS * 3;
  if (len <= header) return 0;
  int w = ((int)buf[0] << 8) | buf[1];
  int h = ((int)buf[2] << 8) | buf[3];
  if (w <= 0 || w > PICTURE_PIXEL_MAX_WIDTH || h <= 0 || h > PICTURE_PIXEL_MAX_HEIGHT) return 0;
  size_t count = (size_t)w * (size_t)h;
  if (len < header + count) return 0;

  const uint8_t *pal = buf + 4;
  const uint8_t *idx = buf + header;
  for (size_t i = 0; i < count; i++) {
    if (idx[i] >= PICTURE_COLORS) return 0;
  }

  Color *pixels = malloc(count * sizeof(Color));
  if (!pixels) return 0;
  for (size_t i = 0; i < count; i++) {
    const uint8_t *c = pal + (size_t)idx[i] * 3;
    pixels[i] = (Color){ c[0], c[1], c[2] };
  }
  return add_frame(out, w, h, pixels) ? header + count : 0;
}

static void drop_picture(SplashPicture *p) {
  free(p->pixels);
  *p = (SplashPicture){ 0 };
}

void renderer_load_picture(Renderer *r, const char *path) {
  SplashPicture *p = &r->picture;
  drop_picture(p);
  FILE *f = path ? fopen(path, "rb") : NULL;
  if (!f) return;

  uint8_t *buf = malloc(PICTURE_MAX_BYTES + 1);
  if (!buf) { fclose(f); return; }
  size_t len = fread(buf, 1, PICTURE_MAX_BYTES + 1, f);
  bool read_ok = !ferror(f) && len <= PICTURE_MAX_BYTES;
  fclose(f);

  size_t pos = 0;
  while (read_ok && pos < len) {
    bool qoi = len - pos >= 4 && memcmp(buf + pos, "qoif", 4) == 0;
    size_t taken = qoi ? decode_qoi_frame(buf + pos, len - pos, p) : decode_grid_frame(buf + pos, len - pos, p);
    if (taken == 0) {
      drop_picture(p);
      break;
    }
    pos += taken;
  }
  free(buf);
}

void renderer_destroy(Renderer *r) {
  if (!r) return;
  free(r->picture.pixels);
  if (r->has_font) FT_Done_Face(r->face);
  if (r->ft) FT_Done_FreeType(r->ft);
  free(r);
}

/* Where the scene's parts are on one output, in logical pixels */
typedef struct {
  double s, lw, lh;
  double logo_x, logo_y, logo_w, logo_h;
  bool picture;
  double field_x, field_y, field_w, field_h;
  /* layout switcher row, shown with more than one layout */
  int label_px;
  double label_w, row_x, row_y, row_w, row_h;
  /* message line, centered on message_y */
  int message_px;
  double message_y;
} Layout;

static Layout scene_layout(Renderer *r, int width, int height, int scale, const SplashState *state) {
  Layout L;
  L.s = (double)scale;
  L.lw = width / L.s;
  L.lh = height / L.s;

  /* Cap the logo at half the output width and align its grid to device pixels
   * so fractional cell edges do not leave seams. */
  int logo_cell = (int)floor(fmin(810.0 * L.s, width / 2.0) / 81.0);
  if (logo_cell < 1) logo_cell = 1;
  L.logo_w = 81.0 * logo_cell / L.s;
  L.logo_h = 19.0 * logo_cell / L.s;
  L.logo_x = floor((width - 81.0 * logo_cell) / 2.0) / L.s;
  L.logo_y = floor((height - 19.0 * logo_cell) / 2.0) / L.s;

  const SplashPicture *p = &r->picture;
  L.picture = false;
  if (p->width > 0) {
    double avail_w = fmin(960.0, L.lw - 80.0);
    double avail_h = fmin(600.0, L.lh - 272.0);
    int pw = 0, ph = 0;
    if (picture_is_pixel_art(p)) {
      /* The largest whole step that leaves the field and the message room, or
       * the wordmark on a display too small for any */
      int step = (int)(fmin(avail_w / p->width, avail_h / p->height) * L.s + 1e-6);
      if (step > 0) {
        pw = p->width * step;
        ph = p->height * step;
      }
    } else if (avail_w > 0.0 && avail_h > 0.0) {
      /* High-res picture: fit smoothly into the 960x600 logical box without
       * upscaling beyond 1x logical pixels */
      double fit = fmin(1.0, fmin(avail_w / p->width, avail_h / p->height));
      pw = (int)floor(p->width * fit * L.s + 1e-6);
      ph = (int)floor(p->height * fit * L.s + 1e-6);
      if (pw < 1) pw = 1;
      if (ph < 1) ph = 1;
    }
    L.picture = pw > 0 && ph > 0;
    if (L.picture) {
      L.logo_w = pw / L.s;
      L.logo_h = ph / L.s;
      L.logo_x = floor((width - pw) * 0.5) / L.s;
      L.logo_y = floor((height - ph) * 0.5) / L.s;
    }
  }

  /* Password field coordinates (shared with the message) */
  L.field_w = 286.0;
  L.field_h = 48.0;
  L.field_x = (L.lw - L.field_w) * 0.5;
  L.field_y = L.logo_y + L.logo_h + 40.0;

  L.label_px = (int)lround(16.0 * L.s);
  L.label_w = state->layout_count > 1
    ? measure_text_px(r, state->layout_labels[state->layout_index], L.label_px) / L.s
    : 0.0;
  L.row_w = L.label_w + 10.0 + 20.0;
  L.row_h = 18.0;
  L.row_x = L.lw - 32.0 - L.row_w;
  L.row_y = L.lh - 32.0 - L.row_h;

  L.message_px = (int)lround(16.0 * L.s);
  L.message_y = L.field_y + L.field_h + 24.0 + 8.0;
  return L;
}

void renderer_draw(Renderer *r, uint32_t *pixels, int width, int height,
                   int stride_px, int scale, const SplashState *state, const Box *clip,
                   bool draw_cursor, Rect *out_eye_rect, Rect *out_layout_rect) {
  if (scale < 1) scale = 1;
  Box all = { 0, 0, width, height };
  if (!clip) clip = &all;
  Canvas cv = {
    .px = pixels,
    .w = width,
    .h = height,
    .stride = stride_px,
    .clip_x0 = clip->x0, .clip_y0 = clip->y0, .clip_x1 = clip->x1, .clip_y1 = clip->y1,
  };

  /* Clear to background */
  uint32_t bg_packed = pack_xrgb(state->colors.background);
  for (int y = clip->y0; y < clip->y1; y++) {
    uint32_t *row = pixels + y * stride_px;
    for (int x = clip->x0; x < clip->x1; x++) row[x] = bg_packed;
  }

  Layout L = scene_layout(r, width, height, scale, state);
  double s = L.s;
  double lw = L.lw;
  double field_x = L.field_x, field_y = L.field_y, field_w = L.field_w, field_h = L.field_h;

  /* Logo */
  if (L.picture) draw_picture(&cv, &r->picture, state->picture_frame, L.logo_x * s, L.logo_y * s, L.logo_w * s, L.logo_h * s);
  else draw_logo(&cv, L.logo_x * s, L.logo_y * s, L.logo_w * s, L.logo_h * s, state);

  if (out_eye_rect) *out_eye_rect = (Rect){ 0, 0, 0, 0 };
  if (out_layout_rect) *out_layout_rect = (Rect){ 0, 0, 0, 0 };

  if (state->phase == PHASE_PASSWORD) {
    Color field_col = state->password_failed ? state->colors.error : state->colors.foreground;
    Color field_bg = blend_color(state->colors.background, (Color){ 0, 0, 0 }, 0.05);

    /* Lock icon */
    double lock_h = field_h * 0.8;
    double lock_w = lock_h * 84.0 / 96.0;
    double lock_x = field_x - 15.0 - lock_w;
    double lock_y = field_y + (field_h - lock_h) * 0.5;
    draw_lock(&cv, lock_x * s, lock_y * s, lock_h * s, field_col, state->colors.background);

    /* Field fill + 2px border */
    fill_rect(&cv, field_x * s, field_y * s, field_w * s, field_h * s, field_bg, 1.0);
    stroke_rrect_inside(&cv, field_x * s, field_y * s, field_w * s, field_h * s, 0.0, 2.0 * s, field_col);

    /* Eye icon */
    double eye_h = 14.0;
    double eye_w = eye_h * 96.0 / 64.0;
    double eye_x = field_x + field_w - 16.0 - eye_w;
    double eye_y = field_y + (field_h - eye_h) * 0.5;
    draw_eye(&cv, eye_x * s, eye_y * s, eye_h * s, field_col, field_bg, !state->password_revealed);
    if (out_eye_rect) {
      *out_eye_rect = (Rect){ eye_x - 8.0, eye_y - 8.0, eye_w + 16.0, eye_h + 16.0 };
    }

    double content_end = field_w - 16.0 - eye_w - 8.0;
    if (state->password_revealed) {
      int clip_x0 = (int)floor((field_x + 18.0) * s);
      int clip_x1 = (int)ceil((field_x + content_end) * s);
      int clip_y0 = (int)floor((field_y + 2.0) * s);
      int clip_y1 = (int)ceil((field_y + field_h - 2.0) * s);
      Canvas tcv = cv;
      if (clip_x0 > tcv.clip_x0) tcv.clip_x0 = clip_x0;
      if (clip_x1 < tcv.clip_x1) tcv.clip_x1 = clip_x1;
      if (clip_y0 > tcv.clip_y0) tcv.clip_y0 = clip_y0;
      if (clip_y1 < tcv.clip_y1) tcv.clip_y1 = clip_y1;

      int font_px = (int)lround(20.0 * s);
      double tw = measure_text_px(r, state->password, font_px);
      double box_w = (content_end - 18.0) * s;
      double tx = (field_x + 18.0) * s + fmin(0.0, box_w - tw);
      draw_text_px(r, &tcv, state->password, font_px, tx, (field_y + field_h * 0.5) * s,
                   state->colors.foreground);
    } else {
      int max_dots = (int)floor((content_end - 27.0) / 12.0) + 1;
      if (max_dots < 0) max_dots = 0;
      int n = (int)utf8_count(state->password);
      if (n > max_dots) n = max_dots;
      for (int i = 0; i < n; i++) {
        double cx = (field_x + 20.0 + i * 12.0 + 3.5) * s;
        double cy = (field_y + field_h * 0.5) * s;
        fill_circle(&cv, cx, cy, 3.5 * s, state->colors.foreground);
      }
    }

    /* Bottom-right layout switcher */
    if (state->layout_count > 1) {
      Color tint = state->colors.foreground;
      if (state->layout_flash_start_ms > 0 && state->now_ms >= state->layout_flash_start_ms) {
        double elapsed = (double)(state->now_ms - state->layout_flash_start_ms);
        if (elapsed < 450.0) {
          double t = elapsed / 450.0;
          double eased = 1.0 - (1.0 - t) * (1.0 - t); /* OutQuad */
          tint = blend_color(state->colors.accent, state->colors.foreground, eased);
        }
      }
      const char *label = state->layout_labels[state->layout_index];
      double kb_h = 14.0;
      double rx = L.row_x, ry = L.row_y, row_w = L.row_w, row_h = L.row_h;

      draw_text_px(r, &cv, label, L.label_px, rx * s, (ry + row_h * 0.5) * s, tint);
      draw_keyboard(&cv, (rx + L.label_w + 10.0) * s, (ry + (row_h - kb_h) * 0.5) * s, kb_h * s, tint);
      if (out_layout_rect) {
        *out_layout_rect = (Rect){ rx - 8.0, ry - 8.0, row_w + 16.0, row_h + 16.0 };
      }
    }
  }

  /* Boot hook message under field/logo */
  if (state->message[0]) {
    int font_px = L.message_px;
    double max_w = (lw - 80.0) * s;
    char buf[MAX_MESSAGE_BYTES];
    snprintf(buf, sizeof(buf), "%s", state->message);
    double tw = measure_text_px(r, buf, font_px);
    if (tw > max_w && max_w > 40.0) {
      size_t len = strlen(buf);
      while (len > 3) {
        len--;
        while (len > 0 && ((unsigned char)buf[len] & 0xc0) == 0x80) len--;
        buf[len] = '\0';
        char tmp[MAX_MESSAGE_BYTES];
        snprintf(tmp, sizeof(tmp), "%s...", buf);
        if (measure_text_px(r, tmp, font_px) <= max_w) {
          snprintf(buf, sizeof(buf), "%s", tmp);
          tw = measure_text_px(r, buf, font_px);
          break;
        }
      }
    }
    double mx = (width - tw) * 0.5;
    double my = L.message_y * s;
    draw_text_px(r, &cv, buf, font_px, mx, my, state->colors.foreground);
  }

  /* Pointer cursor */
  if (draw_cursor && state->pointer_visible && state->phase == PHASE_PASSWORD) {
    draw_cursor_arrow(&cv, state->pointer_x * s, state->pointer_y * s, scale);
  }
}

/* A logical rectangle in device pixels, grown by what anti-aliasing reaches */
static Box device_box(const Layout *L, int width, int height, double x, double y, double w, double h) {
  Box b = {
    (int)floor(x * L->s) - 2, (int)floor(y * L->s) - 2,
    (int)ceil((x + w) * L->s) + 2, (int)ceil((y + h) * L->s) + 2,
  };
  if (b.x0 < 0) b.x0 = 0;
  if (b.y0 < 0) b.y0 = 0;
  if (b.x1 > width) b.x1 = width;
  if (b.y1 > height) b.y1 = height;
  return b;
}

static Box logo_box(const Layout *L, int width, int height) {
  return device_box(L, width, height, L->logo_x, L->logo_y, L->logo_w, L->logo_h);
}

/* The lock, the field and what's in it */
static Box field_box(const Layout *L, int width, int height) {
  double lock_w = L->field_h * 0.8 * 84.0 / 96.0;
  double x = L->field_x - 15.0 - lock_w;
  return device_box(L, width, height, x, L->field_y, L->field_x + L->field_w - x, L->field_h);
}

static Box row_box(const Layout *L, int width, int height) {
  return device_box(L, width, height, L->row_x - 8.0, L->row_y - 8.0, L->row_w + 16.0, L->row_h + 16.0);
}

/* The whole width: a message is centered and ellipsized to fit */
static Box message_box(const Layout *L, int width, int height) {
  Box b = device_box(L, width, height, 0, L->message_y - 16.0, L->lw, 32.0);
  b.x0 = 0;
  b.x1 = width;
  return b;
}

/* The arrow (draw_cursor_arrow), its outline and its anti-aliasing */
static Box cursor_box(const Layout *L, int width, int height, const SplashState *state) {
  return device_box(L, width, height, state->pointer_x - 4.0, state->pointer_y - 4.0, 12.2 + 8.0, 19.5 + 8.0);
}

static bool cursor_shown(const SplashState *state, bool draw_cursor) {
  return draw_cursor && state->pointer_visible && state->phase == PHASE_PASSWORD;
}

int renderer_damage(Renderer *r, int width, int height, int scale, bool draw_cursor,
                    const SplashState *before, const SplashState *after, Box out[RENDERER_MAX_DAMAGE]) {
  if (scale < 1) scale = 1;
  int n = 0;

  if (memcmp(&before->colors, &after->colors, sizeof(after->colors)) != 0) {
    out[n++] = (Box){ 0, 0, width, height };
    return n;
  }

  Layout Lb = scene_layout(r, width, height, scale, before);
  Layout La = scene_layout(r, width, height, scale, after);
  bool field_before = before->phase == PHASE_PASSWORD;
  bool field_after = after->phase == PHASE_PASSWORD;

  int frames = r->picture.frames;
  if (La.picture ? before->picture_frame % frames != after->picture_frame % frames
                 : before->roll_level != after->roll_level ||
                   (after->roll_level > 0 && before->roll_step != after->roll_step)) {
    out[n++] = logo_box(&La, width, height);
  }

  if (field_before != field_after ||
      (field_after && (before->password_failed != after->password_failed ||
                       before->password_revealed != after->password_revealed ||
                       before->password_serial != after->password_serial))) {
    out[n++] = field_box(&La, width, height);
  }

  /* The layout switcher, which changes with the layout and while it flashes */
  bool row_before = field_before && before->layout_count > 1;
  bool row_after = field_after && after->layout_count > 1;
  if ((row_before || row_after) &&
      (row_before != row_after || before->layout_index != after->layout_index ||
       before->layout_flash_start_ms != 0 || after->layout_flash_start_ms != 0)) {
    if (row_before) out[n++] = row_box(&Lb, width, height);
    if (row_after) out[n++] = row_box(&La, width, height);
  }

  if (strcmp(before->message, after->message) != 0) {
    out[n++] = message_box(&La, width, height);
  }

  bool cursor_before = cursor_shown(before, draw_cursor);
  bool cursor_after = cursor_shown(after, draw_cursor);
  if (cursor_before != cursor_after ||
      (cursor_after && (before->pointer_x != after->pointer_x || before->pointer_y != after->pointer_y))) {
    if (cursor_before) out[n++] = cursor_box(&Lb, width, height, before);
    if (cursor_after) out[n++] = cursor_box(&La, width, height, after);
  }

  return n;
}

bool renderer_write_ppm(const char *path, const uint32_t *pixels, int width, int height) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  bool ok = fprintf(f, "P6\n%d %d\n255\n", width, height) > 0;
  uint8_t *row = ok ? malloc((size_t)width * 3) : NULL;
  if (!row) {
    fclose(f);
    return false;
  }
  size_t row_bytes = (size_t)width * 3;
  for (int y = 0; y < height && ok; y++) {
    for (int x = 0; x < width; x++) {
      uint32_t p = pixels[y * width + x];
      row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xff);
      row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xff);
      row[x * 3 + 2] = (uint8_t)(p & 0xff);
    }
    if (fwrite(row, 1, row_bytes, f) != row_bytes) {
      ok = false;
    }
  }
  free(row);
  if (ferror(f)) ok = false;
  if (fclose(f) != 0) ok = false;
  return ok;
}
