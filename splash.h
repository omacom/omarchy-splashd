#ifndef OMARCHY_SPLASH_H
#define OMARCHY_SPLASH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPLASH_RUN_DIR "/run/omarchy-splash"
#define SPLASH_ADOPT_PATH "/run/omarchy-splash-hold/adopt"
#define SPLASH_FONT_PATH "/usr/share/fonts/noto/NotoSansMono-Regular.ttf"
#define SPLASH_ANSWER_BIN "/usr/lib/omarchy-splash/answer"
#define SPLASH_POWER_BIN "/usr/lib/omarchy-splash/power-button"

#define MAX_LAYOUTS 8
#define MAX_PASSWORD_BYTES 1024
#define MAX_MESSAGE_BYTES 512

/* The wordmark's bars roll down its 19 rows, one a step */
#define ROLL_STEPS 19
#define ROLL_STEP_MS 70
#define ROLL_LEVEL_MAX 256

typedef enum {
  PHASE_SPLASH = 0,
  PHASE_PASSWORD = 1,
  PHASE_PROGRESS = 2,
} SplashPhase;

typedef struct {
  uint8_t r, g, b;
} Color;

typedef struct {
  Color background;
  Color foreground;
  Color accent;
  Color error;
} SplashColors;

/* A theme's picture in the wordmark's place: either a 16-color pixel-art grid
 * (up to 320x200, enlarged in whole steps) or an RGB QOI image (up to 1920x1200,
 * smoothly scaled into the 960x600 logical box). More of the same kind and size
 * right after it are its next frames, played where the wordmark's bars roll. */
#define PICTURE_PIXEL_MAX_WIDTH 320
#define PICTURE_PIXEL_MAX_HEIGHT 200
#define PICTURE_COLORS 16
#define PICTURE_MAX_WIDTH 1920
#define PICTURE_MAX_HEIGHT 1200
#define PICTURE_MAX_BYTES (512 * 1024)
#define PICTURE_MAX_FRAMES 16
#define PICTURE_MAX_PIXELS (8 * 1024 * 1024) /* in all frames */
#define PICTURE_FRAME_STEPS 2 /* roll steps a frame shows for */

typedef struct {
  int width, height; /* 0 without one */
  int frames;
  Color *pixels;     /* width * height RGB pixels a frame, heap-allocated */
} SplashPicture;

typedef struct {
  double x, y, w, h;
} Rect;

/* Device pixels, end-exclusive */
typedef struct {
  int x0, y0, x1, y1;
} Box;

typedef struct {
  SplashPhase phase;
  SplashColors colors;

  /* Password field state */
  char password[MAX_PASSWORD_BYTES];
  size_t password_len;
  uint32_t password_serial; /* changes with the password, so damage needs no copy of it */
  bool password_failed;
  bool password_revealed;
  bool password_reveal_held;
  uint64_t reveal_deadline_ms;

  /* Layouts */
  int layout_count;
  int layout_index;
  char layout_labels[MAX_LAYOUTS][32];
  uint64_t layout_flash_start_ms; /* 0 if inactive */

  /* The wordmark's rolling bars, which play while the drive unlocks and boots */
  int roll_step;  /* 0 to ROLL_STEPS - 1 */
  int roll_level; /* 0 (the wordmark at rest) to ROLL_LEVEL_MAX */
  int picture_frame; /* counts up while they roll, and 0 (the picture at rest) once they settle */

  /* Boot hook message */
  char message[MAX_MESSAGE_BYTES];

  /* Pointer / cursor state (logical coords on primary output 0) */
  bool pointer_visible;
  bool pointer_centered;
  double pointer_x;
  double pointer_y;
  uint64_t pointer_hide_ms;

  /* Current time in monotonic ms */
  uint64_t now_ms;
} SplashState;

/* Monotonic time in milliseconds */
uint64_t now_ms(void);

/* Color helpers */
Color color_from_hex(const char *hex, Color fallback);
void splash_colors_defaults(SplashColors *c);
void splash_colors_load(SplashColors *c, const char *path);

/* Renderer */
typedef struct Renderer Renderer;
Renderer *renderer_create(const char *font_path);
void renderer_destroy(Renderer *r);
/* The picture at path, unless a byte of it is off. Then the wordmark stays. */
void renderer_load_picture(Renderer *r, const char *path);
/* Draws what lies in clip, or everything without one */
void renderer_draw(Renderer *r, uint32_t *pixels, int width, int height,
                   int stride_px, int scale, const SplashState *state, const Box *clip,
                   bool draw_cursor, Rect *out_eye_rect, Rect *out_layout_rect);

/* What changes on an output between two states, as boxes in out: their count. At most the wordmark, the
 * field, the layout switcher before and after, the message, and the pointer before and after. */
#define RENDERER_MAX_DAMAGE 7
int renderer_damage(Renderer *r, int width, int height, int scale, bool draw_cursor,
                    const SplashState *before, const SplashState *after, Box out[RENDERER_MAX_DAMAGE]);
bool renderer_write_ppm(const char *path, const uint32_t *pixels, int width, int height);

#ifdef __cplusplus
}
#endif

#endif
