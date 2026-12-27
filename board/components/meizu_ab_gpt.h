#ifndef MEIZU_AB_GPT_H
#define MEIZU_AB_GPT_H

#include <stdint.h>
#include <stddef.h>

#define MZ_GPT_SECTOR_SIZE 4096u
#define MZ_GPT_MAX_ENTRIES 128u
#define MZ_GPT_ENTRY_SIZE  128u
#define MZ_GPT_MAX_PAIRS   64u

/* Qualcomm inactive A/B partition TypeGUID: 77036cd4-03d5-42bb-8ed1-37e5a88baa34 (LE) */
static const uint8_t MZ_AB_INACTIVE_GUID[16] = {
    0xd4, 0x6c, 0x03, 0x77, 0xd5, 0x03, 0xbb, 0x42,
    0x8e, 0xd1, 0x37, 0xe5, 0xa8, 0x8b, 0xaa, 0x34
};

static inline uint32_t mz_gpt_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t mz_gpt_le64(const uint8_t *p) {
    return (uint64_t)mz_gpt_le32(p) | ((uint64_t)mz_gpt_le32(p + 4) << 32);
}

static inline void mz_gpt_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t mz_gpt_crc32_hdr(const uint8_t *hdr, uint32_t hdr_size) {
    uint32_t c = ~0u;
    for (uint32_t i = 0; i < hdr_size; i++) {
        uint8_t b = (i >= 16u && i < 20u) ? 0u : hdr[i];
        c ^= b;
        for (uint32_t bit = 0; bit < 8u; bit++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static uint32_t mz_gpt_crc32(const uint8_t *data, uint32_t len) {
    uint32_t c = ~0u;
    for (uint32_t i = 0; i < len; i++) {
        c ^= data[i];
        for (uint32_t bit = 0; bit < 8u; bit++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static int mz_gpt_eq(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return 0;
    }
    return 1;
}

static int mz_gpt_is_zero16(const uint8_t *p) {
    uint8_t acc = 0;
    for (int i = 0; i < 16; i++) acc |= p[i];
    return acc == 0;
}

/* Extract ASCII name from UTF-16LE GPT entry name field (up to 35 chars). Returns length or -1 if non-ASCII. */
static int mz_gpt_entry_ascii_name(const uint8_t *entry, char *out, int cap) {
    int len = 0;
    for (int i = 0; i < 36; i++) {
        uint8_t lo = entry[56 + i * 2];
        uint8_t hi = entry[56 + i * 2 + 1];
        if (lo == 0 && hi == 0) {
            if (len < cap) out[len] = '\0';
            return len;
        }
        if (hi != 0 || lo < 0x20 || lo > 0x7e) return -1;
        if (len + 1 >= cap) return -1;
        out[len++] = (char)lo;
    }
    if (len < cap) out[len] = '\0';
    return len;
}

static int mz_gpt_ascii_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int mz_gpt_validate_header(const uint8_t *hdr, uint64_t expected_my_lba,
                                  uint32_t *out_count, uint32_t *out_entry_sz,
                                  uint64_t *out_entries_lba, uint64_t *out_alt_lba) {
    static const uint8_t sig[8] = {'E','F','I',' ','P','A','R','T'};
    if (!mz_gpt_eq(hdr, sig, 8)) return -1;
    uint32_t rev = mz_gpt_le32(hdr + 8);
    uint32_t hsz = mz_gpt_le32(hdr + 12);
    if (rev != 0x00010000u || hsz < 92u || hsz > MZ_GPT_SECTOR_SIZE) return -2;
    if (mz_gpt_crc32_hdr(hdr, hsz) != mz_gpt_le32(hdr + 16)) return -3;
    uint64_t my_lba = mz_gpt_le64(hdr + 24);
    uint64_t alt_lba = mz_gpt_le64(hdr + 32);
    uint64_t entries_lba = mz_gpt_le64(hdr + 72);
    uint32_t count = mz_gpt_le32(hdr + 80);
    uint32_t esz = mz_gpt_le32(hdr + 84);
    if (my_lba != expected_my_lba) return -4;
    if (count == 0u || count > MZ_GPT_MAX_ENTRIES || esz != MZ_GPT_ENTRY_SIZE) return -5;
    if (out_count) *out_count = count;
    if (out_entry_sz) *out_entry_sz = esz;
    if (out_entries_lba) *out_entries_lba = entries_lba;
    if (out_alt_lba) *out_alt_lba = alt_lba;
    return 0;
}

static int mz_gpt_validate_pair(const uint8_t *pri_hdr, const uint8_t *pri_entries,
                                const uint8_t *bak_hdr, const uint8_t *bak_entries,
                                uint64_t disk_last_lba, uint32_t *out_count, uint64_t *out_bak_entries_lba) {
    uint32_t pcnt = 0, pesz = 0, bcnt = 0, besz = 0;
    uint64_t p_elba = 0, p_alt = 0, b_elba = 0, b_alt = 0;
    int r = mz_gpt_validate_header(pri_hdr, 1ULL, &pcnt, &pesz, &p_elba, &p_alt);
    if (r != 0) return r;
    if (p_elba != 2ULL) return -10;
    uint32_t arr_bytes = pcnt * pesz;
    if (mz_gpt_crc32(pri_entries, arr_bytes) != mz_gpt_le32(pri_hdr + 88)) return -11;

    uint64_t bak_hdr_lba = (p_alt == disk_last_lba) ? p_alt : disk_last_lba;
    r = mz_gpt_validate_header(bak_hdr, bak_hdr_lba, &bcnt, &besz, &b_elba, &b_alt);
    if (r != 0) return r - 20;
    if (b_alt != 1ULL || bcnt != pcnt || besz != pesz) return -31;
    uint32_t ent_sectors = (arr_bytes + MZ_GPT_SECTOR_SIZE - 1u) / MZ_GPT_SECTOR_SIZE;
    uint64_t last_usable = mz_gpt_le64(pri_hdr + 48);
    if (b_elba <= last_usable || b_elba + ent_sectors > bak_hdr_lba) return -32;
    if (mz_gpt_crc32(bak_entries, arr_bytes) != mz_gpt_le32(bak_hdr + 88)) return -33;
    if (!mz_gpt_eq(pri_entries, bak_entries, arr_bytes)) return -34;

    if (out_count) *out_count = pcnt;
    if (out_bak_entries_lba) *out_bak_entries_lba = b_elba;
    return 0;
}

/* Returns 0 if Slot A is active, 1 if Slot B is active, <0 if unknown/error */
static int mz_gpt_detect_active_slot(const uint8_t *entries, uint32_t count) {
    int a_idx = -1, b_idx = -1;
    char name[40];
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = entries + i * MZ_GPT_ENTRY_SIZE;
        if (mz_gpt_is_zero16(e)) continue;
        if (mz_gpt_entry_ascii_name(e, name, sizeof(name)) < 0) continue;
        if (mz_gpt_ascii_eq(name, "boot_a")) a_idx = (int)i;
        else if (mz_gpt_ascii_eq(name, "boot_b")) b_idx = (int)i;
    }
    if (a_idx < 0 || b_idx < 0) return -1;
    uint8_t a_b6 = entries[a_idx * MZ_GPT_ENTRY_SIZE + 54];
    uint8_t b_b6 = entries[b_idx * MZ_GPT_ENTRY_SIZE + 54];
    int a_act = (a_b6 >> 2) & 1;
    int b_act = (b_b6 >> 2) & 1;
    if (a_act && !b_act) return 0;
    if (b_act && !a_act) return 1;
    uint8_t a_pri = a_b6 & 3u;
    uint8_t b_pri = b_b6 & 3u;
    if (a_pri > b_pri) return 0;
    if (b_pri > a_pri) return 1;
    return -2;
}

/* Returns 1 if a partition named target_name exists in GPT entries */
static int mz_gpt_has_partition(const uint8_t *entries, uint32_t count, const char *target_name) {
    char name[40];
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = entries + i * MZ_GPT_ENTRY_SIZE;
        if (mz_gpt_is_zero16(e)) continue;
        if (mz_gpt_entry_ascii_name(e, name, sizeof(name)) < 0) continue;
        if (mz_gpt_ascii_eq(name, target_name)) return 1;
    }
    return 0;
}

/* Switch all _a/_b pairs in GPT entries to target_slot (0=A, 1=B).
 * Keeps BOTH slots bootable (SUCCESSFUL=1, UNBOOTABLE=0) so fallback works cleanly.
 */
static int mz_ab_switch_entries(uint8_t *entries, uint32_t count, int target_slot, int *pairs_updated) {
    if (target_slot != 0 && target_slot != 1) return -1;
    int updated = 0;
    char names[MZ_GPT_MAX_ENTRIES][40];
    int nlen[MZ_GPT_MAX_ENTRIES];

    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = entries + i * MZ_GPT_ENTRY_SIZE;
        if (mz_gpt_is_zero16(e)) { nlen[i] = -1; continue; }
        nlen[i] = mz_gpt_entry_ascii_name(e, names[i], 40);
    }

    for (uint32_t i = 0; i < count; i++) {
        int li = nlen[i];
        if (li < 3) continue;
        if (names[i][li - 2] != '_' || names[i][li - 1] != 'a') continue;

        /* Find matching *_b */
        int b_idx = -1;
        for (uint32_t j = 0; j < count; j++) {
            int lj = nlen[j];
            if (lj != li) continue;
            if (names[j][lj - 2] != '_' || names[j][lj - 1] != 'b') continue;
            if (mz_gpt_eq(names[i], names[j], (size_t)(li - 2))) {
                b_idx = (int)j;
                break;
            }
        }
        if (b_idx < 0) continue;

        uint8_t *ea = entries + i * MZ_GPT_ENTRY_SIZE;
        uint8_t *eb = entries + (uint32_t)b_idx * MZ_GPT_ENTRY_SIZE;
        uint8_t *et = (target_slot == 0) ? ea : eb;
        uint8_t *eo = (target_slot == 0) ? eb : ea;

        /* Swap TypeGUIDs when target holds AB_INACTIVE_GUID or when pairing uefi_a/uefi_b.
         * Also handle the symmetrical reverse case (other holds AB_INACTIVE_GUID -> already active).
         */
        int is_uefi = (li == 6 && mz_gpt_eq(names[i], "uefi_a", 6));
        int t_inactive = mz_gpt_eq(et, MZ_AB_INACTIVE_GUID, 16);
        int o_inactive = mz_gpt_eq(eo, MZ_AB_INACTIVE_GUID, 16);
        int is_boot = (li == 6 && mz_gpt_eq(names[i], "boot_a", 6));

        if (t_inactive && !o_inactive) {
            for (int k = 0; k < 16; k++) {
                uint8_t tmp = et[k];
                et[k] = eo[k];
                eo[k] = tmp;
            }
        } else if (is_uefi) {
            /* uefi_a active GUID in ParBak is 400ffdcd-... (first bytes cd fd 0f 40) */
            static const uint8_t uefi_act[16] = {
                0xcd,0xfd,0x0f,0x40, 0xe0,0x22, 0xe7,0x47, 0x9a,0x23, 0xf1,0x6e,0xd9,0x38,0x23,0x88
            };
            if (mz_gpt_eq(eo, uefi_act, 16) && !mz_gpt_eq(et, uefi_act, 16)) {
                for (int k = 0; k < 16; k++) {
                    uint8_t tmp = et[k];
                    et[k] = eo[k];
                    eo[k] = tmp;
                }
            }
        }

        /* Attribute byte 6 (bits 48..55):
         * bit 0..1: Priority (3=highest, 2=fallback)
         * bit 2:    Active (0x04)
         * bit 3..5: Retry count (6 or 7)
         * bit 6:    Successful (0x40)
         * bit 7:    Unbootable (0x80)
         */
        uint8_t bt = et[54];
        uint8_t bo = eo[54];
        if ((bt & 0x43u) == 0u && (bo & 0x43u) == 0u) {
            /* LUN 0 style (erf_*, logo_*, vbmeta_system_*): simple ACTIVE bit */
            et[54] = 0x04u;
            eo[54] = 0x00u;
        } else {
            /* LUN 4 style: both slots kept bootable & successful */
            et[54] = is_boot ? 0x77u : 0x7fu;
            eo[54] = is_boot ? 0x72u : 0x7au;
        }
        updated++;
    }

    if (pairs_updated) *pairs_updated = updated;
    return 0;
}

static void mz_gpt_update_crcs(uint8_t *pri_hdr, uint8_t *bak_hdr, const uint8_t *entries, uint32_t count) {
    uint32_t arr_bytes = count * MZ_GPT_ENTRY_SIZE;
    uint32_t acrc = mz_gpt_crc32(entries, arr_bytes);
    mz_gpt_put_le32(pri_hdr + 88, acrc);
    mz_gpt_put_le32(bak_hdr + 88, acrc);

    uint32_t phsz = mz_gpt_le32(pri_hdr + 12);
    mz_gpt_put_le32(pri_hdr + 16, mz_gpt_crc32_hdr(pri_hdr, phsz));

    uint32_t bhsz = mz_gpt_le32(bak_hdr + 12);
    mz_gpt_put_le32(bak_hdr + 16, mz_gpt_crc32_hdr(bak_hdr, bhsz));
}

#endif
