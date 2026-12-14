// CPU-only tests for S0ix CSB12 wake deferral and full pointer reset (bits 15:12, 11:8, 3:0).
#include "kern_tgl_csb.hpp"
#include <array>
#include <cassert>
#include <cstdio>

using namespace TGLCSB;

struct MaskedPtrModel {
    uint32_t reg {};
    void writeMasked(uint32_t word) {
        const uint32_t mask = (word >> 16) & 0xFFFFU;
        const uint32_t val = word & 0xFFFFU;
        reg = (reg & ~mask) | (val & mask);
    }
    uint32_t hwspWritePtr() const { return (reg >> 12) & 0xFU; }
    uint32_t readPtr() const { return (reg >> 8) & 0xFU; }
    uint32_t reservedNibble() const { return (reg >> 4) & 0xFU; }
    uint32_t mmioWritePtr() const { return reg & 0xFU; }
};

struct WakeIO {
    std::array<uint64_t, Capacity> slots {};
    uint32_t tail {0};
    MaskedPtrModel ptr;
    unsigned mmioResets {}, forceWakes {}, flushes {};

    void writeTail(uint32_t n) { tail = n; }
    void writeEntry(uint32_t i, uint64_t v) { slots.at(i) = v; }
    void flushEntriesAndTail() { ++flushes; }
    void resetPointers(uint32_t n) {
        ++forceWakes;
        ++mmioResets;
        ptr.writeMasked(pointerResetWriteAll(n));
    }
};

int main() {
    // 1. pointerResetWriteAll resets bits 15:12, 11:8, and 3:0 together while leaving
    //    reserved bits 7:4 (mask bits 23:20) completely untouched.
    assert(pointerResetWriteAll(ResetIndex) == 0xFF0FBB0BU);
    assert(pointerResetWriteAll(0) == 0xFF0F0000U);
    assert(pointerResetWriteAll(7) == 0xFF0F7707U);
    // Existing pointerResetWrite remains unchanged for callers that expect 0x0F0F0B0B.
    assert(pointerResetWrite(ResetIndex) == 0x0F0F0B0BU);

    // 2. Contrast: masked reset without bits 15:12 leaves S0ix-retained HWSP pointer stale,
    //    whereas pointerResetWriteAll aligns HWSP, read, and MMIO pointers to ResetIndex (11)
    //    while preserving reserved bits 7:4.
    {
        MaskedPtrModel m;
        m.reg = 0x000073A3U;  // HWSP=7, read=3, reserved=0xA, MMIO=3
        m.writeMasked(pointerResetWrite(ResetIndex));
        assert(m.hwspWritePtr() == 7 && m.readPtr() == 11 && m.reservedNibble() == 0xA && m.mmioWritePtr() == 11);

        m.writeMasked(pointerResetWriteAll(ResetIndex));
        assert(m.hwspWritePtr() == 11 && m.readPtr() == 11 && m.reservedNibble() == 0xA && m.mmioWritePtr() == 11);
        assert(((m.hwspWritePtr() + 1U) % Capacity) == 0U);
        assert(((m.mmioWritePtr() + 1U) % Capacity) == 0U);
    }

    // 3. prepareDeferredWake resets CPU HWSP tail/entries/head and sets hardwareReady=false
    //    WITHOUT acquiring ForceWake or issuing MMIO CSB_PTR writes.
    {
        State state {4, Error::Unavailable};
        WakeIO io;
        io.slots.fill(0x1122334455667788ULL);
        io.tail = 4;
        io.ptr.reg = 0x00005424U;
        uint32_t nativeHead = 4;
        bool hardwareReady = true;

        prepareDeferredWake(state, io, nativeHead, hardwareReady);
        assert(!hardwareReady && !shouldProcessCSB(hardwareReady));
        assert(state.head == ResetIndex && state.error == Error::None && nativeHead == ResetIndex);
        assert(io.tail == ResetIndex && io.flushes == 1);
        assert(io.mmioResets == 0 && io.forceWakes == 0);
        assert(io.ptr.reg == 0x00005424U);
        for (uint64_t v : io.slots) assert(v == Sentinel);

        // First post-wake submission runs initialize(), resetting HWSP+read+MMIO pointers to 11.
        initialize(state, io);
        __atomic_store_n(&hardwareReady, true, __ATOMIC_RELEASE);
        assert(shouldProcessCSB(hardwareReady));
        assert(io.mmioResets == 2 && io.forceWakes == 2);
        assert(io.ptr.hwspWritePtr() == ResetIndex && io.ptr.readPtr() == ResetIndex &&
               io.ptr.reservedNibble() == 0x2U && io.ptr.mmioWritePtr() == ResetIndex);
    }

    puts("PASS TGLCSB wake deferral and pointerResetWriteAll (0xFF0FBB0B): S0ix bits 15:12 alignment and deferred MMIO init.");
    return 0;
}
