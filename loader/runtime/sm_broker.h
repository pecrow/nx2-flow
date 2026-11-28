#pragma once
#include <stdint.h>

static inline int nx2_sm_broker_retry(uint32_t result, int forced, const char *name) {
    return result == 0x1015 && !forced && name[0] == 'n' && name[1] == 'v' && name[2] == 'd' && name[3] == 'r' && name[4] == 'v' && !name[5];
}

static inline void nx2_sm_broker_request(uint8_t *m) {
    for (unsigned k = 0; k < 0x100; k++) m[k] = 0;
    m[0] = 4, m[4] = 8;
    m[0x10] = 'S', m[0x11] = 'F', m[0x12] = 'C', m[0x13] = 'I';
    m[0x18] = 1;
    m[0x20] = 'n', m[0x21] = 'v', m[0x22] = 'd', m[0x23] = 'r', m[0x24] = 'v';
}

static inline void nx2_sm_service_reply(uint8_t *m, uint32_t handle, int cmif) {
    for (unsigned k = 0; k < 0x100; k++) m[k] = 0;
    m[4] = cmif ? 8 : 1, m[7] = 0x80;
    m[8] = 1u << 5;
    for (unsigned k = 0; k < 4; k++) m[12 + k] = (uint8_t)(handle >> (8 * k));
    if (cmif) m[0x10] = 'S', m[0x11] = 'F', m[0x12] = 'C', m[0x13] = 'O';
}
