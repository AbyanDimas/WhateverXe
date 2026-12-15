#include <cassert>
#include "kern_tgl_hangfix.hpp"

int main() {
    using namespace TGLHangFixPolicy;

    // 1. Semaphore watchdog requires enabled ring + bit 0x400 + unchanging ACTHD >= threshold.
    SemEngineState eng {kRcsBase, 0, 0, 0, 0, 0, 0, 0};
    // First observation at 0x1000 records baseline ACTHD without counting stall time yet.
    assert(!stepSemaphoreWatch(eng, kRingEnableBit | kRingWaitSemaphoreBit, 0x1000U, 500, 1000));
    assert(eng.stuckMs == 0);
    // Second observation at same ACTHD accumulates 500 ms.
    assert(!stepSemaphoreWatch(eng, kRingEnableBit | kRingWaitSemaphoreBit, 0x1000U, 500, 1000));
    assert(eng.stuckMs == 500);
    // Progressing ACTHD to 0x1040 resets stall counter even if bit 0x400 is still set.
    assert(!stepSemaphoreWatch(eng, kRingEnableBit | kRingWaitSemaphoreBit, 0x1040U, 500, 1000));
    assert(eng.stuckMs == 0);
    assert(!stepSemaphoreWatch(eng, kRingEnableBit | kRingWaitSemaphoreBit, 0x1040U, 500, 1000));
    assert(eng.stuckMs == 500);
    // Stuck at 0x1040 for full 1000 ms threshold triggers kick once and resets timer.
    assert(stepSemaphoreWatch(eng, kRingEnableBit | kRingWaitSemaphoreBit, 0x1040U, 500, 1000));
    assert(eng.detected == 1 && eng.lastActhd == 0x1040U && eng.stuckMs == 0);
    // D3 (~0U) or disabled ring clears stall timer without kicking.
    assert(!stepSemaphoreWatch(eng, ~0U, 0x1040U, 500, 1000));
    assert(eng.stuckMs == 0);

    // 2. RING_CTL clearSemaphoreWait value preserves control bits while toggling bit 10 / clearing bit 11.
    assert(clearSemaphoreCtlValue(0x00007C01U) == 0x00007401U);
    assert(clearSemaphoreCtlValue(0x00007001U) == 0x00007401U);

    // 3. Wa_14011060649 needs bit 22 set unless value reads ~0U (D3) or bit 22 is already set.
    assert(needsIecpWorkaround(0x00000000U));
    assert(!needsIecpWorkaround(kIecpUnitClkGateDisBit));
    assert(!needsIecpWorkaround(~0U));
    return 0;
}
