/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * One-shot UEFI LUN 0 GPT splitter for Meizu 21 (SM8650).
 * Invoked as "native.loader" by Meizu21XnuLoader.efi after UFSDxe & GOP init;
 * validates live primary + backup GPT on LUN 0, splits 'userdata' in-place
 * to add 1 MiB-aligned 100 GiB 'unixnu', performs byte-for-byte write readback
 * plus full pair re-validation, shows solid color status, and reboots to Fastboot.
 */
#include "efi.h"
#include "meizu_ab_gpt.h"
#include "meizu_gpt_split.h"

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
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

/* Patchable binary config block so flashing tools can set desired iOS GiB
 * (80..350 GiB, default 100 GiB) without recompiling MeizuGptSplitter.efi. */
struct mz_split_cfg {
    char magic[8];
    uint32_t ios_gib;
    uint32_t reserved;
};
static const volatile struct mz_split_cfg g_mz_split_cfg = {
    { 'M', 'Z', 'S', 'P', 'C', 'F', 'G', '1' },
    100u,
    0u
};

static uint32_t *g_fb = NULL;
static uint32_t g_fb_w = 0;
static uint32_t g_fb_h = 0;
static uint32_t g_fb_stride = 0;
static int g_has_gop = 0;

static void fill_screen(uint32_t bg_argb, int bar_count) {
    if (!g_has_gop || !g_fb || g_fb_w == 0u || g_fb_h == 0u) return;
    for (uint32_t y = 0; y < g_fb_h; y++) {
        uint32_t *row = g_fb + (size_t)y * g_fb_stride;
        for (uint32_t x = 0; x < g_fb_w; x++) {
            row[x] = bg_argb;
        }
    }
    if (bar_count > 0) {
        if (bar_count > 10) bar_count = 10;
        uint32_t bar_h = 24u;
        uint32_t step = 48u;
        uint32_t total_h = (uint32_t)bar_count * step - (step - bar_h);
        uint32_t y0 = (g_fb_h > total_h) ? ((g_fb_h - total_h) / 2u) : 0u;
        uint32_t x0 = g_fb_w / 5u;
        uint32_t x1 = g_fb_w - x0;
        for (int b = 0; b < bar_count; b++) {
            uint32_t by0 = y0 + (uint32_t)b * step;
            uint32_t by1 = by0 + bar_h;
            if (by1 > g_fb_h) by1 = g_fb_h;
            for (uint32_t y = by0; y < by1; y++) {
                uint32_t *row = g_fb + (size_t)y * g_fb_stride;
                for (uint32_t x = x0; x < x1; x++) {
                    row[x] = 0xffffffffu;
                }
            }
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void con_log(efi_system_table *st, const char16 *msg) {
    if (st && st->con_out && st->con_out->output_string) {
        st->con_out->output_string(st->con_out, msg);
    }
}

static int ufs_read_checked(efi_block_io *bio, uint64_t lba, uint64_t bytes, uint8_t *io_buf, void *dst) {
    efi_status s = bio->read_blocks(bio, bio->media->media_id, lba, bytes, io_buf);
    if (EFI_ERROR(s)) return 0;
    if (dst && dst != io_buf) {
        memcpy(dst, io_buf, (size_t)bytes);
    }
    return 1;
}

static int ufs_write_verified(efi_block_io *bio, uint64_t lba, uint64_t bytes,
                              const void *src, uint8_t *io_buf, uint8_t *vrf_buf) {
    memcpy(io_buf, src, (size_t)bytes);
    efi_status s = bio->write_blocks(bio, bio->media->media_id, lba, bytes, io_buf);
    if (EFI_ERROR(s)) return 0;
    bio->flush_blocks(bio);
    s = bio->read_blocks(bio, bio->media->media_id, lba, bytes, vrf_buf);
    if (EFI_ERROR(s)) return 0;
    return memcmp(vrf_buf, src, (size_t)bytes) == 0;
}

static void reboot_to_bootloader(efi_system_table *st) {
    static const char16 fb_arg[] = {'b','o','o','t','l','o','a','d','e','r',0};
    st->rt->reset_system(1 /* EfiResetWarm */, 0, sizeof(fb_arg), (void *)fb_arg);
    st->rt->reset_system(0 /* EfiResetCold */, 0, sizeof(fb_arg), (void *)fb_arg);
    for (;;) st->bs->stall(1000000);
}

efi_status EFIAPI efi_main(efi_handle image, efi_system_table *st) {
    (void)image;
    efi_boot_services *bs = st->bs;
    static const efi_guid gop_guid = EFI_GOP_GUID;
    static const efi_guid blk_guid = EFI_BLOCK_IO_GUID;

    efi_gop *gop = NULL;
    if (!EFI_ERROR(bs->locate_protocol(&gop_guid, NULL, (void **)&gop)) &&
        gop && gop->mode && gop->mode->info && gop->mode->fb_base &&
        gop->mode->info->width > 0u && gop->mode->info->height > 0u) {
        g_fb = (uint32_t *)(uintptr_t)gop->mode->fb_base;
        g_fb_w = gop->mode->info->width;
        g_fb_h = gop->mode->info->height;
        g_fb_stride = gop->mode->info->pixels_per_scanline ? gop->mode->info->pixels_per_scanline : g_fb_w;
        g_has_gop = 1;
    }

    /* Blue: start / probing LUN 0 */
    fill_screen(0xff1d4ed8u, 0);
    con_log(st, L"[MeizuGptSplitter] Probing LUN 0...\r\n");

    uint64_t dma_phys = 0, work_phys = 0;
    if (EFI_ERROR(bs->allocate_pages(AllocateAnyPages, EfiLoaderData, 16u, &dma_phys)) || !dma_phys ||
        EFI_ERROR(bs->allocate_pages(AllocateAnyPages, EfiLoaderData, 12u, &work_phys)) || !work_phys) {
        fill_screen(0xffef4444u, 1);
        con_log(st, L"[MeizuGptSplitter] ERR 1: allocate_pages failed\r\n");
        bs->stall(4000000);
        reboot_to_bootloader(st);
    }

    uint8_t *io_buf  = (uint8_t *)(uintptr_t)dma_phys;
    uint8_t *vrf_buf = io_buf + 32768u;
    uint8_t *work    = (uint8_t *)(uintptr_t)work_phys;
    memset(io_buf, 0, 16u * 4096u);
    memset(work, 0, 12u * 4096u);

    uint8_t *pri_hdr = work;
    uint8_t *pri_ent = work + 4096u;
    uint8_t *bak_hdr = work + 20480u;
    uint8_t *bak_ent = work + 24576u;

    efi_handle *handles = NULL;
    uint64_t hcount = 0;
    if (EFI_ERROR(bs->locate_handle_buffer(ByProtocol, &blk_guid, NULL, &hcount, &handles)) || !handles) {
        fill_screen(0xffef4444u, 2);
        con_log(st, L"[MeizuGptSplitter] ERR 2: locate_handle_buffer failed\r\n");
        bs->stall(4000000);
        reboot_to_bootloader(st);
    }

    efi_block_io *lun0_bio = NULL;
    uint64_t lun0_bak_lba = 0;
    uint64_t lun0_bak_elba = 0;
    uint32_t lun0_cnt = 0;
    uint32_t lun0_arr_bytes = 0;

    for (uint64_t i = 0; i < hcount; i++) {
        efi_block_io *bio = NULL;
        if (EFI_ERROR(bs->handle_protocol(handles[i], &blk_guid, (void **)&bio)) || !bio || !bio->media) continue;
        if (bio->media->logical || !bio->media->present || bio->media->block_size != 4096u) continue;
        if (bio->media->last_block < 64ULL) continue;

        if (!ufs_read_checked(bio, 1ULL, 4096u, io_buf, pri_hdr)) continue;
        uint32_t pcnt = 0, pesz = 0;
        uint64_t pelba = 0, palt = 0;
        if (mz_gpt_validate_header(pri_hdr, 1ULL, &pcnt, &pesz, &pelba, &palt) != 0) continue;
        if (pelba != 2ULL) continue;
        uint32_t arr_bytes = ((pcnt * pesz + 4095u) / 4096u) * 4096u;
        if (arr_bytes > 16384u) continue;
        if (!ufs_read_checked(bio, 2ULL, arr_bytes, io_buf, pri_ent)) continue;

        uint64_t cand_bak_lba = bio->media->last_block;
        uint32_t bcnt = 0, besz = 0;
        uint64_t belba = 0, balt = 0;
        int bak_ok = ufs_read_checked(bio, cand_bak_lba, 4096u, io_buf, bak_hdr) &&
                     (mz_gpt_validate_header(bak_hdr, cand_bak_lba, &bcnt, &besz, &belba, &balt) == 0);
        if (!bak_ok && palt != cand_bak_lba && palt <= bio->media->last_block && palt > 64ULL) {
            cand_bak_lba = palt;
            bak_ok = ufs_read_checked(bio, cand_bak_lba, 4096u, io_buf, bak_hdr) &&
                     (mz_gpt_validate_header(bak_hdr, cand_bak_lba, &bcnt, &besz, &belba, &balt) == 0);
        }
        if (!bak_ok) continue;
        if (!ufs_read_checked(bio, belba, arr_bytes, io_buf, bak_ent)) continue;

        uint32_t vcnt = 0;
        uint64_t vbelba = 0;
        if (mz_gpt_validate_pair(pri_hdr, pri_ent, bak_hdr, bak_ent, cand_bak_lba, &vcnt, &vbelba) != 0) continue;

        if (mz_gpt_has_partition(pri_ent, vcnt, "userdata") && mz_gpt_has_partition(pri_ent, vcnt, "misc")) {
            lun0_bio = bio;
            lun0_bak_lba = cand_bak_lba;
            lun0_bak_elba = vbelba;
            lun0_cnt = vcnt;
            lun0_arr_bytes = arr_bytes;
            break;
        }
    }
    bs->free_pool(handles);

    if (!lun0_bio) {
        fill_screen(0xffef4444u, 3);
        con_log(st, L"[MeizuGptSplitter] ERR 3: LUN 0 not found\r\n");
        bs->stall(4000000);
        reboot_to_bootloader(st);
    }
    if (lun0_bio->media->read_only) {
        fill_screen(0xffef4444u, 4);
        con_log(st, L"[MeizuGptSplitter] ERR 4: LUN 0 read-only\r\n");
        bs->stall(4000000);
        reboot_to_bootloader(st);
    }

    struct mz_gpt_split_info info;
    memset(&info, 0, sizeof(info));
    uint32_t target_ios_gib = g_mz_split_cfg.ios_gib;
    if (target_ios_gib < 80u || target_ios_gib > 350u) target_ios_gib = 100u;
    int rc = mz_gpt_split_userdata_for_unixnu(pri_hdr, pri_ent, bak_hdr, bak_ent,
                                              lun0_bak_lba, target_ios_gib, &info);
    if (rc == 1) {
        /* Cyan: already split */
        fill_screen(0xff06b6d4u, 0);
        con_log(st, L"[MeizuGptSplitter] unixnu already exists (idempotent), returning to Fastboot\r\n");
        bs->stall(1500000);
        bs->free_pages(dma_phys, 16u);
        bs->free_pages(work_phys, 12u);
        reboot_to_bootloader(st);
    }
    if (rc < 0) {
        fill_screen(0xffef4444u, 5);
        con_log(st, L"[MeizuGptSplitter] ERR 5: in-memory split check failed\r\n");
        bs->stall(4000000);
        bs->free_pages(dma_phys, 16u);
        bs->free_pages(work_phys, 12u);
        reboot_to_bootloader(st);
    }

    /* Amber: writing backup & primary GPT */
    fill_screen(0xfff59e0bu, 0);
    con_log(st, L"[MeizuGptSplitter] Writing split GPT (backup -> primary)...\r\n");

    int wr_ok = 1;
    if (!ufs_write_verified(lun0_bio, lun0_bak_elba, lun0_arr_bytes, bak_ent, io_buf, vrf_buf)) wr_ok = 0;
    if (wr_ok && !ufs_write_verified(lun0_bio, lun0_bak_lba, 4096u, bak_hdr, io_buf, vrf_buf)) wr_ok = 0;
    if (wr_ok && !ufs_write_verified(lun0_bio, 2ULL, lun0_arr_bytes, pri_ent, io_buf, vrf_buf)) wr_ok = 0;
    if (wr_ok && !ufs_write_verified(lun0_bio, 1ULL, 4096u, pri_hdr, io_buf, vrf_buf)) wr_ok = 0;

    if (!wr_ok) {
        fill_screen(0xffef4444u, 6);
        con_log(st, L"[MeizuGptSplitter] ERR 6: write/verify mismatch\r\n");
        bs->stall(4000000);
        bs->free_pages(dma_phys, 16u);
        bs->free_pages(work_phys, 12u);
        reboot_to_bootloader(st);
    }

    /* Fresh full readback into work buffer and pair validation */
    memset(work, 0, 12u * 4096u);
    uint32_t vcnt2 = 0;
    uint64_t vbelba2 = 0;
    int rb_ok = ufs_read_checked(lun0_bio, 1ULL, 4096u, io_buf, pri_hdr) &&
                ufs_read_checked(lun0_bio, 2ULL, lun0_arr_bytes, io_buf, pri_ent) &&
                ufs_read_checked(lun0_bio, lun0_bak_lba, 4096u, io_buf, bak_hdr) &&
                ufs_read_checked(lun0_bio, lun0_bak_elba, lun0_arr_bytes, io_buf, bak_ent) &&
                (mz_gpt_validate_pair(pri_hdr, pri_ent, bak_hdr, bak_ent, lun0_bak_lba, &vcnt2, &vbelba2) == 0) &&
                (vcnt2 == lun0_cnt) &&
                mz_gpt_has_partition(pri_ent, vcnt2, "unixnu") &&
                mz_gpt_has_partition(pri_ent, vcnt2, "userdata");

    if (!rb_ok) {
        fill_screen(0xffef4444u, 7);
        con_log(st, L"[MeizuGptSplitter] ERR 7: post-write full readback validation failed\r\n");
        bs->stall(4000000);
        bs->free_pages(dma_phys, 16u);
        bs->free_pages(work_phys, 12u);
        reboot_to_bootloader(st);
    }

    /* Bright Green: success */
    fill_screen(0xff10b981u, 0);
    con_log(st, L"[MeizuGptSplitter] SUCCESS: LUN 0 split & verified. Rebooting to Fastboot...\r\n");
    bs->stall(1500000);
    bs->free_pages(dma_phys, 16u);
    bs->free_pages(work_phys, 12u);
    reboot_to_bootloader(st);
    return 0;
}
