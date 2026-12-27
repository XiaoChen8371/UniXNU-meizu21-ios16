#ifndef MEIZU_GPT_SPLIT_H
#define MEIZU_GPT_SPLIT_H

#include "meizu_ab_gpt.h"

/* Linux filesystem data TypeGUID: 0FC63DAF-8483-4772-8E79-3D69D8477DE4 (LE) */
static const uint8_t MZ_LINUX_FS_TYPE_GUID[16] = {
    0xaf, 0x3d, 0xc6, 0x0f, 0x83, 0x84, 0x72, 0x47,
    0x8e, 0x79, 0x3d, 0x69, 0xd8, 0x47, 0x7d, 0xe4
};

/* Deterministic UniqueGUID = uuid5(NAMESPACE_DNS, "meizu21.unixnu.lun0.100g") (LE) */
static const uint8_t MZ_UNIXNU_UNIQ_GUID_100G[16] = {
    0xb7, 0x21, 0x00, 0x41, 0xe3, 0xd6, 0x1c, 0x58,
    0xad, 0x56, 0xbf, 0xd8, 0x01, 0xe8, 0xc4, 0xff
};

struct mz_gpt_split_info {
    uint32_t ud_idx;
    uint32_t unixnu_idx;
    uint64_t ud_start_lba;
    uint64_t ud_orig_end_lba;
    uint64_t ud_new_end_lba;
    uint64_t unixnu_start_lba;
    uint64_t unixnu_end_lba;
};

static inline void mz_gpt_put_le64(uint8_t *p, uint64_t v) {
    mz_gpt_put_le32(p, (uint32_t)(v & 0xffffffffu));
    mz_gpt_put_le32(p + 4, (uint32_t)((v >> 32) & 0xffffffffu));
}

/* Splits LUN 0 'userdata' in-place into 'userdata' + 1 MiB-aligned 'unixnu' (>= ios_gib).
 * Returns:
 *   0  on successful in-memory split (both GPT CRCs updated & re-validated)
 *   1  if 'unixnu' already exists (idempotent; input buffers left untouched)
 *  <0  on validation or safety check failure (input buffers left untouched)
 */
static int mz_gpt_split_userdata_for_unixnu(uint8_t *pri_hdr, uint8_t *pri_entries,
                                            uint8_t *bak_hdr, uint8_t *bak_entries,
                                            uint64_t disk_last_lba, uint32_t ios_gib,
                                            struct mz_gpt_split_info *out_info) {
    if (ios_gib < 80u || ios_gib > 350u) return -100;

    uint32_t cnt = 0;
    uint64_t bak_elba = 0;
    if (mz_gpt_validate_pair(pri_hdr, pri_entries, bak_hdr, bak_entries,
                             disk_last_lba, &cnt, &bak_elba) != 0) {
        return -101;
    }

    if (mz_gpt_has_partition(pri_entries, cnt, "unixnu")) {
        return 1;
    }
    if (!mz_gpt_has_partition(pri_entries, cnt, "misc")) {
        return -102;
    }

    int ud_idx = -1;
    int free_idx = -1;
    char name[40];
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = pri_entries + i * MZ_GPT_ENTRY_SIZE;
        if (mz_gpt_is_zero16(e)) {
            if (free_idx < 0) free_idx = (int)i;
            continue;
        }
        int nlen = mz_gpt_entry_ascii_name(e, name, sizeof(name));
        if (nlen >= 0 && mz_gpt_ascii_eq(name, "userdata")) {
            if (ud_idx >= 0) return -103;
            ud_idx = (int)i;
        }
    }
    if (ud_idx < 0) return -104;
    if (free_idx < 0) return -105;

    uint64_t first_u = mz_gpt_le64(pri_hdr + 40);
    uint64_t last_u  = mz_gpt_le64(pri_hdr + 48);
    uint8_t *ud_e    = pri_entries + (uint32_t)ud_idx * MZ_GPT_ENTRY_SIZE;
    uint64_t ud_fl   = mz_gpt_le64(ud_e + 32);
    uint64_t ud_ll   = mz_gpt_le64(ud_e + 40);
    if (ud_fl < first_u || ud_ll > last_u || ud_fl >= ud_ll) {
        return -106;
    }

    for (uint32_t j = 0; j < cnt; j++) {
        if ((int)j == ud_idx) continue;
        const uint8_t *e = pri_entries + j * MZ_GPT_ENTRY_SIZE;
        if (mz_gpt_is_zero16(e)) continue;
        uint64_t fl = mz_gpt_le64(e + 32);
        uint64_t ll = mz_gpt_le64(e + 40);
        if (fl > ll || !(ll < ud_fl || fl > ud_ll)) {
            return -107;
        }
        if (mz_gpt_eq(e + 16, MZ_UNIXNU_UNIQ_GUID_100G, 16)) {
            return -108;
        }
    }

    uint64_t ud_sectors = ud_ll - ud_fl + 1ULL;
    if (ud_sectors < 180ULL * 262144ULL) {
        return -109;
    }

    uint64_t ios_sectors_min = (uint64_t)ios_gib * 262144ULL;
    if (ud_ll + 1ULL <= ios_sectors_min) {
        return -110;
    }
    uint64_t unixnu_start = ((ud_ll + 1ULL - ios_sectors_min) / 256ULL) * 256ULL;
    uint64_t unixnu_end   = ud_ll;
    if (unixnu_start <= ud_fl) {
        return -110;
    }
    uint64_t new_ud_end = unixnu_start - 1ULL;
    if (new_ud_end - ud_fl + 1ULL < 64ULL * 262144ULL) {
        return -111;
    }
    if (unixnu_end - unixnu_start + 1ULL < 80ULL * 262144ULL) {
        return -112;
    }

    /* Update only userdata ending LBA */
    mz_gpt_put_le64(ud_e + 40, new_ud_end);

    /* Populate unixnu entry cleanly */
    uint8_t *ux_e = pri_entries + (uint32_t)free_idx * MZ_GPT_ENTRY_SIZE;
    for (uint32_t k = 0; k < MZ_GPT_ENTRY_SIZE; k++) ux_e[k] = 0u;
    for (int k = 0; k < 16; k++) ux_e[k] = MZ_LINUX_FS_TYPE_GUID[k];
    for (int k = 0; k < 16; k++) ux_e[16 + k] = MZ_UNIXNU_UNIQ_GUID_100G[k];
    mz_gpt_put_le64(ux_e + 32, unixnu_start);
    mz_gpt_put_le64(ux_e + 40, unixnu_end);
    mz_gpt_put_le64(ux_e + 48, 0ULL);
    static const char ux_name[] = "unixnu";
    for (int k = 0; k < 6; k++) {
        ux_e[56 + k * 2] = (uint8_t)ux_name[k];
        ux_e[56 + k * 2 + 1] = 0u;
    }

    /* Mirror entries to backup table and recompute CRCs */
    uint32_t arr_bytes = cnt * MZ_GPT_ENTRY_SIZE;
    for (uint32_t k = 0; k < arr_bytes; k++) {
        bak_entries[k] = pri_entries[k];
    }
    mz_gpt_update_crcs(pri_hdr, bak_hdr, pri_entries, cnt);

    uint32_t vcnt = 0;
    uint64_t vbelba = 0;
    if (mz_gpt_validate_pair(pri_hdr, pri_entries, bak_hdr, bak_entries,
                             disk_last_lba, &vcnt, &vbelba) != 0) {
        return -113;
    }

    if (out_info) {
        out_info->ud_idx = (uint32_t)ud_idx;
        out_info->unixnu_idx = (uint32_t)free_idx;
        out_info->ud_start_lba = ud_fl;
        out_info->ud_orig_end_lba = ud_ll;
        out_info->ud_new_end_lba = new_ud_end;
        out_info->unixnu_start_lba = unixnu_start;
        out_info->unixnu_end_lba = unixnu_end;
    }
    return 0;
}

#endif
