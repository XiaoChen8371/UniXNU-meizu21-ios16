/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PMIC GLINK read protocol. Property IDs/units follow the pinned MiCode houji
 * driver; message framing follows UniXNU-sheng. No charger SET operation. */
#ifndef MEIZU21_BATTMGR_H
#define MEIZU21_BATTMGR_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {
    Meizu21BmCapacity, Meizu21BmPresent, Meizu21BmStatus, Meizu21BmUsbOnline,
    Meizu21BmVoltage, Meizu21BmTemperature, Meizu21BmCurrent,
    Meizu21BmCharge, Meizu21BmFull, Meizu21BmDesign, Meizu21BmCycles, Meizu21BmFields
};
#define MEIZU21_BM_REQUIRED ((1u << Meizu21BmCapacity) | (1u << Meizu21BmPresent) | (1u << Meizu21BmStatus) | (1u << Meizu21BmUsbOnline))
#define MEIZU21_BM_OWNER 32778u
#define MEIZU21_BM_REQUEST_BYTES 24u
#define MEIZU21_BM_FRESH_MS 15000u
enum {Meizu21BmIgnored=0, Meizu21BmAnswer=1, Meizu21BmCycleDone=2, Meizu21BmNotification=4};
typedef struct {
    int32_t value[Meizu21BmFields], pending[Meizu21BmFields];
    uint32_t valid, pending_valid, cursor;
    uint64_t sampled_ms, pending_first_ms;
    uint8_t active, awaiting;
    uint32_t responses, errors, ignored, timeouts, cycles, notifications;
} Meizu21Battmgr;
void meizu21_battmgr_init(Meizu21Battmgr *b);
/* A new cycle is refused while one is active. Old readings are never mixed
 * with new replies to manufacture a complete cycle. */
int meizu21_battmgr_begin(Meizu21Battmgr *b);
uint32_t meizu21_battmgr_request(Meizu21Battmgr *b, uint8_t out[MEIZU21_BM_REQUEST_BYTES]);
/* Register notifications only, without changing charge/current settings. */
uint32_t meizu21_battmgr_subscribe(uint8_t out[28]);
int meizu21_battmgr_receive(Meizu21Battmgr *b, const uint8_t *data, uint32_t length, uint64_t now_ms);
int meizu21_battmgr_timeout(Meizu21Battmgr *b, uint64_t now_ms);
/* A timed-out optional property must not be requested again in this channel
 * generation: the wire format has no transaction ID for a delayed reply. */
int meizu21_battmgr_skip_optional(Meizu21Battmgr *b, uint64_t now_ms);
void meizu21_battmgr_disconnect(Meizu21Battmgr *b);
int meizu21_battmgr_fresh(const Meizu21Battmgr *b, uint64_t now_ms);
#ifdef __cplusplus
}
#endif
#endif
