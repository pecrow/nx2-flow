#if defined(NX2_LOADER) && defined(__SWITCH2__) && defined(NX2_NVDRV_BROKER)
#include <kaihen.h>

#include "nx2.h"

u32 nx2_sm_broker;

void nx2_sm_broker_start(void) {
    Service ro = {0}, hen = {0};
    Handle broker = INVALID_HANDLE;
    const char *step = "ldr:ro override";
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) {
        step = "HEN homebrew session";
        rc = kaihenOpenHomebrewSession(&ro, &hen);
    }
    if (R_SUCCEEDED(rc)) {
        step = "HEN service-manager session";
        rc = henGetServiceManager(&hen, &broker);
    }
    serviceClose(&hen);
    if (R_FAILED(rc) || broker == INVALID_HANDLE) {
        if (broker != INVALID_HANDLE) svcCloseHandle(broker);
        nx2_log("[broker] kaiHEN service-manager unavailable at %s: result %x, handle %x; nvdrv requests keep the host's permissions\n", step, (u64)rc, (u64)broker);
        return;
    }
    nx2_sm_broker = broker;
    nx2_log("[broker] private kaiHEN service-manager session ready (handle %x): nvdrv permission denials will be retried\n", (u64)broker);
}

void nx2_sm_broker_close(void) {
    if (nx2_sm_broker) svcCloseHandle(nx2_sm_broker), nx2_sm_broker = 0;
}
#endif
