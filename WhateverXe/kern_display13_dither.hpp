// SPDX-License-Identifier: BSD-2-Clause
// Display13 6-bit eDP hardware dithering helper (WhateverXe #360).
// Read-only telemetry by default; enables PIPE_MISC dithering bit (0x10,
// spatial type 00b) only when -wex-d13-dither is present AND pipe A drives
// an internal Combo DDI A/B eDP panel at 6 bpc.
#pragma once

#include <stdint.h>

namespace Display13DitherPolicy {

constexpr uint32_t kPwrWellCtl2Reg = 0x45404U;
constexpr uint32_t kTransDdiFuncAReg = 0x60400U;
constexpr uint32_t kPipeConfAReg = 0x70008U;
constexpr uint32_t kPipeMiscAReg = 0x70030U;

constexpr uint32_t kPw1StateBit = 1U;
constexpr uint32_t kPipeActiveMask = 0xC0000000U;
constexpr uint32_t kDdiEnableAndModeMask = 0x87008200U;
constexpr uint32_t kDdiEnableDpSst = 0x82000000U;
constexpr uint32_t kDdiBpc6Code = 2U;
constexpr uint32_t kPipeMiscInvalidMask = 0x08000800U;
constexpr uint32_t kPipeMiscDitherEnable = 0x10U;
constexpr uint32_t kPipeMiscDitherTypeMask = 0x0CU; // 00b = Spatial

enum class Action : uint8_t {
    SkipPowerOrInactive = 0,
    SkipNot6bpcEdp = 1,
    ReadOnlyObserved = 2,
    AlreadyEnabled = 3,
    EnableSpatial = 4,
};

inline Action evaluate(uint32_t pwWellCtl2, uint32_t pipeConf, uint32_t ddiFunc,
                       uint32_t pipeMisc, bool enableDither, uint32_t &outPipeMisc) {
    outPipeMisc = pipeMisc;
    if (pwWellCtl2 == ~0U || !(pwWellCtl2 & kPw1StateBit) ||
        pipeConf == ~0U || (pipeConf & kPipeActiveMask) != kPipeActiveMask ||
        pipeMisc == ~0U || ddiFunc == ~0U) {
        return Action::SkipPowerOrInactive;
    }
    const uint32_t port = (ddiFunc >> 27) & 0xFU;
    const uint32_t ddiBpc = (ddiFunc >> 20) & 0x7U;
    const uint32_t miscBpc = (pipeMisc >> 5) & 0x7U;
    if ((port != 1U && port != 2U) ||
        (ddiFunc & kDdiEnableAndModeMask) != kDdiEnableDpSst ||
        ddiBpc != kDdiBpc6Code ||
        (pipeMisc & kPipeMiscInvalidMask) != 0U ||
        miscBpc != kDdiBpc6Code) {
        return Action::SkipNot6bpcEdp;
    }
    if (!enableDither) {
        return Action::ReadOnlyObserved;
    }
    if ((pipeMisc & kPipeMiscDitherEnable) != 0U) {
        return Action::AlreadyEnabled;
    }
    outPipeMisc = (pipeMisc & ~kPipeMiscDitherTypeMask) | kPipeMiscDitherEnable;
    return Action::EnableSpatial;
}

} // namespace Display13DitherPolicy

#ifdef KERNEL

#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSerialize.h>

namespace Display13Dither {

namespace {

IOPCIDevice *sGpu = nullptr;
IOMemoryMap *sBarMap = nullptr;
volatile uint8_t *sBar = nullptr;
thread_call_t sTimer = nullptr;
bool sEnabled = false;
// [0]=enabled, [1]=checks, [2]=writes, [3]=rewrites, [4]=skippedPower,
// [5]=skippedNot6bpc, [6]=alreadyEnabled, [7]=lastPw, [8]=lastConf,
// [9]=lastFunc, [10]=lastBefore, [11]=lastAfter, [12]=curPipeMisc
uint32_t sStats[13] {};

inline volatile uint8_t *mapBar() {
    if (!sBar && sGpu) {
        sBarMap = sGpu->mapDeviceMemoryWithRegister(0x10, kIOMapInhibitCache);
        if (sBarMap && sBarMap->getLength() >= 0x80000U) {
            sBar = reinterpret_cast<volatile uint8_t *>(sBarMap->getVirtualAddress());
        } else if (sBarMap) {
            sBarMap->release();
            sBarMap = nullptr;
        }
    }
    return sBar;
}

inline uint32_t mmioRead(volatile uint8_t *bar, uint32_t reg) {
    return *reinterpret_cast<volatile uint32_t *>(bar + reg);
}

inline void mmioWrite(volatile uint8_t *bar, uint32_t reg, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(bar + reg) = val;
    (void)mmioRead(bar, reg);
}

__attribute__((noinline)) void timerCallback(thread_call_param_t, thread_call_param_t) {
    __atomic_fetch_add(&sStats[1], 1U, __ATOMIC_RELAXED);
    volatile uint8_t *bar = mapBar();
    if (!bar) {
        __atomic_fetch_add(&sStats[4], 1U, __ATOMIC_RELAXED);
    } else {
        const uint32_t pw = mmioRead(bar, Display13DitherPolicy::kPwrWellCtl2Reg);
        __atomic_store_n(&sStats[7], pw, __ATOMIC_RELAXED);
        if (pw == ~0U || !(pw & Display13DitherPolicy::kPw1StateBit)) {
            __atomic_fetch_add(&sStats[4], 1U, __ATOMIC_RELAXED);
        } else {
            const uint32_t conf = mmioRead(bar, Display13DitherPolicy::kPipeConfAReg);
            const uint32_t func = mmioRead(bar, Display13DitherPolicy::kTransDdiFuncAReg);
            const uint32_t misc = mmioRead(bar, Display13DitherPolicy::kPipeMiscAReg);
            __atomic_store_n(&sStats[8], conf, __ATOMIC_RELAXED);
            __atomic_store_n(&sStats[9], func, __ATOMIC_RELAXED);
            __atomic_store_n(&sStats[12], misc, __ATOMIC_RELAXED);
            uint32_t want = misc;
            const auto act = Display13DitherPolicy::evaluate(pw, conf, func, misc, sEnabled, want);
            switch (act) {
                case Display13DitherPolicy::Action::SkipPowerOrInactive:
                    __atomic_fetch_add(&sStats[4], 1U, __ATOMIC_RELAXED);
                    break;
                case Display13DitherPolicy::Action::SkipNot6bpcEdp:
                    __atomic_fetch_add(&sStats[5], 1U, __ATOMIC_RELAXED);
                    break;
                case Display13DitherPolicy::Action::ReadOnlyObserved:
                    break;
                case Display13DitherPolicy::Action::AlreadyEnabled:
                    __atomic_fetch_add(&sStats[6], 1U, __ATOMIC_RELAXED);
                    break;
                case Display13DitherPolicy::Action::EnableSpatial: {
                    mmioWrite(bar, Display13DitherPolicy::kPipeMiscAReg, want);
                    const uint32_t after = mmioRead(bar, Display13DitherPolicy::kPipeMiscAReg);
                    __atomic_store_n(&sStats[10], misc, __ATOMIC_RELAXED);
                    __atomic_store_n(&sStats[11], after, __ATOMIC_RELAXED);
                    __atomic_store_n(&sStats[12], after, __ATOMIC_RELAXED);
                    if (__atomic_load_n(&sStats[2], __ATOMIC_RELAXED) == 0U) {
                        __atomic_fetch_add(&sStats[2], 1U, __ATOMIC_RELAXED);
                    } else {
                        __atomic_fetch_add(&sStats[3], 1U, __ATOMIC_RELAXED);
                    }
                    break;
                }
            }
        }
    }
    uint64_t dl = 0;
    clock_interval_to_deadline(10000, 1000000, &dl);
    thread_call_enter_delayed(sTimer, dl);
}

bool serializeLive(void *, void *, OSSerialize *serializer) {
    uint32_t snap[13];
    for (unsigned i = 0; i < 13; ++i) {
        snap[i] = __atomic_load_n(sStats + i, __ATOMIC_RELAXED);
    }
    OSData *data = OSData::withBytes(snap, sizeof(snap));
    if (!data) return false;
    const bool ok = data->serialize(serializer);
    data->release();
    return ok;
}

} // namespace

inline __attribute__((noinline)) void init(IOPCIDevice *gpu, bool enableDither) {
    if (!gpu || sGpu) return;
    sGpu = gpu;
    sEnabled = enableDither;
    sStats[0] = enableDither ? 1U : 0U;
    sTimer = thread_call_allocate(timerCallback, nullptr);
    if (sTimer) {
        uint64_t dl = 0;
        clock_interval_to_deadline(5000, 1000000, &dl);
        thread_call_enter_delayed(sTimer, dl);
        if (auto *root = IORegistryEntry::getRegistryRoot()) {
            root->setProperty("WEXDisplay13DitherReady", true);
            root->setProperty("WEXDisplay13DitherEnabled", enableDither);
            if (auto live = OSSerializer::forTarget(nullptr, serializeLive)) {
                root->setProperty("WEXDisplay13DitherLive", live);
                live->release();
            }
        }
    }
}

} // namespace Display13Dither

#endif // KERNEL
