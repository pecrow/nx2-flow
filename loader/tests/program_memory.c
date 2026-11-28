#include <assert.h>
#include <stdio.h>

#include "../runtime/program_memory.h"

int main(void) {
    const uint64_t heap = 8992ull << 20, modules = 70ull << 20;
    const uint64_t used = nx2_program_memory(85ull << 20, modules);
    assert(used == modules);
    assert(used < (85ull << 20));
    assert(nx2_program_memory(128ull << 20, modules) == modules);
    assert(nx2_program_memory(250ull << 20, modules) == NX2_PROGRAM_MEMORY_DEFAULT);
    assert(nx2_program_memory(0, modules) == NX2_PROGRAM_MEMORY_DEFAULT);
    assert(nx2_program_memory(85ull << 20, 85ull << 20) == NX2_PROGRAM_MEMORY_DEFAULT);
    assert(nx2_program_memory(85ull << 20, 90ull << 20) == NX2_PROGRAM_MEMORY_DEFAULT);
    assert(nx2_program_memory(85ull << 20, 0) == NX2_PROGRAM_MEMORY_DEFAULT);
    assert(nx2_reported_memory(heap, used, 0, 6) - nx2_reported_memory(heap, used, 0, 7) == heap);
    assert(nx2_reported_memory(heap, used, 0, 21) - nx2_reported_memory(heap, used, 0, 22) == heap);
    assert(nx2_reported_memory(heap, NX2_PROGRAM_MEMORY_DEFAULT, 0, 6) == (9120ull << 20));
    // Two-step SetHeapSize (3072 MB initial + grow by Total - Used) must land on heap_max, not 3072 + heap_max.
    const uint64_t s1_limit = 5676ull << 20, step1 = 3072ull << 20;
    const uint64_t rem = nx2_reported_memory(s1_limit, used, step1, 21) - nx2_reported_memory(s1_limit, used, step1, 22);
    assert(step1 + rem == s1_limit);
    assert(nx2_reported_memory(s1_limit, used, s1_limit, 22) - s1_limit == used);
    // Guest HeapRegionAddress / HeapRegionSize offset past host portion.
    assert(nx2_guest_heap_region(0x5100000000ull, 542ull << 20, 4) == 0x5100000000ull + (542ull << 20));
    assert(nx2_guest_heap_region(6400ull << 20, 542ull << 20, 5) == (5858ull << 20));
    assert(nx2_guest_heap_region(256ull << 20, 542ull << 20, 5) == 0);
    // nnCompatThin subtracts 512 MiB static + 3072 MiB compat heap: adding 512 MiB keeps Used positive.
    const uint64_t cprog = nx2_compat_program_memory(0x43b9000ull, 1);
    assert(nx2_reported_memory(s1_limit, cprog, step1, 22) - (step1 + NX2_COMPAT_NSS_STATIC_MEMORY) == 0x43b9000ull);
    // Live heap limit: clamp without `apart` when host system resource is 0.
    assert(nx2_live_heap_limit(8992ull << 20, 8536ull << 20, 1750ull << 20, 64ull << 20, 48ull << 20) == (8992ull << 20));
    assert(nx2_live_heap_limit(8992ull << 20, 5752ull << 20, 1750ull << 20, 64ull << 20, 16ull << 20) == (7438ull << 20));
    assert(nx2_live_heap_limit(8992ull << 20, 5752ull << 20, 1750ull << 20, 64ull << 20, 0) == (5688ull << 20));
    assert(nx2_live_heap_limit(8992ull << 20, 8532ull << 20, 1750ull << 20, 64ull << 20, 0) == (8468ull << 20));
    puts("Program memory regression checks passed");
    return 0;
}
