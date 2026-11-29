/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MEIZU21_FIRMWARE_H
#define MEIZU21_FIRMWARE_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* ADSP worker only. Read the device's own modem_a, never a host-supplied or
 * alternate-slot image. The two permitted names are adsp and adsp_dtb. */
int meizu21_fw_open(const char *name, void **handle, uint64_t *size);
int meizu21_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void meizu21_fw_close(void *handle);
/* UFS transport: nonzero success, no writes. Each request stays in the
 * validated modem_a partition, with at most 32 4-KiB blocks per transfer. */
int meizu21_modem_partition(uint64_t *blocks);
int meizu21_modem_read(uint64_t relative_lba, uint32_t blocks, void *to);
void meizu21_modem_status(unsigned *stage, uint32_t *result, uint32_t *sense);
/* D153: the rawdump partition (LUN 0), read only, and files of the FAT volume on it */
int meizu21_rawdump_partition(uint64_t *blocks);
int meizu21_rawdump_read(uint64_t relative_lba, uint32_t blocks, void *to);
int meizu21_raw_stat(const char *path, uint64_t *size);
int meizu21_raw_read_path(const char *path, uint64_t offset, void *to, size_t length);
#ifdef __cplusplus
}
#endif
#endif
