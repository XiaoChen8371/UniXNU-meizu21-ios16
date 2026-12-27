/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Graphical Dual-Boot Menu EFI Application for Meizu 21 (SM8650)
 * Invoked as "native.loader" by Meizu21XnuLoader.efi after UFSDxe & GOP init;
 * chains "native.dboot" (DarwinBoot.efi) for iOS 16.5, or safely switches
 * Qualcomm A/B GPT attributes/GUIDs on LUN 0 & LUN 4 to boot Flyme OS 12.6.
 */
#include "efi.h"
#include "meizu_dualboot_assets.h"
#include "meizu_ab_gpt.h"

#define PAYLOAD_BASE       0xf0000000ULL
#define PAYLOAD_MAGIC      0x50554e58u /* "XNUP" */

#define SPMI_CORE_BASE     0x0c400000ULL
#define SPMI_CONFIG_BASE   0x0c42d000ULL
#define SPMI_OBSERVER_BASE 0x0c440000ULL
#define SPMI_CHNLS_BASE    0x0c500000ULL

/* Compiler freestanding helpers */
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n >= 8) {
        *(uint64_t *)d = *(const uint64_t *)s;
        d += 8; s += 8; n -= 8;
    }
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    uint64_t v8 = (uint64_t)v * 0x0101010101010101ULL;
    while (n >= 8) {
        *(uint64_t *)d = v8;
        d += 8; n -= 8;
    }
    while (n--) *d++ = v;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

struct mz_payload_header {
    uint32_t magic;
    uint32_t size;
};

struct mz_payload_entry {
    char name[16];
    uint32_t size;
    uint32_t reserved;
};

static const uint8_t *mz_find_payload(const char *name, uint32_t *out_size) {
    const struct mz_payload_header *h = (const struct mz_payload_header *)(uintptr_t)PAYLOAD_BASE;
    if (h->magic != PAYLOAD_MAGIC || h->size == 0u || h->size > 0x04000000u) return NULL;
    const uint8_t *p = (const uint8_t *)(h + 1);
    const uint8_t *end = p + h->size;
    while (p + sizeof(struct mz_payload_entry) <= end) {
        const struct mz_payload_entry *e = (const struct mz_payload_entry *)p;
        if (!e->name[0] || e->size > (uint64_t)(end - p - sizeof(*e))) break;
        int match = 1;
        size_t i = 0;
        for (; i < 16u && name[i]; i++) {
            if (e->name[i] != name[i]) { match = 0; break; }
        }
        if (match && (i == 16u || e->name[i] == '\0')) {
            if (out_size) *out_size = e->size;
            return p + sizeof(*e);
        }
        p += sizeof(*e) + ((e->size + 15u) & ~15u);
    }
    if (out_size) *out_size = 0;
    return NULL;
}

/* ==================== Framebuffer & UI Renderer ==================== */

static uint32_t *g_fb = NULL;
static uint32_t *g_bb = NULL;
static uint32_t *g_bg = NULL;
static uint32_t g_fb_stride_px = 1080u;
static int g_has_gop = 0;

static inline uint32_t px_rgba(uint8_t r, uint8_t g, uint8_t b) {
    return 0xff000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t blend_pixel(uint32_t dst, uint8_t sr, uint8_t sg, uint8_t sb, uint32_t sa) {
    if (sa == 0u) return dst;
    if (sa >= 255u) return px_rgba(sr, sg, sb);
    uint32_t inv = 255u - sa;
    uint32_t dr = (dst >> 16) & 0xffu;
    uint32_t dg = (dst >> 8) & 0xffu;
    uint32_t db = dst & 0xffu;
    uint32_t or_ = (sr * sa + dr * inv + 127u) / 255u;
    uint32_t og  = (sg * sa + dg * inv + 127u) / 255u;
    uint32_t ob  = (sb * sa + db * inv + 127u) / 255u;
    return px_rgba((uint8_t)or_, (uint8_t)og, (uint8_t)ob);
}

static uint32_t isqrt_u64(uint64_t x) {
    if (x == 0ULL) return 0u;
    uint64_t r = x;
    uint64_t nr = (r + x / r) >> 1;
    while (nr < r) {
        r = nr;
        nr = (r + x / r) >> 1;
    }
    return (uint32_t)r;
}

static void init_bg_cache(void) {
    if (!g_bg) return;
    /* Vertical OLED gradient #070a12 -> #0d1322 + radial ambient cyan glow around (540, 660) */
    const int cx = 540, cy = 660;
    const int rmax = 660;
    const int64_t rmax_sq = (int64_t)rmax * rmax;
    for (int y = 0; y < UI_SCREEN_H; y++) {
        uint32_t base_r = 7u + (uint32_t)((6u * y) / UI_SCREEN_H);
        uint32_t base_g = 10u + (uint32_t)((9u * y) / UI_SCREEN_H);
        uint32_t base_b = 18u + (uint32_t)((16u * y) / UI_SCREEN_H);
        int64_t dy = (int64_t)(y - cy);
        int64_t dy2 = dy * dy;
        uint32_t *row = g_bg + (size_t)y * UI_SCREEN_W;
        if (dy2 >= rmax_sq) {
            uint32_t c = px_rgba((uint8_t)base_r, (uint8_t)base_g, (uint8_t)base_b);
            for (int x = 0; x < UI_SCREEN_W; x++) row[x] = c;
        } else {
            for (int x = 0; x < UI_SCREEN_W; x++) {
                int64_t dx = (int64_t)(x - cx);
                int64_t d2 = dx * dx + dy2;
                if (d2 >= rmax_sq) {
                    row[x] = px_rgba((uint8_t)base_r, (uint8_t)base_g, (uint8_t)base_b);
                } else {
                    uint32_t dist = isqrt_u64((uint64_t)d2);
                    uint32_t t = 255u - (dist * 255u) / (uint32_t)rmax;
                    uint32_t glow = (t * t) / 255u; /* smooth quadratic falloff */
                    uint32_t r = base_r + (9u * glow) / 255u;
                    uint32_t g = base_g + (25u * glow) / 255u;
                    uint32_t b = base_b + (45u * glow) / 255u;
                    row[x] = px_rgba((uint8_t)r, (uint8_t)g, (uint8_t)b);
                }
            }
        }
    }
}

/* Anti-aliased rounded rectangle using 256x fixed-point SDF on corners */
static void draw_round_rect(int rx, int ry, int rw, int rh, int rad,
                            uint8_t top_r, uint8_t top_g, uint8_t top_b, uint8_t top_a,
                            uint8_t bot_r, uint8_t bot_g, uint8_t bot_b, uint8_t bot_a,
                            uint8_t br_r, uint8_t br_g, uint8_t br_b, uint8_t br_a,
                            int border_px) {
    if (!g_bb) return;
    int x0 = rx < 0 ? 0 : rx;
    int y0 = ry < 0 ? 0 : ry;
    int x1 = (rx + rw > UI_SCREEN_W) ? UI_SCREEN_W : (rx + rw);
    int y1 = (ry + rh > UI_SCREEN_H) ? UI_SCREEN_H : (ry + rh);
    int half_w = rw / 2;
    int half_h = rh / 2;
    int inner_w = half_w - rad;
    int inner_h = half_h - rad;
    int r256 = rad * 256;
    int b256 = border_px * 256;

    for (int y = y0; y < y1; y++) {
        uint32_t *row = g_bb + (size_t)y * UI_SCREEN_W;
        int ly = y - ry;
        int cy = (ly < half_h) ? (half_h - ly) : (ly - half_h + 1);
        int qy = cy - inner_h;

        uint32_t t = (rh > 1) ? (uint32_t)((ly * 255) / (rh - 1)) : 0u;
        uint32_t fr = (uint32_t)top_r + (((int)bot_r - (int)top_r) * (int)t) / 255;
        uint32_t fg = (uint32_t)top_g + (((int)bot_g - (int)top_g) * (int)t) / 255;
        uint32_t fb = (uint32_t)top_b + (((int)bot_b - (int)top_b) * (int)t) / 255;
        uint32_t fa = (uint32_t)top_a + (((int)bot_a - (int)top_a) * (int)t) / 255;

        if (qy <= 0) {
            /* Horizontal middle band (fast path: only left/right edge border) */
            for (int x = x0; x < x1; x++) {
                int lx = x - rx;
                if (border_px > 0 && (lx < border_px || lx >= rw - border_px)) {
                    if (fa > 0u) row[x] = blend_pixel(row[x], (uint8_t)fr, (uint8_t)fg, (uint8_t)fb, fa);
                    if (br_a > 0u) row[x] = blend_pixel(row[x], br_r, br_g, br_b, br_a);
                } else {
                    if (fa > 0u) row[x] = blend_pixel(row[x], (uint8_t)fr, (uint8_t)fg, (uint8_t)fb, fa);
                }
            }
        } else {
            for (int x = x0; x < x1; x++) {
                int lx = x - rx;
                int cx = (lx < half_w) ? (half_w - lx) : (lx - half_w + 1);
                int qx = cx - inner_w;
                int32_t dist256;
                if (qx <= 0) {
                    dist256 = (qy * 256) - r256;
                } else {
                    uint64_t d2 = (uint64_t)qx * (uint64_t)qx * 65536ULL + (uint64_t)qy * (uint64_t)qy * 65536ULL;
                    dist256 = (int32_t)isqrt_u64(d2) - r256;
                }
                if (dist256 >= 256) continue; /* outside AA fringe */
                uint32_t fill_cov = 256u;
                if (dist256 > 0) fill_cov = (uint32_t)(256 - dist256);
                uint32_t eff_fa = (fa * fill_cov) >> 8;
                if (eff_fa > 0u) {
                    row[x] = blend_pixel(row[x], (uint8_t)fr, (uint8_t)fg, (uint8_t)fb, eff_fa);
                }
                if (border_px > 0 && br_a > 0u && dist256 > -b256 - 256) {
                    /* Ring lies in [-b256, 0] with 1px AA on both edges */
                    uint32_t outer = (dist256 <= 0) ? 256u : (uint32_t)(256 - dist256);
                    uint32_t inner = (dist256 >= -b256) ? 256u : (uint32_t)(256 + dist256 + b256);
                    uint32_t b_cov = (outer < inner) ? outer : inner;
                    uint32_t eff_ba = (br_a * b_cov) >> 8;
                    if (eff_ba > 0u) {
                        row[x] = blend_pixel(row[x], br_r, br_g, br_b, eff_ba);
                    }
                }
            }
        }
    }
}

static void draw_sprite(const struct mz_alpha_sprite *spr, int dx, int dy,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t max_a) {
    if (!g_bb || !spr || !spr->rle) return;
    uint32_t total = (uint32_t)spr->width * (uint32_t)spr->height;
    uint32_t idx = 0, p = 0;
    const uint8_t *rle = spr->rle;
    uint32_t rlen = spr->rle_len;
    while (p < rlen && idx < total) {
        uint8_t c = rle[p++];
        if (c & 0x80u) {
            uint32_t cnt = (uint32_t)(c & 0x7fu) + 1u;
            for (uint32_t k = 0; k < cnt && p < rlen && idx < total; k++, idx++) {
                uint8_t a = rle[p++];
                if (a) {
                    int px = dx + (int)(idx % spr->width);
                    int py = dy + (int)(idx / spr->width);
                    if (px >= 0 && px < UI_SCREEN_W && py >= 0 && py < UI_SCREEN_H) {
                        uint32_t eff = ((uint32_t)a * (uint32_t)max_a) / 255u;
                        g_bb[(size_t)py * UI_SCREEN_W + px] = blend_pixel(g_bb[(size_t)py * UI_SCREEN_W + px], r, g, b, eff);
                    }
                }
            }
        } else {
            uint32_t cnt = (uint32_t)(c & 0x7fu) + 1u;
            if (p >= rlen) break;
            uint8_t a = rle[p++];
            if (a == 0u) {
                idx += cnt;
            } else {
                uint32_t eff = ((uint32_t)a * (uint32_t)max_a) / 255u;
                for (uint32_t k = 0; k < cnt && idx < total; k++, idx++) {
                    int px = dx + (int)(idx % spr->width);
                    int py = dy + (int)(idx / spr->width);
                    if (px >= 0 && px < UI_SCREEN_W && py >= 0 && py < UI_SCREEN_H) {
                        g_bb[(size_t)py * UI_SCREEN_W + px] = blend_pixel(g_bb[(size_t)py * UI_SCREEN_W + px], r, g, b, eff);
                    }
                }
            }
        }
    }
}

static void flush_rows_to_fb(int y_start, int y_end) {
    if (!g_has_gop || !g_fb || !g_bb) return;
    if (y_start < 0) y_start = 0;
    if (y_end > UI_SCREEN_H) y_end = UI_SCREEN_H;
    for (int y = y_start; y < y_end; y++) {
        memcpy(g_fb + (size_t)y * g_fb_stride_px, g_bb + (size_t)y * UI_SCREEN_W, UI_SCREEN_W * 4u);
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void render_countdown_area(int countdown_active, int remaining_ms, int total_ms) {
    if (!g_bb || !g_bg) return;
    int y0 = UI_CNT_Y - 4;
    int y1 = UI_PBAR_Y + UI_PBAR_H + 8;
    for (int y = y0; y < y1; y++) {
        memcpy(g_bb + (size_t)y * UI_SCREEN_W, g_bg + (size_t)y * UI_SCREEN_W, UI_SCREEN_W * 4u);
    }
    if (countdown_active) {
        int secs = (remaining_ms + 999) / 1000;
        if (secs < 0) secs = 0;
        if (secs > 9) secs = 9;
        const struct mz_alpha_sprite *sd = spr_digits[secs];
        const struct mz_alpha_sprite *sc = &spr_cnt_suffix;
        int total_w = (int)sd->width + 12 + (int)sc->width;
        int sx = (UI_SCREEN_W - total_w) / 2;
        draw_sprite(sd, sx, UI_CNT_Y, 125, 200, 255, 255);
        draw_sprite(sc, sx + (int)sd->width + 12, UI_CNT_Y + 3, 195, 210, 230, 215);

        draw_round_rect(UI_PBAR_X, UI_PBAR_Y, UI_PBAR_W, UI_PBAR_H, 5,
                        255, 255, 255, 32, 255, 255, 255, 32, 0, 0, 0, 0, 0);
        int fill_w = (total_ms > 0) ? (int)(((int64_t)UI_PBAR_W * remaining_ms) / total_ms) : 0;
        if (fill_w >= 10) {
            draw_round_rect(UI_PBAR_X, UI_PBAR_Y, fill_w, UI_PBAR_H, 5,
                            86, 178, 255, 255, 64, 152, 255, 255, 0, 0, 0, 0, 0);
        }
    } else {
        const struct mz_alpha_sprite *sp = &spr_cnt_paused;
        draw_sprite(sp, (UI_SCREEN_W - (int)sp->width) / 2, UI_CNT_Y + 6, 165, 185, 215, 200);
    }
}

static void render_full_ui(int sel, int active_slot, int countdown_active, int remaining_ms,
                           int total_ms, const struct mz_alpha_sprite *status_spr, int status_is_err) {
    if (!g_bb || !g_bg) return;
    memcpy(g_bb, g_bg, (size_t)UI_SCREEN_W * UI_SCREEN_H * 4u);

    /* Top badge */
    draw_round_rect(UI_TOP_PILL_X, UI_TOP_PILL_Y, UI_TOP_PILL_W, UI_TOP_PILL_H, 28,
                    96, 175, 255, 24, 96, 175, 255, 24, 110, 190, 255, 80, 2);
    draw_sprite(&spr_top_pill, (UI_SCREEN_W - (int)spr_top_pill.width) / 2,
                UI_TOP_PILL_Y + (UI_TOP_PILL_H - (int)spr_top_pill.height) / 2, 155, 212, 255, 255);

    /* Title + Slot indicator */
    draw_sprite(&spr_title, (UI_SCREEN_W - (int)spr_title.width) / 2, UI_TITLE_Y, 245, 248, 255, 255);
    const struct mz_alpha_sprite *ss = (active_slot == 0) ? &spr_slot_a : &spr_slot_b;
    draw_sprite(ss, (UI_SCREEN_W - (int)ss->width) / 2, UI_SLOT_PILL_Y, 150, 170, 200, 195);

    /* Card 0: iOS 16.5 */
    if (sel == 0) {
        draw_round_rect(UI_CARD_X, UI_CARD0_Y, UI_CARD_W, UI_CARD_H, UI_CARD_R,
                        70, 150, 255, 48, 30, 56, 102, 28, 92, 182, 255, 235, 4);
    } else {
        draw_round_rect(UI_CARD_X, UI_CARD0_Y, UI_CARD_W, UI_CARD_H, UI_CARD_R,
                        255, 255, 255, 16, 255, 255, 255, 16, 255, 255, 255, 42, 2);
    }
    int ix0 = UI_CARD_X + UI_ICON_REL_X;
    int iy0 = UI_CARD0_Y + UI_ICON_REL_Y;
    draw_round_rect(ix0, iy0, UI_ICON_BOX, UI_ICON_BOX, 36,
                    58, 66, 86, 255, 26, 31, 44, 255, 255, 255, 255, 88, 2);
    draw_sprite(&spr_icon_ios, ix0 + 16, iy0 + 16, 245, 248, 255, 255);

    int tx = UI_CARD_X + UI_TEXT_REL_X;
    draw_sprite(&spr_ios_title, tx, UI_CARD0_Y + 78, 255, 255, 255, (sel == 0) ? 255 : 235);
    draw_sprite(&spr_ios_sub,   tx, UI_CARD0_Y + 148, 182, 200, 228, (sel == 0) ? 215 : 175);
    draw_round_rect(tx, UI_CARD0_Y + 210, 136, 44, 14, 64, 165, 255, 72, 64, 165, 255, 72, 110, 195, 255, 140, 2);
    draw_sprite(&spr_badge_def, tx + (136 - (int)spr_badge_def.width) / 2,
                UI_CARD0_Y + 210 + (44 - (int)spr_badge_def.height) / 2, 178, 224, 255, 255);
    draw_round_rect(tx + 154, UI_CARD0_Y + 210, 136, 44, 14, 255, 255, 255, 32, 255, 255, 255, 32, 0, 0, 0, 0, 0);
    draw_sprite(&spr_badge_native, tx + 154 + (136 - (int)spr_badge_native.width) / 2,
                UI_CARD0_Y + 210 + (44 - (int)spr_badge_native.height) / 2, 225, 232, 245, 225);

    /* Card 1: Flyme OS 12.6 */
    if (sel == 1) {
        draw_round_rect(UI_CARD_X, UI_CARD1_Y, UI_CARD_W, UI_CARD_H, UI_CARD_R,
                        70, 150, 255, 48, 30, 56, 102, 28, 92, 182, 255, 235, 4);
    } else {
        draw_round_rect(UI_CARD_X, UI_CARD1_Y, UI_CARD_W, UI_CARD_H, UI_CARD_R,
                        255, 255, 255, 16, 255, 255, 255, 16, 255, 255, 255, 42, 2);
    }
    int ix1 = UI_CARD_X + UI_ICON_REL_X;
    int iy1 = UI_CARD1_Y + UI_ICON_REL_Y;
    draw_round_rect(ix1, iy1, UI_ICON_BOX, UI_ICON_BOX, 36,
                    22, 148, 255, 255, 12, 82, 198, 255, 120, 200, 255, 90, 2);
    draw_sprite(&spr_icon_flyme, ix1 + 16, iy1 + 16, 255, 255, 255, 255);

    draw_sprite(&spr_fly_title, tx, UI_CARD1_Y + 78, 245, 248, 255, (sel == 1) ? 255 : 230);
    draw_sprite(&spr_fly_sub,   tx, UI_CARD1_Y + 148, 170, 185, 210, (sel == 1) ? 215 : 170);
    draw_round_rect(tx, UI_CARD1_Y + 210, 172, 44, 14, 255, 255, 255, 26, 255, 255, 255, 26, 0, 0, 0, 0, 0);
    draw_sprite(&spr_badge_slotA, tx + (172 - (int)spr_badge_slotA.width) / 2,
                UI_CARD1_Y + 210 + (44 - (int)spr_badge_slotA.height) / 2, 185, 205, 230, 200);

    /* Action 2: Fastboot */
    if (sel == 2) {
        draw_round_rect(UI_ACT0_X, UI_ACT_Y, UI_ACT_W, UI_ACT_H, UI_ACT_R,
                        70, 150, 255, 48, 30, 56, 102, 28, 92, 182, 255, 235, 4);
    } else {
        draw_round_rect(UI_ACT0_X, UI_ACT_Y, UI_ACT_W, UI_ACT_H, UI_ACT_R,
                        255, 255, 255, 16, 255, 255, 255, 16, 255, 255, 255, 42, 2);
    }
    int totW = (int)spr_icon_bolt.width + 16 + (int)spr_fastboot.width;
    int sx = UI_ACT0_X + (UI_ACT_W - totW) / 2;
    draw_sprite(&spr_icon_bolt, sx, UI_ACT_Y + (UI_ACT_H - (int)spr_icon_bolt.height) / 2, 120, 198, 255, 235);
    draw_sprite(&spr_fastboot, sx + (int)spr_icon_bolt.width + 16,
                UI_ACT_Y + (UI_ACT_H - (int)spr_fastboot.height) / 2, 235, 242, 255, (sel == 2) ? 255 : 225);

    /* Action 3: Shutdown */
    if (sel == 3) {
        draw_round_rect(UI_ACT1_X, UI_ACT_Y, UI_ACT_W, UI_ACT_H, UI_ACT_R,
                        255, 95, 95, 48, 110, 32, 36, 28, 255, 115, 115, 235, 4);
    } else {
        draw_round_rect(UI_ACT1_X, UI_ACT_Y, UI_ACT_W, UI_ACT_H, UI_ACT_R,
                        255, 255, 255, 16, 255, 255, 255, 16, 255, 255, 255, 42, 2);
    }
    totW = (int)spr_icon_power.width + 16 + (int)spr_poweroff.width;
    sx = UI_ACT1_X + (UI_ACT_W - totW) / 2;
    draw_sprite(&spr_icon_power, sx, UI_ACT_Y + (UI_ACT_H - (int)spr_icon_power.height) / 2, 255, 130, 130, 235);
    draw_sprite(&spr_poweroff, sx + (int)spr_icon_power.width + 16,
                UI_ACT_Y + (UI_ACT_H - (int)spr_poweroff.height) / 2, 235, 242, 255, (sel == 3) ? 255 : 225);

    render_countdown_area(countdown_active, remaining_ms, total_ms);

    /* Optional status banner */
    if (status_spr) {
        if (status_is_err) {
            draw_round_rect(UI_STATUS_X, UI_STATUS_Y, UI_STATUS_W, UI_STATUS_H, 24,
                            255, 80, 80, 40, 255, 80, 80, 40, 255, 120, 120, 175, 2);
            draw_sprite(status_spr, (UI_SCREEN_W - (int)status_spr->width) / 2,
                        UI_STATUS_Y + (UI_STATUS_H - (int)status_spr->height) / 2, 255, 200, 200, 255);
        } else {
            draw_round_rect(UI_STATUS_X, UI_STATUS_Y, UI_STATUS_W, UI_STATUS_H, 24,
                            70, 160, 255, 40, 70, 160, 255, 40, 110, 195, 255, 175, 2);
            draw_sprite(status_spr, (UI_SCREEN_W - (int)status_spr->width) / 2,
                        UI_STATUS_Y + (UI_STATUS_H - (int)status_spr->height) / 2, 210, 235, 255, 255);
        }
    }

    /* Bottom Hint Pill */
    draw_round_rect(UI_HINT_X, UI_HINT_Y, UI_HINT_W, UI_HINT_H, UI_HINT_R,
                    255, 255, 255, 18, 255, 255, 255, 18, 255, 255, 255, 40, 2);
    draw_sprite(&spr_hint, (UI_SCREEN_W - (int)spr_hint.width) / 2,
                UI_HINT_Y + (UI_HINT_H - (int)spr_hint.height) / 2, 185, 198, 222, 205);

    flush_rows_to_fb(0, UI_SCREEN_H);
}

/* ==================== SPMI PMIC Arbiter v7 Key Reader ==================== */

static uint32_t g_spmi_count = 0;
static int g_pon_apid = -1;
static int g_gpio_apid = -1;

static inline uint32_t spmi_r32(uint64_t addr) {
    uint32_t v = *(volatile uint32_t *)(uintptr_t)addr;
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}

static int spmi_find_ppid(uint32_t ppid) {
    int found = -1;
    for (uint32_t i = 0; i < g_spmi_count; i++) {
        uint32_t row = spmi_r32(SPMI_CORE_BASE + 0x2000ULL + 4ULL * i);
        if (row && ((row >> 8) & 0xfffu) == ppid) {
            if (found < 0 || (spmi_r32(SPMI_CONFIG_BASE + 4ULL * i) & 7u) == 0u) {
                found = (int)i;
            }
        }
    }
    return found;
}

static int spmi_read_byte(int apid, uint32_t reg, uint8_t *out) {
    if (apid < 0 || (uint32_t)apid >= g_spmi_count) return 0;
    uint64_t off = SPMI_OBSERVER_BASE + (uint64_t)apid * 0x20ULL;
    *(volatile uint32_t *)(uintptr_t)off = (1u << 27) | ((reg & 0xffu) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (uint32_t n = 0; n < 1000u; n++) {
        uint32_t st = spmi_r32(off + 8ULL);
        if (st & 1u) {
            if (st & 14u) return 0;
            *out = (uint8_t)spmi_r32(off + 0x18ULL);
            return 1;
        }
    }
    return 0;
}

static int spmi_write_byte(int apid, uint32_t reg, uint8_t value) {
    if (apid < 0 || (uint32_t)apid >= g_spmi_count) return 0;
    if ((spmi_r32(SPMI_CONFIG_BASE + 4ULL * (uint32_t)apid) & 7u) != 0u) return 0;
    uint64_t ch = SPMI_CHNLS_BASE + (uint64_t)apid * 0x1000ULL;
    *(volatile uint32_t *)(uintptr_t)(ch + 0x10ULL) = (uint32_t)value;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)(uintptr_t)(ch + 0x00ULL) = ((reg & 0xffu) << 4);
    __asm__ volatile("dsb sy" ::: "memory");
    for (uint32_t n = 0; n < 1000u; n++) {
        uint32_t st = spmi_r32(ch + 0x08ULL);
        if (st & 1u) return (st & 14u) == 0u;
    }
    return 0;
}

static int mz_set_reboot_reason_sdam2(int to_fastboot) {
    if (g_spmi_count == 0u) {
        uint32_t ver = spmi_r32(SPMI_CORE_BASE);
        uint32_t cnt = spmi_r32(SPMI_CORE_BASE + 4ULL) & 0x7ffu;
        if (ver < 0x70000000u || ver >= 0x80000000u || cnt == 0u || cnt > 1024u) return 0;
        g_spmi_count = cnt;
    }
    int apid = spmi_find_ppid(0x071u);
    uint8_t v = 0, rb = 0xffu;
    if (!spmi_read_byte(apid, 0x48u, &v)) return 0;
    uint8_t nv = (uint8_t)((v & 1u) | (to_fastboot ? (2u << 1) : 0u));
    if (!spmi_write_byte(apid, 0x48u, nv)) return 0;
    if (!spmi_read_byte(apid, 0x48u, &rb)) return 0;
    return rb == nv;
}

__attribute__((noreturn))
static void mz_psci_terminal(int power_off) {
    register uint64_t x0 __asm__("x0") = power_off ? 0x84000008ULL : 0x84000009ULL;
    __asm__ volatile("dsb sy\n\tsmc #0\n\tisb" : "+r"(x0) ::
                     "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","cc","memory");
    for (;;) __asm__ volatile("wfi");
}

static int spmi_init(void) {
    uint32_t ver = spmi_r32(SPMI_CORE_BASE);
    uint32_t cnt = spmi_r32(SPMI_CORE_BASE + 4ULL) & 0x7ffu;
    if (ver < 0x70000000u || ver >= 0x80000000u || cnt == 0u || cnt > 1024u) return 0;
    g_spmi_count = cnt;
    g_pon_apid = spmi_find_ppid(0x013u);
    g_gpio_apid = spmi_find_ppid(0x18du);
    uint8_t sub = 0, type = 0, en = 0;
    if (!spmi_read_byte(g_pon_apid, 5u, &sub) || sub != 9u) return 0;
    if (!spmi_read_byte(g_gpio_apid, 4u, &type) || type != 0x10u) return 0;
    if (!spmi_read_byte(g_gpio_apid, 0x46u, &en) || !(en & 0x80u)) return 0;
    return 1;
}

/* bit0 = Power, bit1 = Vol+, bit2 = Vol- */
static uint32_t spmi_sample_keys(void) {
    uint8_t pon = 0, gpio = 0;
    if (!spmi_read_byte(g_pon_apid, 0x10u, &pon)) return 0u;
    if (!spmi_read_byte(g_gpio_apid, 0x10u, &gpio)) return 0u;
    return ((pon & 0x80u) ? 1u : 0u) | ((gpio & 1u) ? 0u : 2u) | ((pon & 0x40u) ? 4u : 0u);
}

/* ==================== UFS GPT Discovery & Safe A/B Switch ==================== */

struct mz_ufs_lun {
    efi_block_io *bio;
    uint64_t last_lba;
    uint32_t count;
    uint64_t bak_entries_lba;
    int valid;
    int read_only;
};

static struct mz_ufs_lun g_lun0;
static struct mz_ufs_lun g_lun4;
static int g_has_unixnu = 0;
static int g_active_slot = 1; /* Default display: Slot B */

/* 4K page-aligned DMA scratch buffer allocated via allocate_pages (12 pages = 48 KiB) */
static uint8_t *g_dma_buf = NULL;

static int ufs_read_checked(efi_block_io *bio, uint64_t lba, uint64_t bytes, void *buf) {
    efi_status s = bio->read_blocks(bio, bio->media->media_id, lba, bytes, buf);
    return !EFI_ERROR(s);
}

static int ufs_write_verified(efi_block_io *bio, uint64_t lba, uint64_t bytes, const void *data, uint8_t *verify_buf) {
    memcpy(g_dma_buf, data, (size_t)bytes);
    efi_status s = bio->write_blocks(bio, bio->media->media_id, lba, bytes, g_dma_buf);
    if (EFI_ERROR(s)) return 0;
    bio->flush_blocks(bio);
    s = bio->read_blocks(bio, bio->media->media_id, lba, bytes, verify_buf);
    if (EFI_ERROR(s)) return 0;
    return memcmp(verify_buf, data, (size_t)bytes) == 0;
}

static void probe_ufs_luns(efi_boot_services *bs) {
    static const efi_guid blk_guid = EFI_BLOCK_IO_GUID;
    efi_handle *handles = NULL;
    uint64_t count = 0;
    if (!g_dma_buf) return;
    if (EFI_ERROR(bs->locate_handle_buffer(ByProtocol, &blk_guid, NULL, &count, &handles))) return;

    uint8_t *pri_hdr = g_dma_buf;
    uint8_t *pri_ent = g_dma_buf + 4096;
    uint8_t *bak_hdr = g_dma_buf + 20480;
    uint8_t *bak_ent = g_dma_buf + 24576;

    for (uint64_t i = 0; i < count; i++) {
        efi_block_io *bio = NULL;
        if (EFI_ERROR(bs->handle_protocol(handles[i], &blk_guid, (void **)&bio)) || !bio || !bio->media) continue;
        if (bio->media->logical || !bio->media->present || bio->media->block_size != 4096u) continue;
        if (bio->media->last_block < 64ULL) continue;

        if (!ufs_read_checked(bio, 1ULL, 4096u, pri_hdr)) continue;
        uint32_t pcnt = 0, pesz = 0;
        uint64_t pelba = 0, palt = 0;
        if (mz_gpt_validate_header(pri_hdr, 1ULL, &pcnt, &pesz, &pelba, &palt) != 0) continue;
        if (pelba != 2ULL) continue;
        uint32_t arr_bytes = ((pcnt * pesz + 4095u) / 4096u) * 4096u;
        if (arr_bytes > 16384u) continue;
        if (!ufs_read_checked(bio, 2ULL, arr_bytes, pri_ent)) continue;

        uint64_t bak_lba = bio->media->last_block;
        if (!ufs_read_checked(bio, bak_lba, 4096u, bak_hdr)) continue;
        uint32_t bcnt = 0, besz = 0;
        uint64_t belba = 0, balt = 0;
        if (mz_gpt_validate_header(bak_hdr, bak_lba, &bcnt, &besz, &belba, &balt) != 0) continue;
        if (!ufs_read_checked(bio, belba, arr_bytes, bak_ent)) continue;

        uint32_t vcnt = 0;
        uint64_t vbelba = 0;
        if (mz_gpt_validate_pair(pri_hdr, pri_ent, bak_hdr, bak_ent, bak_lba, &vcnt, &vbelba) != 0) continue;

        if (mz_gpt_has_partition(pri_ent, vcnt, "userdata") && mz_gpt_has_partition(pri_ent, vcnt, "misc")) {
            g_lun0.bio = bio;
            g_lun0.last_lba = bak_lba;
            g_lun0.count = vcnt;
            g_lun0.bak_entries_lba = vbelba;
            g_lun0.valid = 1;
            g_lun0.read_only = bio->media->read_only ? 1 : 0;
            g_has_unixnu = mz_gpt_has_partition(pri_ent, vcnt, "unixnu");
        } else if (mz_gpt_has_partition(pri_ent, vcnt, "boot_a") && mz_gpt_has_partition(pri_ent, vcnt, "boot_b")) {
            g_lun4.bio = bio;
            g_lun4.last_lba = bak_lba;
            g_lun4.count = vcnt;
            g_lun4.bak_entries_lba = vbelba;
            g_lun4.valid = 1;
            g_lun4.read_only = bio->media->read_only ? 1 : 0;
            int slot = mz_gpt_detect_active_slot(pri_ent, vcnt);
            if (slot == 0 || slot == 1) g_active_slot = slot;
        }
    }
    bs->free_pool(handles);
}

#define EFI_MEM_CARDINFO_PROTOCOL_GUID \
    { 0x85c1f7d2, 0xbce6, 0x4f31, { 0x8f, 0x4d, 0xd3, 0x7e, 0x03, 0xd0, 0x5e, 0xaa } }

typedef struct efi_mem_cardinfo {
    uint64_t revision;
    efi_status (EFIAPI *get_card_info)(struct efi_mem_cardinfo *self, void *info);
    efi_status (EFIAPI *get_boot_lu)(struct efi_mem_cardinfo *self, uint32_t *lu);
    efi_status (EFIAPI *set_boot_lu)(struct efi_mem_cardinfo *self, uint32_t lu);
} efi_mem_cardinfo;

static int set_ufs_boot_lu(efi_boot_services *bs, uint32_t target_lu) {
    static const efi_guid cardinfo_guid = EFI_MEM_CARDINFO_PROTOCOL_GUID;
    efi_mem_cardinfo *ci = NULL;
    if (!EFI_ERROR(bs->locate_protocol(&cardinfo_guid, NULL, (void **)&ci)) && ci && ci->set_boot_lu && ci->get_boot_lu) {
        if (!EFI_ERROR(ci->set_boot_lu(ci, target_lu))) {
            uint32_t rb = 0u;
            if (!EFI_ERROR(ci->get_boot_lu(ci, &rb)) && rb == target_lu) {
                return 1;
            }
        }
    }
    efi_handle *handles = NULL;
    uint64_t count = 0;
    if (EFI_ERROR(bs->locate_handle_buffer(ByProtocol, &cardinfo_guid, NULL, &count, &handles)) || !handles) {
        return 0;
    }
    int ok = 0;
    for (uint64_t i = 0; i < count; i++) {
        ci = NULL;
        if (EFI_ERROR(bs->handle_protocol(handles[i], &cardinfo_guid, (void **)&ci)) || !ci || !ci->set_boot_lu || !ci->get_boot_lu) {
            continue;
        }
        if (EFI_ERROR(ci->set_boot_lu(ci, target_lu))) continue;
        uint32_t rb = 0u;
        if (!EFI_ERROR(ci->get_boot_lu(ci, &rb)) && rb == target_lu) {
            ok = 1;
            break;
        }
    }
    bs->free_pool(handles);
    return ok;
}

static int switch_lun_gpt_to_slot(struct mz_ufs_lun *lun, int target_slot, efi_boot_services *bs) {
    if (!lun->valid || lun->read_only || !lun->bio) return 0;
    uint8_t *work = NULL;
    if (EFI_ERROR(bs->allocate_pool(EfiLoaderData, 45056u, (void **)&work)) || !work) return 0;
    memset(work, 0, 45056u);

    uint8_t *pri_hdr = work;
    uint8_t *pri_ent = work + 4096;
    uint8_t *bak_hdr = work + 20480;
    uint8_t *bak_ent = work + 24576;
    uint8_t *vrf_buf = g_dma_buf + 20480; /* upper half of 4K-aligned DMA buffer */

    uint32_t arr_bytes = ((lun->count * 128u + 4095u) / 4096u) * 4096u;
    if (!ufs_read_checked(lun->bio, 1ULL, 4096u, pri_hdr) ||
        !ufs_read_checked(lun->bio, 2ULL, arr_bytes, pri_ent) ||
        !ufs_read_checked(lun->bio, lun->last_lba, 4096u, bak_hdr) ||
        !ufs_read_checked(lun->bio, lun->bak_entries_lba, arr_bytes, bak_ent)) {
        bs->free_pool(work);
        return 0;
    }

    uint32_t vcnt = 0;
    uint64_t vbelba = 0;
    if (mz_gpt_validate_pair(pri_hdr, pri_ent, bak_hdr, bak_ent, lun->last_lba, &vcnt, &vbelba) != 0) {
        bs->free_pool(work);
        return 0;
    }

    int pairs = 0;
    if (mz_ab_switch_entries(pri_ent, vcnt, target_slot, &pairs) != 0 || pairs == 0) {
        bs->free_pool(work);
        return 0;
    }
    memcpy(bak_ent, pri_ent, arr_bytes);
    mz_gpt_update_crcs(pri_hdr, bak_hdr, pri_ent, vcnt);

    if (mz_gpt_validate_pair(pri_hdr, pri_ent, bak_hdr, bak_ent, lun->last_lba, &vcnt, &vbelba) != 0) {
        bs->free_pool(work);
        return 0;
    }

    /* Safe order: Backup array -> Backup header -> Primary array -> Primary header, readback each! */
    int ok = 1;
    if (!ufs_write_verified(lun->bio, lun->bak_entries_lba, arr_bytes, bak_ent, vrf_buf)) ok = 0;
    if (ok && !ufs_write_verified(lun->bio, lun->last_lba, 4096u, bak_hdr, vrf_buf)) ok = 0;
    if (ok && !ufs_write_verified(lun->bio, 2ULL, arr_bytes, pri_ent, vrf_buf)) ok = 0;
    if (ok && !ufs_write_verified(lun->bio, 1ULL, 4096u, pri_hdr, vrf_buf)) ok = 0;

    bs->free_pool(work);
    return ok;
}

/* ==================== Entry Point ==================== */

efi_status EFIAPI efi_main(efi_handle image, efi_system_table *st) {
    efi_boot_services *bs = st->bs;
    static const efi_guid gop_guid = EFI_GOP_GUID;
    efi_gop *gop = NULL;

    /* Prepare 4K-aligned DMA buffer (10 pages = 40 KiB) */
    uint64_t dma_phys = 0;
    if (!EFI_ERROR(bs->allocate_pages(AllocateAnyPages, EfiLoaderData, 10u, &dma_phys)) && dma_phys) {
        g_dma_buf = (uint8_t *)(uintptr_t)dma_phys;
        memset(g_dma_buf, 0, 10u * 4096u);
    }

    probe_ufs_luns(bs);

    if (!EFI_ERROR(bs->locate_protocol(&gop_guid, NULL, (void **)&gop)) &&
        gop && gop->mode && gop->mode->info && gop->mode->fb_base &&
        gop->mode->info->width == UI_SCREEN_W && gop->mode->info->height == UI_SCREEN_H) {
        g_fb = (uint32_t *)(uintptr_t)gop->mode->fb_base;
        g_fb_stride_px = gop->mode->info->pixels_per_scanline ? gop->mode->info->pixels_per_scanline : UI_SCREEN_W;
        size_t fb_bytes = (size_t)UI_SCREEN_W * UI_SCREEN_H * 4u;
        if (!EFI_ERROR(bs->allocate_pool(EfiLoaderData, fb_bytes, (void **)&g_bb)) &&
            !EFI_ERROR(bs->allocate_pool(EfiLoaderData, fb_bytes, (void **)&g_bg)) &&
            g_bb && g_bg) {
            g_has_gop = 1;
            init_bg_cache();
        }
    }

    int sel = 0; /* Default: iOS 16.5 */
    int keys_ok = spmi_init();

    if (g_has_gop) {
        const int total_ms = 5000;
        int remaining_ms = total_ms;
        int countdown_active = 1;

        render_full_ui(sel, g_active_slot, countdown_active, remaining_ms, total_ms, NULL, 0);

        /* Wait up to 500ms if user is still holding a button at handoff */
        if (keys_ok) {
            for (int w = 0; w < 50 && spmi_sample_keys() != 0u; w++) {
                bs->stall(10000);
            }
        }

        uint32_t stable = 0u, cand = 0u, pending = 0u;
        int ticks = 0;
        for (;;) {
            if (keys_ok) {
                uint32_t cur = spmi_sample_keys();
                if (cur != cand) {
                    cand = cur;
                    pending = 1u;
                } else if (pending && ++pending >= 2u) {
                    uint32_t pressed = (cur ^ stable) & cur;
                    stable = cur;
                    pending = 0u;

                    if (pressed & 6u) { /* Vol+ (2) or Vol- (4) */
                        countdown_active = 0;
                        if (pressed & 2u) sel = (sel + 3) & 3; /* Vol+ up */
                        else sel = (sel + 1) & 3;              /* Vol- down */
                        render_full_ui(sel, g_active_slot, countdown_active, remaining_ms, total_ms, NULL, 0);
                    }
                    if (pressed & 1u) { /* Power confirms */
                        countdown_active = 0;
                        if (sel == 0) {
                            render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_ios, 0);
                            break;
                        } else if (sel == 2) {
                            render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_fb, 0);
                            mz_set_reboot_reason_sdam2(1);
                            bs->stall(50000);
                            mz_psci_terminal(0);
                        } else if (sel == 3) {
                            render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_off, 0);
                            bs->stall(150000);
                            mz_psci_terminal(1);
                        } else if (sel == 1) {
                            if (!g_has_unixnu) {
                                render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_nosplit, 1);
                                bs->stall(2200000);
                                render_full_ui(sel, g_active_slot, 0, 0, total_ms, NULL, 0);
                            } else {
                                render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_flyme, 0);
                                if (switch_lun_gpt_to_slot(&g_lun4, 0, bs) &&
                                    switch_lun_gpt_to_slot(&g_lun0, 0, bs) &&
                                    set_ufs_boot_lu(bs, 1u)) {
                                    mz_set_reboot_reason_sdam2(0);
                                    bs->stall(50000);
                                    mz_psci_terminal(0);
                                } else {
                                    render_full_ui(sel, g_active_slot, 0, 0, total_ms, &spr_st_err, 1);
                                    bs->stall(2500000);
                                    render_full_ui(sel, g_active_slot, 0, 0, total_ms, NULL, 0);
                                }
                            }
                        }
                    }
                }
            }

            if (countdown_active) {
                remaining_ms -= 10;
                if (remaining_ms <= 0) {
                    render_full_ui(0, g_active_slot, 0, 0, total_ms, &spr_st_ios, 0);
                    break;
                }
                if ((++ticks % 4) == 0) { /* ~25 FPS smooth progress bar */
                    render_countdown_area(1, remaining_ms, total_ms);
                    flush_rows_to_fb(UI_CNT_Y - 4, UI_PBAR_Y + UI_PBAR_H + 8);
                }
            }
            bs->stall(10000);
        }
    }

    /* Cleanly hand off to DarwinBoot ("native.dboot") */
    uint32_t dboot_sz = 0;
    const uint8_t *dboot = mz_find_payload("native.dboot", &dboot_sz);
    if (!dboot || !dboot_sz) {
        if (g_has_gop) {
            render_full_ui(0, g_active_slot, 0, 0, 5000, &spr_st_err, 1);
            for (;;) bs->stall(1000000);
        }
        return EFI_ERROR_BIT | 14;
    }

    /* Seamless handoff: #070a12 backdrop + centered 480x8 progress bar (initial 16px fill) */
    if (g_has_gop) {
        const size_t total_px = (size_t)UI_SCREEN_W * UI_SCREEN_H;
        for (size_t i = 0; i < total_px; i++) {
            g_bb[i] = 0xff070a12u;
        }
        const int bar_w = 480, bar_h = 8, init_px = 16;
        const int bar_x = (UI_SCREEN_W - bar_w) / 2;
        const int bar_y = (UI_SCREEN_H - bar_h) / 2;
        for (int dy = 0; dy < bar_h; dy++) {
            uint32_t *row = g_bb + (size_t)(bar_y + dy) * UI_SCREEN_W + bar_x;
            for (int dx = 0; dx < bar_w; dx++) {
                row[dx] = (dx < init_px) ? 0xff52a8ffu : 0xff1c2638u;
            }
        }
        flush_rows_to_fb(0, UI_SCREEN_H);
        if (*(volatile uint32_t *)(uintptr_t)0xf3400000u == 0x364c5a4du) {
            *(volatile uint32_t *)(uintptr_t)0xf340000cu = 481u;
            __asm__ volatile("dsb sy" ::: "memory");
        }
    }

    if (g_bb) bs->free_pool(g_bb);
    if (g_bg) bs->free_pool(g_bg);
    if (g_dma_buf) bs->free_pages(dma_phys, 10u);

    efi_handle dboot_img = NULL;
    efi_status s = bs->load_image(0, image, NULL, (void *)(uintptr_t)dboot, dboot_sz, &dboot_img);
    if (!EFI_ERROR(s)) s = bs->start_image(dboot_img, NULL, NULL);
    return s;
}
