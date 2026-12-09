#include "splash.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/kd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <drm/drm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#ifndef DRM_IOCTL_MODE_CLOSEFB
struct drm_mode_closefb {
  uint32_t fb_id;
  uint32_t pad;
};
#define DRM_IOCTL_MODE_CLOSEFB DRM_IOWR(0xD0, struct drm_mode_closefb)
#endif

_Static_assert(sizeof(drmModeModeInfo) <= sizeof(((DrmOutput *)0)->mode_storage),
               "mode_storage too small for drmModeModeInfo");

static void vt_take(DrmState *drm) {
  drm->tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (drm->tty_fd < 0) drm->tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (drm->tty_fd < 0) return;

  drm->saved_kd_mode = KD_TEXT;
  drm->saved_kb_mode = K_UNICODE;
  ioctl(drm->tty_fd, KDGETMODE, &drm->saved_kd_mode);
  ioctl(drm->tty_fd, KDGKBMODE, &drm->saved_kb_mode);

  if (ioctl(drm->tty_fd, KDSETMODE, KD_GRAPHICS) == 0) {
    drm->vt_taken = true;
  }
  ioctl(drm->tty_fd, KDSKBMODE, K_OFF);
}

static void vt_restore(DrmState *drm) {
  if (drm->tty_fd < 0) return;
  if (drm->vt_taken) {
    long kb = drm->saved_kb_mode;
    if (kb == K_OFF) {
      kb = (access("/keymap.bin", F_OK) == 0 && access("/keymap.utf8", F_OK) != 0)
             ? K_XLATE : K_UNICODE;
    }
    ioctl(drm->tty_fd, KDSKBMODE, kb);
    ioctl(drm->tty_fd, KDSETMODE, KD_TEXT);
    drm->vt_taken = false;
  }
  close(drm->tty_fd);
  drm->tty_fd = -1;
}

static bool is_aspect_ratio_placeholder(uint32_t mm_w, uint32_t mm_h) {
  static const uint32_t ratios[][2] = {
    { 1600, 900 }, { 1600, 1000 },
    { 160, 90 },   { 160, 100 },
    { 16, 9 },     { 16, 10 },
  };
  for (size_t i = 0; i < sizeof(ratios) / sizeof(ratios[0]); i++) {
    if (mm_w == ratios[i][0] && mm_h == ratios[i][1]) return true;
  }
  return false;
}

static int pick_scale(const drmModeConnector *conn, const drmModeModeInfo *mode, int forced_scale) {
  if (forced_scale >= 1 && forced_scale <= 4) return forced_scale;
  /* Mirror shell/startup-cover.qml splashScale() (and sway compute_default_scale):
   * 2 for a mode at least 1200 px tall at >192 DPI on both axes, else 1. */
  uint32_t w = mode->hdisplay;
  uint32_t h = mode->vdisplay;
  if (h < 1200 || conn->mmWidth == 0 || conn->mmHeight == 0 ||
      is_aspect_ratio_placeholder(conn->mmWidth, conn->mmHeight)) {
    return 1;
  }
  double dpi_x = (double)w / ((double)conn->mmWidth / 25.4);
  double dpi_y = (double)h / ((double)conn->mmHeight / 25.4);
  return (dpi_x > 192.0 && dpi_y > 192.0) ? 2 : 1;
}

static bool alloc_dumb_buf(int fd, uint32_t w, uint32_t h,
                           uint32_t *fb_id, uint32_t *handle,
                           uint32_t *pitch, uint64_t *size, uint32_t **map) {
  struct drm_mode_create_dumb creq = { 0 };
  creq.width = w;
  creq.height = h;
  creq.bpp = 32;
  if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) return false;

  uint32_t fb = 0;
  if (drmModeAddFB(fd, w, h, 24, 32, creq.pitch, creq.handle, &fb) < 0) {
    struct drm_mode_destroy_dumb dreq = { .handle = creq.handle };
    drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
    return false;
  }

  struct drm_mode_map_dumb mreq = { 0 };
  mreq.handle = creq.handle;
  if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
    drmModeRmFB(fd, fb);
    struct drm_mode_destroy_dumb dreq = { .handle = creq.handle };
    drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
    return false;
  }

  void *addr = mmap(NULL, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mreq.offset);
  if (addr == MAP_FAILED) {
    drmModeRmFB(fd, fb);
    struct drm_mode_destroy_dumb dreq = { .handle = creq.handle };
    drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
    return false;
  }

  *fb_id = fb;
  *handle = creq.handle;
  *pitch = creq.pitch;
  *size = creq.size;
  *map = (uint32_t *)addr;
  return true;
}

static void free_dumb_buf(int fd, uint32_t fb_id, uint32_t handle, uint64_t size, uint32_t *map) {
  if (map && size > 0) munmap(map, size);
  if (fb_id) drmModeRmFB(fd, fb_id);
  if (handle) {
    struct drm_mode_destroy_dumb dreq = { .handle = handle };
    drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
  }
}

static void set_obj_prop_by_name(int fd, uint32_t obj_id, uint32_t obj_type,
                                 const char *name, uint64_t val) {
  drmModeObjectProperties *props = drmModeObjectGetProperties(fd, obj_id, obj_type);
  if (!props) return;
  for (uint32_t i = 0; i < props->count_props; i++) {
    drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
    if (!p) continue;
    if (strcmp(p->name, name) == 0 && !(p->flags & DRM_MODE_PROP_IMMUTABLE)) {
      uint64_t v = val;
      if ((p->flags & DRM_MODE_PROP_RANGE) && p->count_values >= 2) {
        if (v < p->values[0]) v = p->values[0];
        if (v > p->values[1]) v = p->values[1];
      }
      drmModeObjectSetProperty(fd, obj_id, obj_type, p->prop_id, v);
      drmModeFreeProperty(p);
      break;
    }
    drmModeFreeProperty(p);
  }
  drmModeFreeObjectProperties(props);
}

static bool crtc_used_on_card(const DrmState *drm, int card_idx, uint32_t crtc_id) {
  for (int i = 0; i < drm->output_count; i++) {
    if (drm->outputs[i].card_idx == card_idx && drm->outputs[i].crtc_id == crtc_id) return true;
  }
  return false;
}

static bool conn_used_on_card(const DrmState *drm, int card_idx, uint32_t conn_id) {
  for (int i = 0; i < drm->output_count; i++) {
    if (drm->outputs[i].card_idx == card_idx && drm->outputs[i].conn_id == conn_id) return true;
  }
  return false;
}

typedef struct {
  bool valid;
  uint32_t group_id;
  uint32_t num_h;
  uint32_t num_v;
  uint32_t loc_h;
  uint32_t loc_v;
  uint32_t size_h;
  uint32_t size_v;
} TileInfo;

static TileInfo read_tile_info(int fd, uint32_t conn_id) {
  TileInfo info = { 0 };
  drmModeObjectProperties *props = drmModeObjectGetProperties(fd, conn_id, DRM_MODE_OBJECT_CONNECTOR);
  if (!props) return info;
  for (uint32_t i = 0; i < props->count_props; i++) {
    drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
    if (!p) continue;
    if (strcmp(p->name, "TILE") == 0 && (p->flags & DRM_MODE_PROP_BLOB) && props->prop_values[i]) {
      drmModePropertyBlobRes *blob = drmModeGetPropertyBlob(fd, (uint32_t)props->prop_values[i]);
      if (blob && blob->data && blob->length > 0) {
        char buf[128];
        size_t n = blob->length < sizeof(buf) - 1 ? blob->length : sizeof(buf) - 1;
        memcpy(buf, blob->data, n);
        buf[n] = '\0';
        unsigned gid = 0, single = 0, nh = 0, nv = 0, lh = 0, lv = 0, sh = 0, sv = 0;
        if (sscanf(buf, "%u:%u:%u:%u:%u:%u:%u:%u",
                   &gid, &single, &nh, &nv, &lh, &lv, &sh, &sv) == 8 && gid > 0) {
          info.valid = true;
          info.group_id = gid;
          info.num_h = nh;
          info.num_v = nv;
          info.loc_h = lh;
          info.loc_v = lv;
          info.size_h = sh;
          info.size_v = sv;
        }
      }
      if (blob) drmModeFreePropertyBlob(blob);
      drmModeFreeProperty(p);
      break;
    }
    drmModeFreeProperty(p);
  }
  drmModeFreeObjectProperties(props);
  return info;
}

/* The connector's "panel orientation" says how the content has to be turned to
 * show upright. drm core publishes it as an immutable enum; the kernel command
 * line (video=DSI-1:panel_orientation=...) overrides the value the driver read
 * from the firmware. */
static int read_panel_rotation(int fd, uint32_t conn_id) {
  int rotation = SPLASH_ROTATE_NONE;
  drmModeObjectProperties *props =
    drmModeObjectGetProperties(fd, conn_id, DRM_MODE_OBJECT_CONNECTOR);
  if (!props) return rotation;
  for (uint32_t i = 0; i < props->count_props; i++) {
    drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
    if (!p) continue;
    if (strcmp(p->name, "panel orientation") == 0) {
      const char *value = NULL;
      for (int e = 0; e < p->count_enums; e++) {
        if ((uint64_t)p->enums[e].value == props->prop_values[i]) {
          value = p->enums[e].name;
          break;
        }
      }
      if (value) {
        if (strcmp(value, "Right Side Up") == 0) rotation = SPLASH_ROTATE_CW;
        else if (strcmp(value, "Left Side Up") == 0) rotation = SPLASH_ROTATE_CCW;
        else if (strcmp(value, "Upside Down") == 0) rotation = SPLASH_ROTATE_180;
      }
      drmModeFreeProperty(p);
      break;
    }
    drmModeFreeProperty(p);
  }
  drmModeFreeObjectProperties(props);
  return rotation;
}

void drm_print_rotations(void) {
  for (int card = 0; card < MAX_CARDS; card++) {
    char node[32];
    snprintf(node, sizeof(node), "/dev/dri/card%d", card);
    int fd = open(node, O_RDWR | O_CLOEXEC);
    if (fd < 0) continue;
    drmModeRes *res = drmModeGetResources(fd);
    if (!res) {
      close(fd);
      continue;
    }
    for (int i = 0; i < res->count_connectors; i++) {
      drmModeConnector *conn = drmModeGetConnector(fd, res->connectors[i]);
      if (!conn) continue;
      if (conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
        int transform = splash_output_transform(read_panel_rotation(fd, conn->connector_id));
        if (transform != 0) {
          printf("%s-%u\t%d\n", drmModeGetConnectorTypeName(conn->connector_type),
                 conn->connector_type_id, transform);
        }
      }
      drmModeFreeConnector(conn);
    }
    drmModeFreeResources(res);
    close(fd);
  }
}

typedef struct {
  drmModeConnector *conn;
  drmModeModeInfo mode;
  uint32_t bound_crtc_id;
  int bound_crtc_idx;
  uint32_t possible_crtc_mask;
  int assigned_crtc_idx;
  TileInfo tile;
  bool whole_tile_panel;
  bool redundant_tile;
} ProbeCandidate;

static bool crtc_augment(int ci, ProbeCandidate *cands, int n_cands, int n_crtcs,
                         int *crtc_owner, bool *visited) {
  /* Try already-bound CRTC first to keep active bindings intact when possible. */
  int order[33];
  int n_order = 0;
  if (cands[ci].bound_crtc_idx >= 0 && cands[ci].bound_crtc_idx < n_crtcs &&
      (cands[ci].possible_crtc_mask & (1u << cands[ci].bound_crtc_idx))) {
    order[n_order++] = cands[ci].bound_crtc_idx;
  }
  for (int k = 0; k < n_crtcs && k < 32; k++) {
    if (k == cands[ci].bound_crtc_idx) continue;
    if (cands[ci].possible_crtc_mask & (1u << k)) {
      order[n_order++] = k;
    }
  }
  for (int oi = 0; oi < n_order; oi++) {
    int k = order[oi];
    if (visited[k]) continue;
    visited[k] = true;
    if (crtc_owner[k] == -1 ||
        (crtc_owner[k] >= 0 && crtc_owner[k] < n_cands &&
         crtc_augment(crtc_owner[k], cands, n_cands, n_crtcs, crtc_owner, visited))) {
      crtc_owner[k] = ci;
      cands[ci].assigned_crtc_idx = k;
      return true;
    }
  }
  return false;
}

static int probe_card_outputs(DrmState *drm, int card_idx, int fd, drmModeRes *res, int forced_scale) {
  int added = 0;
  if (res->count_connectors <= 0 || res->count_crtcs <= 0) return 0;

  int n_crtcs = res->count_crtcs < 32 ? res->count_crtcs : 32;
  ProbeCandidate *cands = calloc((size_t)res->count_connectors, sizeof(*cands));
  if (!cands) return 0;
  int n_cands = 0;

  for (int ci = 0; ci < res->count_connectors; ci++) {
    if (conn_used_on_card(drm, card_idx, res->connectors[ci])) continue;
    drmModeConnector *conn = drmModeGetConnector(fd, res->connectors[ci]);
    if (!conn) continue;
    if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes <= 0) {
      drmModeFreeConnector(conn);
      continue;
    }

    ProbeCandidate *cand = &cands[n_cands++];
    cand->conn = conn;
    cand->mode = conn->modes[0];
    cand->bound_crtc_idx = -1;
    cand->assigned_crtc_idx = -1;

    bool have_active_mode = false;
    drmModeModeInfo active_mode;
    memset(&active_mode, 0, sizeof(active_mode));

    if (conn->encoder_id) {
      drmModeEncoder *enc = drmModeGetEncoder(fd, conn->encoder_id);
      if (enc) {
        if (enc->crtc_id) {
          cand->bound_crtc_id = enc->crtc_id;
          for (int ki = 0; ki < n_crtcs; ki++) {
            if (res->crtcs[ki] == enc->crtc_id) {
              cand->bound_crtc_idx = ki;
              break;
            }
          }
          drmModeCrtc *cur = drmModeGetCrtc(fd, enc->crtc_id);
          if (cur) {
            if (cur->mode_valid && cur->mode.hdisplay > 0 && cur->mode.vdisplay > 0) {
              active_mode = cur->mode;
              have_active_mode = true;
            }
            drmModeFreeCrtc(cur);
          }
        }
        drmModeFreeEncoder(enc);
      }
    }

    for (int ei = 0; ei < conn->count_encoders; ei++) {
      drmModeEncoder *enc = drmModeGetEncoder(fd, conn->encoders[ei]);
      if (!enc) continue;
      cand->possible_crtc_mask |= enc->possible_crtcs;
      drmModeFreeEncoder(enc);
    }

    /* Match Hyprland/aquamarine's default preferred-mode selection (highest
     * refresh rate among preferred modes, e.g. 120Hz on dual-rate eDP panels)
     * so Hyprland adopts the splash scanout buffer without a full modeset. */
    bool found_preferred = false;
    for (int mi = 0; mi < conn->count_modes; mi++) {
      const drmModeModeInfo *m = &conn->modes[mi];
      if (!(m->type & DRM_MODE_TYPE_PREFERRED)) continue;
      if (!found_preferred) {
        cand->mode = *m;
        found_preferred = true;
      } else {
        uint64_t cand_px = (uint64_t)m->hdisplay * m->vdisplay;
        uint64_t cur_px = (uint64_t)cand->mode.hdisplay * cand->mode.vdisplay;
        if (cand_px > cur_px ||
            (cand_px == cur_px && (m->vrefresh > cand->mode.vrefresh ||
                                   (m->vrefresh == cand->mode.vrefresh && m->clock > cand->mode.clock)))) {
          cand->mode = *m;
        }
      }
    }
    if (!found_preferred && have_active_mode) {
      cand->mode = active_mode;
    }

    cand->tile = read_tile_info(fd, conn->connector_id);
    if (cand->tile.valid && (cand->tile.num_h > 1 || cand->tile.num_v > 1) &&
        (cand->mode.hdisplay > cand->tile.size_h || cand->mode.vdisplay > cand->tile.size_v)) {
      cand->whole_tile_panel = true;
    }
  }

  /* Leave out redundant connectors of a dual-link tiled display when a
   * connector in the same tile group exposes a whole-panel mode (e.g. DSC
   * single-stream 5K/6K/8K), and turn off any active CRTC on the skipped
   * secondary tiles so the panel keeps sync. */
  for (int i = 0; i < n_cands; i++) {
    if (!cands[i].tile.valid) continue;
    uint32_t gid = cands[i].tile.group_id;
    bool group_has_whole = false;
    int keep_idx = -1;

    for (int o = 0; o < drm->output_count; o++) {
      if (drm->outputs[o].card_idx == card_idx &&
          drm->outputs[o].tile_group_id == gid &&
          drm->outputs[o].tile_whole_panel) {
        group_has_whole = true;
        break;
      }
    }
    if (!group_has_whole) {
      for (int j = 0; j < n_cands; j++) {
        if (!cands[j].tile.valid || cands[j].tile.group_id != gid) continue;
        if (!cands[j].whole_tile_panel) continue;
        group_has_whole = true;
        if (keep_idx < 0 ||
            (cands[j].tile.loc_h == 0 && cands[j].tile.loc_v == 0 &&
             !(cands[keep_idx].tile.loc_h == 0 && cands[keep_idx].tile.loc_v == 0))) {
          keep_idx = j;
        }
      }
    }

    if (group_has_whole && i != keep_idx) {
      cands[i].redundant_tile = true;
      if (cands[i].bound_crtc_id && !crtc_used_on_card(drm, card_idx, cands[i].bound_crtc_id)) {
        drmModeSetCrtc(fd, cands[i].bound_crtc_id, 0, 0, 0, NULL, 0, NULL);
      }
    }
  }

  /* Assign CRTCs across all non-redundant connectors using maximum bipartite
   * matching (already-bound first, then fewest possible CRTCs) so a flexible
   * connector never starves a constrained connector. */
  int crtc_owner[32];
  for (int k = 0; k < n_crtcs; k++) {
    crtc_owner[k] = crtc_used_on_card(drm, card_idx, res->crtcs[k]) ? -2 : -1;
  }

  int *order = malloc((size_t)n_cands * sizeof(*order));
  int n_active = 0;
  if (order) {
    for (int i = 0; i < n_cands; i++) {
      if (!cands[i].redundant_tile) order[n_active++] = i;
    }
    for (int a = 0; a < n_active; a++) {
      for (int b = a + 1; b < n_active; b++) {
        ProbeCandidate *ca = &cands[order[a]];
        ProbeCandidate *cb = &cands[order[b]];
        bool a_bound = (ca->bound_crtc_idx >= 0 && crtc_owner[ca->bound_crtc_idx] == -1);
        bool b_bound = (cb->bound_crtc_idx >= 0 && crtc_owner[cb->bound_crtc_idx] == -1);
        int a_pop = __builtin_popcount(ca->possible_crtc_mask);
        int b_pop = __builtin_popcount(cb->possible_crtc_mask);
        if ((!a_bound && b_bound) || (a_bound == b_bound && b_pop < a_pop)) {
          int tmp = order[a];
          order[a] = order[b];
          order[b] = tmp;
        }
      }
    }
    for (int oi = 0; oi < n_active; oi++) {
      bool visited[32] = { false };
      crtc_augment(order[oi], cands, n_cands, n_crtcs, crtc_owner, visited);
    }
    free(order);
  }

  for (int i = 0; i < n_cands; i++) {
    ProbeCandidate *cand = &cands[i];
    if (cand->redundant_tile || cand->assigned_crtc_idx < 0 || drm->output_count >= MAX_OUTPUTS) {
      drmModeFreeConnector(cand->conn);
      continue;
    }

    uint32_t crtc_id = res->crtcs[cand->assigned_crtc_idx];
    DrmOutput *out = &drm->outputs[drm->output_count];
    memset(out, 0, sizeof(*out));
    out->card_idx = card_idx;
    out->fd = fd;
    out->conn_id = cand->conn->connector_id;
    out->crtc_id = crtc_id;
    out->mode_w = cand->mode.hdisplay;
    out->mode_h = cand->mode.vdisplay;
    out->scale = pick_scale(cand->conn, &cand->mode, forced_scale);
    out->is_internal = (cand->conn->connector_type == DRM_MODE_CONNECTOR_eDP ||
                        cand->conn->connector_type == DRM_MODE_CONNECTOR_DSI ||
                        cand->conn->connector_type == DRM_MODE_CONNECTOR_LVDS);
    out->rotation = read_panel_rotation(fd, out->conn_id);
    /* An internal panel whose driver reports no orientation (or the wrong one)
     * can be forced with OMARCHY_SPLASH_ROTATION=cw|ccw|180|normal. */
    int forced_rotation = splash_rotation_from_name(getenv("OMARCHY_SPLASH_ROTATION"));
    if (out->is_internal && forced_rotation >= 0) out->rotation = forced_rotation;
    out->rot_w = out->mode_w;
    out->rot_h = out->mode_h;
    if (out->rotation == SPLASH_ROTATE_CW || out->rotation == SPLASH_ROTATE_CCW) {
      out->rot_w = out->mode_h;
      out->rot_h = out->mode_w;
    }
    if (out->rotation != SPLASH_ROTATE_NONE) {
      fprintf(stderr, "omarchy-splashd: %s %ux%u panel, composing %ux%u and rotating %s\n",
              drmModeGetConnectorTypeName(cand->conn->connector_type),
              out->mode_w, out->mode_h, out->rot_w, out->rot_h,
              out->rotation == SPLASH_ROTATE_CW ? "clockwise" :
              out->rotation == SPLASH_ROTATE_CCW ? "counter-clockwise" : "180 degrees");
    }
    out->tile_group_id = cand->tile.valid ? cand->tile.group_id : 0;
    out->tile_whole_panel = cand->whole_tile_panel;
    memcpy(out->mode_storage, &cand->mode, sizeof(cand->mode));

    bool ok0 = alloc_dumb_buf(fd, cand->mode.hdisplay, cand->mode.vdisplay,
                              &out->bufs[0].fb_id, &out->bufs[0].handle,
                              &out->bufs[0].pitch, &out->bufs[0].size, &out->bufs[0].map);
    bool ok1 = ok0 && alloc_dumb_buf(fd, cand->mode.hdisplay, cand->mode.vdisplay,
                                     &out->bufs[1].fb_id, &out->bufs[1].handle,
                                     &out->bufs[1].pitch, &out->bufs[1].size, &out->bufs[1].map);
    drmModeFreeConnector(cand->conn);

    if (!ok1) {
      if (ok0) {
        free_dumb_buf(fd, out->bufs[0].fb_id, out->bufs[0].handle,
                      out->bufs[0].size, out->bufs[0].map);
      }
      continue;
    }

    if (out->rotation != SPLASH_ROTATE_NONE) {
      out->rot_map = calloc((size_t)out->rot_w * out->rot_h, sizeof(uint32_t));
      if (!out->rot_map) {
        /* Without the scratch frame the UI still shows, just unrotated. */
        out->rotation = SPLASH_ROTATE_NONE;
        out->rot_w = out->mode_w;
        out->rot_h = out->mode_h;
      }
    }

    drm->output_count++;
    added++;
  }

  free(cands);
  return added;
}

static bool init_card(DrmState *drm, const char *path, int forced_scale) {
  if (drm->card_count >= MAX_CARDS) return false;
  int fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    fprintf(stderr, "omarchy-splashd: cannot open %s: %s\n", path, strerror(errno));
    return false;
  }

  uint64_t has_dumb = 0;
  if (drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &has_dumb) < 0 || !has_dumb) {
    close(fd);
    return false;
  }

  drmModeRes *res = drmModeGetResources(fd);
  if (!res) {
    close(fd);
    return false;
  }

  int card_idx = drm->card_count;
  int has_conns = res->count_connectors;
  probe_card_outputs(drm, card_idx, fd, res, forced_scale);

  drmModeFreeResources(res);
  if (has_conns <= 0) {
    close(fd);
    return false;
  }

  struct stat st;
  drm->card_rdevs[drm->card_count] = (fstat(fd, &st) == 0) ? st.st_rdev : 0;
  snprintf(drm->card_paths[drm->card_count], sizeof(drm->card_paths[0]), "%s", path);
  drm->card_fds[drm->card_count++] = fd;
  return true;
}

bool drm_init(DrmState *drm, const char *devices_colon_list, int forced_scale) {
  memset(drm, 0, sizeof(*drm));
  drm->tty_fd = -1;
  drm->forced_scale = forced_scale;

  if (!devices_colon_list || !*devices_colon_list) return false;

  vt_take(drm);

  char *copy = strdup(devices_colon_list);
  if (!copy) {
    vt_restore(drm);
    return false;
  }

  char *save = NULL;
  for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
    if (*tok) init_card(drm, tok, forced_scale);
  }
  free(copy);

  if (drm->output_count == 0) {
    drm_shutdown(drm, true);
    return false;
  }
  return true;
}

static void remove_card_by_index(DrmState *drm, int card_idx) {
  if (card_idx < 0 || card_idx >= drm->card_count) return;

  for (int i = 0; i < drm->output_count; ) {
    DrmOutput *out = &drm->outputs[i];
    if (out->card_idx == card_idx) {
      for (int b = 0; b < 2; b++) {
        if (out->bufs[b].map && out->bufs[b].size > 0) {
          munmap(out->bufs[b].map, out->bufs[b].size);
        }
      }
      free(out->rot_map);
      if (i + 1 < drm->output_count) {
        memmove(&drm->outputs[i], &drm->outputs[i + 1],
                (size_t)(drm->output_count - i - 1) * sizeof(DrmOutput));
      }
      drm->output_count--;
      continue;
    }
    if (out->card_idx > card_idx) {
      out->card_idx--;
    }
    i++;
  }

  if (drm->card_fds[card_idx] >= 0) {
    close(drm->card_fds[card_idx]);
  }
  for (int c = card_idx; c + 1 < drm->card_count; c++) {
    drm->card_fds[c] = drm->card_fds[c + 1];
    drm->card_rdevs[c] = drm->card_rdevs[c + 1];
    memcpy(drm->card_paths[c], drm->card_paths[c + 1], sizeof(drm->card_paths[c]));
  }
  drm->card_count--;

  if (drm->output_count == 0) {
    drm->device_lost = true;
  }
}

bool drm_present(DrmState *drm, Renderer *r, const SplashState *state) {
  bool any_ok = false;
  for (int i = 0; i < drm->output_count; ) {
    DrmOutput *out = &drm->outputs[i];
    int next = out->front ^ 1;
    int stride_px = (int)(out->bufs[next].pitch / 4);

    if (out->rotation != SPLASH_ROTATE_NONE && out->rot_map) {
      /* Compose in the orientation the UI is laid out for, then turn it into
       * the panel's native scanout orientation. The eye/layout rects stay in
       * the composed (logical) coordinates the input handlers use. */
      renderer_draw(r, out->rot_map, (int)out->rot_w, (int)out->rot_h,
                    (int)out->rot_w, out->scale, state, i == 0,
                    &out->eye_rect, &out->layout_rect);
      splash_rotate_blit(out->bufs[next].map, stride_px,
                         (int)out->mode_w, (int)out->mode_h,
                         out->rot_map, (int)out->rot_w,
                         (int)out->rot_w, (int)out->rot_h, out->rotation);
    } else {
      renderer_draw(r, out->bufs[next].map, (int)out->mode_w, (int)out->mode_h,
                    stride_px, out->scale, state, i == 0,
                    &out->eye_rect, &out->layout_rect);
    }

    drmModeModeInfo mode;
    memcpy(&mode, out->mode_storage, sizeof(mode));

    /* Match Hyprland/aquamarine's default 8-bpc SDR non-VRR connector/CRTC
     * properties before the initial modeset so Intel xe / amdgpu take the
     * fastset path at handoff instead of flashing black for a 1.2s eDP/DSC
     * modeset after the user unlocks LUKS. */
    if (!out->mode_set) {
      set_obj_prop_by_name(out->fd, out->conn_id, DRM_MODE_OBJECT_CONNECTOR, "max bpc", 8);
      set_obj_prop_by_name(out->fd, out->conn_id, DRM_MODE_OBJECT_CONNECTOR, "Colorspace", 0);
      set_obj_prop_by_name(out->fd, out->conn_id, DRM_MODE_OBJECT_CONNECTOR, "HDR_OUTPUT_METADATA", 0);
      set_obj_prop_by_name(out->fd, out->crtc_id, DRM_MODE_OBJECT_CRTC, "VRR_ENABLED", 0);
    }

    if (drmModeSetCrtc(out->fd, out->crtc_id, out->bufs[next].fb_id,
                       0, 0, &out->conn_id, 1, &mode) < 0) {
      if (errno == ENODEV || errno == EIO) {
        remove_card_by_index(drm, out->card_idx);
        if (drm->device_lost) return false;
        /* Restart from i=0 since output indices shifted */
        i = 0;
        continue;
      }
      i++;
      continue;
    }

    drmModeClip clip = { 0, 0, (unsigned short)out->mode_w, (unsigned short)out->mode_h };
    drmModeDirtyFB(out->fd, out->bufs[next].fb_id, &clip, 1);

    out->front = next;
    out->mode_set = true;
    any_ok = true;
    i++;
  }
  return any_ok;
}

static int find_card_index(const DrmState *drm, dev_t devnum, const char *devnode) {
  for (int i = 0; i < drm->card_count; i++) {
    if (devnum != 0 && drm->card_rdevs[i] != 0 && drm->card_rdevs[i] == devnum) {
      return i;
    }
    if (devnode && drm->card_paths[i][0] && strcmp(drm->card_paths[i], devnode) == 0) {
      return i;
    }
  }
  return -1;
}

bool drm_owns_card(const DrmState *drm, dev_t devnum, const char *devnode) {
  return find_card_index(drm, devnum, devnode) >= 0;
}

bool drm_remove_card(DrmState *drm, dev_t devnum, const char *devnode) {
  int card_idx = find_card_index(drm, devnum, devnode);
  if (card_idx < 0) return false;
  remove_card_by_index(drm, card_idx);
  return true;
}

bool drm_reprobe_card(DrmState *drm, dev_t devnum, const char *devnode) {
  int card_idx = find_card_index(drm, devnum, devnode);
  if (card_idx < 0) return false;
  int fd = drm->card_fds[card_idx];
  if (fd < 0) return false;

  drmModeRes *res = drmModeGetResources(fd);
  if (!res) return false;

  bool changed = false;

  /* Drop outputs on this card that are no longer connected */
  for (int i = 0; i < drm->output_count; ) {
    DrmOutput *out = &drm->outputs[i];
    if (out->card_idx != card_idx) {
      i++;
      continue;
    }
    drmModeConnector *conn = drmModeGetConnector(fd, out->conn_id);
    bool still_ok = conn && conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0;
    if (conn) drmModeFreeConnector(conn);

    if (still_ok) {
      i++;
      continue;
    }

    for (int b = 0; b < 2; b++) {
      free_dumb_buf(out->fd, out->bufs[b].fb_id, out->bufs[b].handle,
                    out->bufs[b].size, out->bufs[b].map);
    }
    free(out->rot_map);
    if (i + 1 < drm->output_count) {
      memmove(&drm->outputs[i], &drm->outputs[i + 1],
              (size_t)(drm->output_count - i - 1) * sizeof(DrmOutput));
    }
    drm->output_count--;
    changed = true;
  }

  if (probe_card_outputs(drm, card_idx, fd, res, drm->forced_scale) > 0) {
    changed = true;
  }

  drmModeFreeResources(res);
  return changed;
}

void drm_drop_master_all(DrmState *drm) {
  for (int i = 0; i < drm->card_count; i++) {
    if (drm->card_fds[i] >= 0) {
      drmDropMaster(drm->card_fds[i]);
    }
  }
}

void drm_shutdown(DrmState *drm, bool restore_vt) {
  if (restore_vt) {
    for (int i = 0; i < drm->output_count; i++) {
      DrmOutput *out = &drm->outputs[i];
      for (int b = 0; b < 2; b++) {
        free_dumb_buf(out->fd, out->bufs[b].fb_id, out->bufs[b].handle,
                      out->bufs[b].size, out->bufs[b].map);
      }
      free(out->rot_map);
      out->rot_map = NULL;
    }
  } else {
    /* Fast graphical handoff: detach the scanning-out framebuffer via CLOSEFB
     * so exiting does not tear down the active plane before Hyprland adopts it
     * (AQ_SPLASH_ADOPT=1), then immediately drop DRM master. Skip explicit
     * munmap/drmModeRmFB/DESTROY_DUMB/close before _exit(0): the kernel reclaims
     * remaining dumb buffers and fds on exit without stalling handoff. */
    struct timespec ts0, ts1, ts2;
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    for (int i = 0; i < drm->output_count; i++) {
      DrmOutput *out = &drm->outputs[i];
      int front = out->front;
      if (out->mode_set && front >= 0 && front < 2 && out->bufs[front].fb_id) {
        struct drm_mode_closefb creq = { .fb_id = out->bufs[front].fb_id, .pad = 0 };
        drmIoctl(out->fd, DRM_IOCTL_MODE_CLOSEFB, &creq);
      }
    }
    clock_gettime(CLOCK_MONOTONIC, &ts1);
    drm_drop_master_all(drm);
    clock_gettime(CLOCK_MONOTONIC, &ts2);
    fprintf(stderr, "omarchy-splashd: fast handoff closefb=%.2fms dropmaster=%.2fms\n",
            (double)(ts1.tv_sec - ts0.tv_sec) * 1000.0 + (double)(ts1.tv_nsec - ts0.tv_nsec) / 1e6,
            (double)(ts2.tv_sec - ts1.tv_sec) * 1000.0 + (double)(ts2.tv_nsec - ts1.tv_nsec) / 1e6);
    fflush(stderr);
    drm->output_count = 0;
    drm->card_count = 0;
    return;
  }
  drm->output_count = 0;

  drm_drop_master_all(drm);

  for (int i = 0; i < drm->card_count; i++) {
    if (drm->card_fds[i] >= 0) {
      close(drm->card_fds[i]);
      drm->card_fds[i] = -1;
    }
  }
  drm->card_count = 0;

  if (restore_vt) {
    vt_restore(drm);
  } else if (drm->tty_fd >= 0) {
    close(drm->tty_fd);
    drm->tty_fd = -1;
  }
}
