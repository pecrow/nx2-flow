#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/sm_broker.h"

static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(void) {
    assert(nx2_sm_broker_retry(0x1015, 0, "nvdrv"));
    assert(!nx2_sm_broker_retry(0, 0, "nvdrv"));
    assert(!nx2_sm_broker_retry(0x1015, 1, "nvdrv"));
    assert(!nx2_sm_broker_retry(0x1015, 0, "nvdrv:a"));
    assert(!nx2_sm_broker_retry(0x1015, 0, "fsp-srv"));
    uint8_t m[0x100];
    memset(m, 0xff, sizeof m);
    nx2_sm_broker_request(m);
    assert(read32(m) == 4);
    assert(read32(m + 4) == 8);
    assert(read32(m + 8) == 0);
    assert(!memcmp(m + 0x10, "SFCI", 4));
    assert(read32(m + 0x18) == 1);
    assert(!memcmp(m + 0x20, "nvdrv\0\0\0", 8));
    const uint32_t handle = 0x12345678;
    nx2_sm_service_reply(m, handle, 0);
    assert(read32(m + 4) == (0x80000000u | 1));
    assert(read32(m + 8) == (1u << 5));
    assert(read32(m + 12) == handle);
    assert(read32(m + 16) == 0);
    nx2_sm_service_reply(m, handle, 1);
    assert(read32(m + 4) == (0x80000000u | 8));
    assert(read32(m + 8) == (1u << 5));
    assert(read32(m + 12) == handle);
    assert(!memcmp(m + 16, "SFCO", 4));
    assert(read32(m + 24) == 0);
    for (unsigned k = 32; k < sizeof m; k++) assert(m[k] == 0);
    puts("SM broker IPC regression checks passed");
    return 0;
}
