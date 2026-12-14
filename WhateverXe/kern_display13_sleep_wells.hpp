// Opt-in (-wex-d13-sleep-wells) DC9 exit and cold-sleep display register guard
// for Display 13 (ADL-P/RPL-P). Snapshots live pre-sleep AON/Combo PHY A and
// PW1-domain registers, clears DC_STATE_EN[3] (DC9) and waits for PG0 fuse
// before Display13Power::restore(), and restores only fields actually lost.
#ifndef kern_display13_sleep_wells_hpp
#define kern_display13_sleep_wells_hpp
#include <stdint.h>

namespace Display13SleepWells {

struct Field {
    uint32_t reg;
    uint32_t mask;
};

static constexpr uint32_t RegDCStateEn = 0x45504;
static constexpr uint32_t BitDC9 = 1U << 3;
static constexpr uint32_t RegFuses = 0x42000;
static constexpr uint32_t BitPG0Fuse = 1U << 27;
static constexpr uint32_t RegPwrWellCtl1 = 0x45400;
static constexpr uint32_t RegPwrWellCtl2 = 0x45404;
static constexpr uint32_t RegPwrWellAux2 = 0x45444;
static constexpr uint32_t RegPwrWellDdi2 = 0x45454;
static constexpr uint32_t DbufRegs[4] = {0x45008, 0x44FE8, 0x44300, 0x44304};
static constexpr unsigned PG0TimeoutUs = 5000;

// AON / PG0-domain fields restored after clearing DC9 + PG0 fuse ready, before PW1.
// Order follows Linux i915 icl_display_core_init / intel_combo_phy_init:
// NDE_RSTWRN_OPT -> RAWCLK_FREQ -> PHY_MISC_A -> PORT_COMP_DW* -> PORT_CL_DW5.
static constexpr Field PreFields[] = {
    {0x46408, 1U << 4},       // NDE_RSTWRN_OPT: RST_PCH_HANDSHAKE_ENABLE
    {0xC6204, 0xFFFFFFFFU},   // RAWCLK_FREQ
    {0x64C00, 1U << 23},      // PHY_MISC_A: ICL_PHY_MISC_DE_IO_COMP_PWR_DOWN
    {0x162104, 0x00FF00FFU},  // PORT_COMP_DW1_A
    {0x162124, 0xFFFFFFFFU},  // PORT_COMP_DW9_A
    {0x162128, 0xFFFFFFFFU},  // PORT_COMP_DW10_A
    {0x162120, 1U << 24},     // PORT_COMP_DW8_A: IREFGEN
    {0x162100, 1U << 31},     // PORT_COMP_DW0_A: COMP_INIT
    {0x162014, 1U << 4},      // PORT_CL_DW5_A: SUS_CLOCK_CONFIG
};
static constexpr unsigned PreCount = sizeof(PreFields) / sizeof(PreFields[0]);

// PW1-domain fields restored once PW1 is on, before DBUF resume.
static constexpr Field PostFields[] = {
    {0x45038, 0xFFFFFFFFU},   // MBUS_ABOX_CTL
    {0x45048, 0xFFFFFFFFU},   // MBUS_ABOX1_CTL
    {0x4504C, 0xFFFFFFFFU},   // MBUS_ABOX2_CTL
    {0x46430, 1U << 13},      // CLKGATE_DIS_MISC
};
static constexpr unsigned PostCount = sizeof(PostFields) / sizeof(PostFields[0]);

// Strict MMIO write allowlist for the sleep-well adapter: only DC_STATE_EN
// and the captured AON/Combo PHY A/PW1 recovery registers may be written.
inline bool writableRegister(uint32_t reg) {
    if (reg == RegDCStateEn) return true;
    for (unsigned i = 0; i < PreCount; ++i)
        if (PreFields[i].reg == reg) return true;
    for (unsigned i = 0; i < PostCount; ++i)
        if (PostFields[i].reg == reg) return true;
    return false;
}

struct State {
    bool saved {};
    uint32_t preSaved[PreCount] {};
    uint32_t postSaved[PostCount] {};
    uint64_t suspendCount {};
    uint64_t preWakeCount {};
    uint64_t dc9ClearedCount {};
    uint64_t pg0TimeoutCount {};
    uint32_t lastPg0WaitUs {};
    uint32_t lastPreRestoredMask {};
    uint32_t lastPostRestoredMask {};
    uint32_t lastSuspendCtl1 {};
    uint32_t lastSuspendCtl2 {};
    uint32_t lastSuspendDdi2 {};
    uint32_t lastSuspendAux2 {};
    uint32_t lastSuspendDbufMask {};
    uint32_t lastWakeDcStateBefore {};
    uint32_t lastWakeCtl2Before {};
    uint32_t lastWakeFusesAfter {};
};

template <class IO>
bool capture(IO &io, State &s) {
    if (s.saved) return true;
    uint32_t pre[PreCount] {};
    uint32_t post[PostCount] {};
    const uint32_t wells = io.read(RegPwrWellCtl2);
    if (wells == UINT32_MAX || !(wells & 1U)) return false;
    for (unsigned i = 0; i < PreCount; ++i) {
        const uint32_t v = io.read(PreFields[i].reg);
        if (v == UINT32_MAX) return false;
        pre[i] = v & PreFields[i].mask;
    }
    for (unsigned i = 0; i < PostCount; ++i) {
        const uint32_t v = io.read(PostFields[i].reg);
        if (v == UINT32_MAX) return false;
        post[i] = v & PostFields[i].mask;
    }
    for (unsigned i = 0; i < PreCount; ++i) s.preSaved[i] = pre[i];
    for (unsigned i = 0; i < PostCount; ++i) s.postSaved[i] = post[i];
    s.saved = true;
    return true;
}

template <class IO>
void noteSuspend(IO &io, State &s) {
    ++s.suspendCount;
    s.lastSuspendCtl1 = io.read(RegPwrWellCtl1);
    s.lastSuspendCtl2 = io.read(RegPwrWellCtl2);
    s.lastSuspendDdi2 = io.read(RegPwrWellDdi2);
    s.lastSuspendAux2 = io.read(RegPwrWellAux2);
    uint32_t mask = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t v = io.read(DbufRegs[i]);
        if (v != UINT32_MAX) {
            if (v & (1U << 31)) mask |= (1U << i);
            if (v & (1U << 30)) mask |= (1U << (i + 4));
        }
    }
    s.lastSuspendDbufMask = mask;
}

template <class IO>
bool preRestore(IO &io, State &s) {
    ++s.preWakeCount;
    const uint32_t dc = io.read(RegDCStateEn);
    s.lastWakeDcStateBefore = dc;
    s.lastWakeCtl2Before = io.read(RegPwrWellCtl2);
    if (dc != UINT32_MAX && (dc & BitDC9)) {
        io.write(RegDCStateEn, dc & ~BitDC9);
        (void)io.read(RegDCStateEn);
        ++s.dc9ClearedCount;
    }
    unsigned waited = 0;
    uint32_t fuses = io.read(RegFuses);
    while (fuses != UINT32_MAX && !(fuses & BitPG0Fuse) && waited < PG0TimeoutUs) {
        io.delayUs(1);
        ++waited;
        fuses = io.read(RegFuses);
    }
    s.lastPg0WaitUs = waited;
    s.lastWakeFusesAfter = fuses;
    if (fuses == UINT32_MAX || !(fuses & BitPG0Fuse)) {
        ++s.pg0TimeoutCount;
        return false;
    }
    uint32_t restoredMask = 0;
    if (s.saved) {
        for (unsigned i = 0; i < PreCount; ++i) {
            const uint32_t cur = io.read(PreFields[i].reg);
            if (cur == UINT32_MAX) continue;
            if ((cur & PreFields[i].mask) != s.preSaved[i]) {
                const uint32_t next = (cur & ~PreFields[i].mask) | s.preSaved[i];
                io.write(PreFields[i].reg, next);
                (void)io.read(PreFields[i].reg);
                restoredMask |= (1U << i);
            }
        }
    }
    s.lastPreRestoredMask = restoredMask;
    return true;
}

template <class IO>
void postRestore(IO &io, State &s) {
    if (!s.saved) return;
    const uint32_t wells = io.read(RegPwrWellCtl2);
    if (wells == UINT32_MAX || !(wells & 1U)) return;
    uint32_t restoredMask = 0;
    for (unsigned i = 0; i < PostCount; ++i) {
        const uint32_t cur = io.read(PostFields[i].reg);
        if (cur == UINT32_MAX) continue;
        if ((cur & PostFields[i].mask) != s.postSaved[i]) {
            const uint32_t next = (cur & ~PostFields[i].mask) | s.postSaved[i];
            io.write(PostFields[i].reg, next);
            (void)io.read(PostFields[i].reg);
            restoredMask |= (1U << i);
        }
    }
    s.lastPostRestoredMask = restoredMask;
}

}  // namespace Display13SleepWells
#endif
