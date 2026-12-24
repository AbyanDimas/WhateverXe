// SPDX-License-Identifier: BSD-2-Clause
// Gen12 kernel stability fixes for host-scheduled TGL/ADL:
//   1. Wa_14011060649: disable broken IECP clock gating on VCS0 (0x1C3F10 bit 22)
//   2. TGLSemKick (WEX #239): detect and kick wedged MI_SEMAPHORE_WAIT on RCS/BCS
//   3. TGLScanlineKick (WEX #320): drain CSB inline when checkForProgress holds gate
#pragma once

#include <stdint.h>
#include <string.h>

namespace TGLHangFixPolicy {

constexpr uint32_t kRcsBase = 0x2000U;
constexpr uint32_t kBcsBase = 0x22000U;
constexpr uint32_t kRingCtlOffset = 0x3CU;
constexpr uint32_t kRingActhdOffset = 0x74U;
constexpr uint32_t kRingEnableBit = 1U;
constexpr uint32_t kRingWaitSemaphoreBit = 0x400U;
constexpr uint32_t kRingWaitMask = 0xC00U;

constexpr uint32_t kVdbox0Base = 0x1C0000U;
constexpr uint32_t kVdboxCgctl3F10 = kVdbox0Base + 0x3F10U;
constexpr uint32_t kIecpUnitClkGateDisBit = 1U << 22;

constexpr uint32_t kForceWakeBit7Set = 0x00800080U;
constexpr uint32_t kForceWakeBit7Clr = 0x00800000U;
constexpr uint32_t kForceWakeBit7Ack = 0x80U;

struct SemEngineState {
    uint32_t base;
    uint32_t acthd;
    uint32_t stuckMs;
    uint32_t detected;
    uint32_t kicks;
    uint32_t cleared;
    uint32_t lastCtl;
    uint32_t lastActhd;
};

/// Advance one semaphore-wait stall detector sample and report whether a kick is warranted.
inline bool stepSemaphoreWatch(SemEngineState &st, uint32_t ctl, uint32_t acthd,
                               uint32_t periodMs, uint32_t thresholdMs) {
    if (ctl != ~0U && (ctl & kRingEnableBit) && (ctl & kRingWaitSemaphoreBit) && acthd == st.acthd) {
        st.stuckMs += periodMs;
    } else {
        st.stuckMs = 0;
    }
    st.acthd = acthd;
    if (st.stuckMs < thresholdMs) {
        return false;
    }
    ++st.detected;
    st.lastCtl = ctl;
    st.lastActhd = acthd;
    st.stuckMs = 0;
    return true;
}

/// Compute the RING_CTL value matching Apple's clearSemaphoreWait().
inline uint32_t clearSemaphoreCtlValue(uint32_t ctl) {
    return (ctl & ~kRingWaitMask) | kRingWaitSemaphoreBit;
}

/// Return whether VDBOX_CGCTL3F10 needs Wa_14011060649 bit 22 restored.
inline bool needsIecpWorkaround(uint32_t regVal) {
    return regVal != ~0U && (regVal & kIecpUnitClkGateDisBit) == 0;
}

} // namespace TGLHangFixPolicy

#ifdef KERNEL

#include <IOKit/IOLib.h>
#include <IOKit/IOEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <Headers/kern_patcher.hpp>

namespace TGLHangFix {

namespace {

IOPCIDevice *sGpu = nullptr;
IOMemoryMap *sBarMap = nullptr;
volatile uint8_t *sBar = nullptr;

inline volatile uint8_t *mapBar() {
    if (!sBar && sGpu) {
        sBarMap = sGpu->mapDeviceMemoryWithRegister(0x10, kIOMapInhibitCache);
        if (sBarMap && sBarMap->getLength() >= 0x200000U) {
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

inline bool acquireForceWakeBit7(volatile uint8_t *bar, uint32_t reqReg, uint32_t ackReg, unsigned delayUs) {
    mmioWrite(bar, reqReg, TGLHangFixPolicy::kForceWakeBit7Set);
    for (unsigned t = 0; t < 500; ++t) {
        if ((mmioRead(bar, ackReg) & TGLHangFixPolicy::kForceWakeBit7Ack) != 0) {
            return true;
        }
        IODelay(delayUs);
    }
    return false;
}

inline void releaseForceWakeBit7(volatile uint8_t *bar, uint32_t reqReg) {
    mmioWrite(bar, reqReg, TGLHangFixPolicy::kForceWakeBit7Clr);
}

inline uint64_t nowNanoseconds() {
    uint64_t tick = 0, ns = 0;
    clock_get_uptime(&tick);
    absolutetime_to_nanoseconds(tick, &ns);
    return ns;
}

// ---- 1. Wa_14011060649 (IECP clock gating off on VCS0) ----
thread_call_t sIecpCall = nullptr;
uint32_t sIecpStat[8] {}; // checks, writes, rewrites, no_bar, no_ack, d3, last_before, current

__attribute__((noinline)) void iecpTimerCallback(thread_call_param_t, thread_call_param_t) {
    __atomic_fetch_add(&sIecpStat[0], 1U, __ATOMIC_RELAXED);
    volatile uint8_t *bar = mapBar();
    if (!bar) {
        __atomic_fetch_add(&sIecpStat[3], 1U, __ATOMIC_RELAXED);
    } else if (mmioRead(bar, 0xD50U) == ~0U) {
        __atomic_fetch_add(&sIecpStat[5], 1U, __ATOMIC_RELAXED);
    } else {
        const bool fwOk = acquireForceWakeBit7(bar, 0xA540U, 0xD50U, 20);
        if (!fwOk) {
            __atomic_fetch_add(&sIecpStat[4], 1U, __ATOMIC_RELAXED);
        } else {
            const uint32_t v = mmioRead(bar, TGLHangFixPolicy::kVdboxCgctl3F10);
            if (TGLHangFixPolicy::needsIecpWorkaround(v)) {
                mmioWrite(bar, TGLHangFixPolicy::kVdboxCgctl3F10, v | TGLHangFixPolicy::kIecpUnitClkGateDisBit);
                const uint32_t prevWrites = __atomic_load_n(&sIecpStat[1], __ATOMIC_RELAXED);
                __atomic_fetch_add(&sIecpStat[prevWrites ? 2 : 1], 1U, __ATOMIC_RELAXED);
                __atomic_store_n(&sIecpStat[6], v, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&sIecpStat[7], mmioRead(bar, TGLHangFixPolicy::kVdboxCgctl3F10), __ATOMIC_RELAXED);
        }
        if (fwOk || mmioRead(bar, 0xD50U) != ~0U) {
            releaseForceWakeBit7(bar, 0xA540U);
        }
    }
    uint64_t dl = 0;
    clock_interval_to_deadline(60000, 1000000, &dl);
    thread_call_enter_delayed(sIecpCall, dl);
}

bool serializeIecpLive(void *, void *, OSSerialize *serializer) {
    uint32_t snap[8];
    for (unsigned i = 0; i < 8; ++i) {
        snap[i] = __atomic_load_n(&sIecpStat[i], __ATOMIC_RELAXED);
    }
    OSData *data = OSData::withBytes(snap, sizeof(snap));
    if (!data) return false;
    const bool ok = data->serialize(serializer);
    data->release();
    return ok;
}

// ---- 2. TGLSemKick (RCS/BCS wedged semaphore-wait watchdog) ----
thread_call_t sSemCall = nullptr;
constexpr uint32_t kSemPeriodMs = 500;
constexpr uint32_t kSemThresholdMs = 1000;
TGLHangFixPolicy::SemEngineState sSemEngines[2] {
    {TGLHangFixPolicy::kRcsBase, 0, 0, 0, 0, 0, 0, 0},
    {TGLHangFixPolicy::kBcsBase, 0, 0, 0, 0, 0, 0, 0},
};
uint32_t sSemStats[3] {}; // ticks, d3_or_nobar, fw_ack_fail

__attribute__((noinline)) void semKickTimerCallback(thread_call_param_t, thread_call_param_t) {
    __atomic_fetch_add(&sSemStats[0], 1U, __ATOMIC_RELAXED);
    volatile uint8_t *bar = mapBar();
    if (!bar || mmioRead(bar, TGLHangFixPolicy::kRcsBase + TGLHangFixPolicy::kRingCtlOffset) == ~0U) {
        __atomic_fetch_add(&sSemStats[1], 1U, __ATOMIC_RELAXED);
    } else {
        for (auto &eng : sSemEngines) {
            const uint32_t ctl = mmioRead(bar, eng.base + TGLHangFixPolicy::kRingCtlOffset);
            const uint32_t act = mmioRead(bar, eng.base + TGLHangFixPolicy::kRingActhdOffset);
            if (!TGLHangFixPolicy::stepSemaphoreWatch(eng, ctl, act, kSemPeriodMs, kSemThresholdMs)) {
                continue;
            }
            const bool gtOk = acquireForceWakeBit7(bar, 0xA188U, 0x130044U, 100);
            const bool rnOk = gtOk && acquireForceWakeBit7(bar, 0xA278U, 0xD84U, 100);
            if (!gtOk || !rnOk) {
                __atomic_fetch_add(&sSemStats[2], 1U, __ATOMIC_RELAXED);
                if (rnOk) releaseForceWakeBit7(bar, 0xA278U);
                if (gtOk) releaseForceWakeBit7(bar, 0xA188U);
                continue;
            }
            const uint32_t curCtl = mmioRead(bar, eng.base + TGLHangFixPolicy::kRingCtlOffset);
            if (curCtl != ~0U && (curCtl & TGLHangFixPolicy::kRingWaitSemaphoreBit)) {
                mmioWrite(bar, eng.base + TGLHangFixPolicy::kRingCtlOffset,
                          TGLHangFixPolicy::clearSemaphoreCtlValue(curCtl));
                __atomic_fetch_add(&eng.kicks, 1U, __ATOMIC_RELAXED);
                IODelay(50);
                if ((mmioRead(bar, eng.base + TGLHangFixPolicy::kRingCtlOffset) &
                     TGLHangFixPolicy::kRingWaitSemaphoreBit) == 0) {
                    __atomic_fetch_add(&eng.cleared, 1U, __ATOMIC_RELAXED);
                }
            }
            releaseForceWakeBit7(bar, 0xA278U);
            releaseForceWakeBit7(bar, 0xA188U);
        }
    }
    uint64_t dl = 0;
    clock_interval_to_deadline(kSemPeriodMs, 1000000, &dl);
    thread_call_enter_delayed(sSemCall, dl);
}

bool serializeSemLive(void *, void *, OSSerialize *serializer) {
    const uint32_t out[9] {
        __atomic_load_n(&sSemStats[0], __ATOMIC_RELAXED),
        __atomic_load_n(&sSemStats[1], __ATOMIC_RELAXED),
        __atomic_load_n(&sSemStats[2], __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[0].detected, __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[0].kicks, __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[0].cleared, __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[1].detected, __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[1].kicks, __ATOMIC_RELAXED),
        __atomic_load_n(&sSemEngines[1].cleared, __ATOMIC_RELAXED)
    };
    OSData *data = OSData::withBytes(out, sizeof(out));
    if (!data) return false;
    const bool ok = data->serialize(serializer);
    data->release();
    return ok;
}

// ---- 3. TGLScanlineKick (inline CSB drain when holding streamer workloop gate) ----
using SwCsInterruptFn = void (*)(void *, void *, int);
mach_vm_address_t sOrigCheckForProgress = 0;
SwCsInterruptFn sSwCsHandler = nullptr;
constexpr uint32_t kKickTries = 50;
constexpr uint32_t kKickSleepMs = 2;
constexpr uint32_t kKickBootCap = 512;
uint64_t sKickStats[9] {1}; // schema, calls, in_gate, not_in_gate, resumed, failed, inline_runs, capped, last_ns

bool serializeScanlineKick(void *, void *, OSSerialize *serializer) {
    uint64_t q[9];
    for (unsigned i = 0; i < 9; ++i) {
        q[i] = __atomic_load_n(sKickStats + i, __ATOMIC_RELAXED);
    }
    OSData *data = OSData::withBytes(q, sizeof(q));
    if (!data) return false;
    const bool ok = data->serialize(serializer);
    data->release();
    return ok;
}

bool wrapCheckForProgress(void *scheduler, uint32_t type) {
    auto org = reinterpret_cast<bool (*)(void *, uint32_t)>(sOrigCheckForProgress);
    auto sched = static_cast<uint8_t *>(scheduler);
    const uint32_t engine = type & 0xFFU;
    auto owner = sched ? *reinterpret_cast<uint8_t **>(sched + 0x10) : nullptr;
    if (!owner || (owner[0x1190] & 0x20U) || engine > 5 || !sSwCsHandler) {
        return org(scheduler, type);
    }
    auto streamer = *reinterpret_cast<uint8_t **>(sched + 0xCA0 + engine * 8);
    if (!streamer || streamer[0x1C00]) {
        return org(scheduler, type);
    }
    __atomic_fetch_add(&sKickStats[1], 1ULL, __ATOMIC_RELAXED);
    auto source = OSDynamicCast(IOEventSource, *reinterpret_cast<OSObject **>(streamer + 0x58));
    auto loop = source ? source->getWorkLoop() : nullptr;
    if (!loop || !loop->inGate()) {
        __atomic_fetch_add(&sKickStats[3], 1ULL, __ATOMIC_RELAXED);
        return org(scheduler, type);
    }
    if (__atomic_fetch_add(&sKickStats[2], 1ULL, __ATOMIC_RELAXED) >= kKickBootCap) {
        __atomic_fetch_add(&sKickStats[7], 1ULL, __ATOMIC_RELAXED);
        return org(scheduler, type);
    }
    auto progress = reinterpret_cast<volatile uint64_t *>(streamer + 0x1C40);
    const uint64_t base = *progress;
    for (uint32_t i = 0; i < kKickTries; ++i) {
        if ((owner[0x1190] & 0x20U) || streamer[0x1C00]) {
            break;
        }
        sSwCsHandler(streamer, source, 1);
        __atomic_fetch_add(&sKickStats[6], 1ULL, __ATOMIC_RELAXED);
        if (static_cast<int32_t>(static_cast<uint32_t>(*progress - base)) > 0) {
            __atomic_fetch_add(&sKickStats[4], 1ULL, __ATOMIC_RELAXED);
            __atomic_store_n(&sKickStats[8], nowNanoseconds(), __ATOMIC_RELAXED);
            return true;
        }
        IOSleep(kKickSleepMs);
    }
    __atomic_fetch_add(&sKickStats[5], 1ULL, __ATOMIC_RELAXED);
    return org(scheduler, type);
}

} // namespace

inline __attribute__((noinline)) void initWatchdogs(IOPCIDevice *gpu, bool disableIecp, bool disableSemKick) {
    if (!gpu || sGpu) return;
    sGpu = gpu;
    if (!disableIecp && !sIecpCall) {
        sIecpCall = thread_call_allocate(iecpTimerCallback, nullptr);
        if (sIecpCall) {
            uint64_t dl = 0;
            clock_interval_to_deadline(3000, 1000000, &dl);
            thread_call_enter_delayed(sIecpCall, dl);
            IORegistryEntry::getRegistryRoot()->setProperty("TGLWa14011060649Ready", true);
            if (auto live = OSSerializer::forTarget(nullptr, serializeIecpLive)) {
                IORegistryEntry::getRegistryRoot()->setProperty("TGLWa14011060649Live", live);
                live->release();
            }
        }
    }
    if (!disableSemKick && !sSemCall) {
        sSemCall = thread_call_allocate(semKickTimerCallback, nullptr);
        if (sSemCall) {
            uint64_t dl = 0;
            clock_interval_to_deadline(kSemPeriodMs, 1000000, &dl);
            thread_call_enter_delayed(sSemCall, dl);
            IORegistryEntry::getRegistryRoot()->setProperty("TGLSemKickReady", true);
            if (auto live = OSSerializer::forTarget(nullptr, serializeSemLive)) {
                IORegistryEntry::getRegistryRoot()->setProperty("TGLSemKickLive", live);
                live->release();
            }
        }
    }
}

inline __attribute__((noinline)) bool installScanlineKick(KernelPatcher &patcher, size_t index,
                                                          mach_vm_address_t address, size_t size) {
    const char *progress = "__ZN12IGScheduler516checkForProgressE10IGHwCsType";
    const char *handler = "__ZN26IGHardwareCommandStreamer536handleSoftwareContextSwitchInterruptEP22IOInterruptEventSourcei";
    bool ok = size > 0x3805FU &&
        patcher.solveSymbol<mach_vm_address_t>(index, progress, address, size) == address + 0x37F7EU &&
        patcher.solveSymbol<mach_vm_address_t>(index, handler, address, size) == address + 0x39C9CU;
    patcher.clearError();

    static const uint8_t p0[] {0x41, 0xF6, 0x85, 0x90, 0x11, 0x00, 0x00, 0x20};
    static const uint8_t p1[] {0x4A, 0x8B, 0x84, 0xE7, 0xA0, 0x0C, 0x00, 0x00};
    static const uint8_t p2[] {0x48, 0x8B, 0x80, 0x40, 0x1C, 0x00, 0x00};
    static const uint8_t h0[] {0x80, 0xBF, 0x00, 0x1C, 0x00, 0x00, 0x00};
    static const uint8_t h1[] {0x4C, 0x8D, 0xB7, 0x38, 0x1C, 0x00, 0x00};
    auto at = [address](uint32_t offset) { return reinterpret_cast<const uint8_t *>(address + offset); };

    ok = ok &&
        !memcmp(at(0x37F90U), p0, sizeof(p0)) &&
        !memcmp(at(0x37FA5U), p1, sizeof(p1)) &&
        !memcmp(at(0x37FADU), p2, sizeof(p2)) &&
        !memcmp(at(0x39CAAU), h0, sizeof(h0)) &&
        !memcmp(at(0x39CCBU), h1, sizeof(h1));

    if (ok) {
        sSwCsHandler = reinterpret_cast<SwCsInterruptFn>(address + 0x39C9CU);
        KernelPatcher::RouteRequest route {progress, wrapCheckForProgress, sOrigCheckForProgress};
        ok = patcher.routeMultiple(index, &route, 1, address, size) && sOrigCheckForProgress;
        patcher.clearError();
    }
    if (ok) {
        if (auto live = OSSerializer::forTarget(nullptr, serializeScanlineKick)) {
            IORegistryEntry::getRegistryRoot()->setProperty("WEXScanlineKick", live);
            live->release();
        }
    }
    return ok;
}

} // namespace TGLHangFix

#endif // KERNEL
