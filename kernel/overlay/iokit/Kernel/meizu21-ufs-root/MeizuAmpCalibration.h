// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MEIZU21_AMP_CALIBRATION_H
#define MEIZU21_AMP_CALIBRATION_H

#include <stddef.h>
#include <stdint.h>

struct MeizuAmpCalibration {
    uint32_t receiver;
    uint32_t speaker;
};

// Flyme stores two ASCII triples [valid, CAL_R + 1, CAL_R], receiver first.
// Accept only a complete NUL-terminated record and publish both values together.
static inline bool meizu21ParseAmpCalibration(const uint8_t *data, size_t size,
                                               MeizuAmpCalibration &out) {
    const uint32_t maxWord = 0xffffff;
    uint32_t fields[6] = {};
    size_t pos = 0;
    for (unsigned i = 0; i < 6; ++i) {
        const size_t start = pos;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
            const unsigned digit = data[pos++] - '0';
            if (pos - start > 8 || fields[i] > (maxWord - digit) / 10)
                return false;
            fields[i] = fields[i] * 10 + digit;
        }
        if (pos == start || pos == size || data[pos++] != (i == 5 ? '\0' : ' '))
            return false;
    }
    if (fields[0] != 1 || fields[3] != 1 || !fields[2] || !fields[5] ||
        fields[1] != fields[2] + 1 || fields[4] != fields[5] + 1)
        return false;
    out = {fields[2], fields[5]};
    return true;
}

#endif
