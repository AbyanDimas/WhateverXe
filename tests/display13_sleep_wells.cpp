#include "kern_display13_sleep_wells.hpp"
#include <cassert>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

using namespace Display13SleepWells;

struct MockIO {
    std::map<uint32_t, uint32_t> regs;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    unsigned delays {};
    unsigned pg0ReadyAfterUs {};

    uint32_t read(uint32_t reg) {
        if (reg == RegFuses && delays >= pg0ReadyAfterUs && !(regs[RegDCStateEn] & BitDC9))
            regs[RegFuses] |= BitPG0Fuse;
        auto it = regs.find(reg);
        return it == regs.end() ? 0U : it->second;
    }
    void write(uint32_t reg, uint32_t val) {
        assert(writableRegister(reg));
        writes.emplace_back(reg, val);
        regs[reg] = val;
    }
    void delayUs(unsigned us) { delays += us; }
};

int main() {
    // 1. Allowlist admits DC_STATE_EN and captured Pre/Post fields only.
    assert(writableRegister(RegDCStateEn));
    for (unsigned i = 0; i < PreCount; ++i) assert(writableRegister(PreFields[i].reg));
    for (unsigned i = 0; i < PostCount; ++i) assert(writableRegister(PostFields[i].reg));
    for (uint32_t denied : {RegPwrWellCtl1, RegPwrWellCtl2, RegPwrWellDdi2, RegPwrWellAux2,
                            RegFuses, 0x45008U, 0x44FE8U, 0x70008U, 0x70180U, 0x7027CU})
        assert(!writableRegister(denied));

    // 2. Capture rejects when PW1 is off or a register reads 0xFFFFFFFF.
    {
        MockIO io; State s;
        io.regs[RegPwrWellCtl2] = 0;
        assert(!capture(io, s) && !s.saved);
        io.regs[RegPwrWellCtl2] = 0xFC0F;
        io.regs[0x162100] = UINT32_MAX;
        assert(!capture(io, s) && !s.saved);
    }

    // 3. Full DC9 cold-sleep -> wake clears DC9, polls PG0 fuse, restores ONLY
    //    lost pre-PW1/Combo PHY A and post-PW1/ABOX registers in exact order.
    {
        MockIO io; State s;
        io.regs[RegPwrWellCtl2] = 0xFC0F;
        io.regs[0x46408] = 0x00000010;
        io.regs[0xC6204] = 0x01180017;
        io.regs[0x64C00] = 0x00000000;
        io.regs[0x162104] = 0x00220011;
        io.regs[0x162124] = 0x11223344;
        io.regs[0x162128] = 0x55667788;
        io.regs[0x162120] = 0x01000000;
        io.regs[0x162100] = 0x80000000;
        io.regs[0x162014] = 0x00000010;
        io.regs[0x45038] = 0x00111010;
        io.regs[0x45048] = 0x00111010;
        io.regs[0x4504C] = 0x00111010;
        io.regs[0x46430] = 0x00002000;
        assert(capture(io, s) && s.saved);

        // Suspend state: verify Display 13 DBUF registers (including S2/S3 at 0x44300/0x44304).
        io.regs[RegPwrWellCtl1] = 0;
        io.regs[RegPwrWellCtl2] = 0;
        io.regs[RegPwrWellDdi2] = 0;
        io.regs[RegPwrWellAux2] = 0;
        io.regs[0x44300] = (1U << 31) | (1U << 30);
        noteSuspend(io, s);
        assert(s.suspendCount == 1 && s.lastSuspendCtl2 == 0 && s.lastSuspendDbufMask == 0x44U);
        io.regs[0x44300] = 0;
        noteSuspend(io, s);
        assert(s.suspendCount == 2 && s.lastSuspendDbufMask == 0);

        // Simulate DC9 wiping PG0 + Combo PHY A + ABOX + CLKGATE.
        io.regs[RegDCStateEn] = BitDC9;
        io.regs[RegFuses] = 0;
        io.pg0ReadyAfterUs = 15;
        io.regs[0x46408] = 0x00000100;  // preserve unrelated bit 8
        io.regs[0x64C00] = (1U << 23) | 0x5U;
        io.regs[0x162100] = 0;
        io.regs[0x162014] = 0;
        io.regs[0x45038] = 0;
        io.regs[0x46430] = 0x1U;

        assert(preRestore(io, s));
        assert(s.dc9ClearedCount == 1 && s.pg0TimeoutCount == 0 && s.lastPg0WaitUs == 15);
        assert(!(io.regs[RegDCStateEn] & BitDC9));
        // DC_STATE_EN must be first, PHY_MISC_A before PORT_COMP_DW0_A, unrelated bits preserved.
        assert(io.writes.size() == 5);
        assert(io.writes[0].first == RegDCStateEn);
        assert(io.writes[1].first == 0x46408 && io.regs[0x46408] == 0x00000110);
        assert(io.writes[2].first == 0x64C00 && io.regs[0x64C00] == 0x5U);
        assert(io.writes[3].first == 0x162100 && io.regs[0x162100] == 0x80000000);
        assert(io.writes[4].first == 0x162014 && io.regs[0x162014] == 0x00000010);

        // postRestore must skip while PW1 is still off.
        io.writes.clear();
        postRestore(io, s);
        assert(io.writes.empty());

        // Once PW1 is enabled, postRestore restores only lost PW1-domain fields.
        io.regs[RegPwrWellCtl2] = 0x00000003;
        postRestore(io, s);
        assert(io.writes.size() == 2);
        assert(io.writes[0].first == 0x45038 && io.regs[0x45038] == 0x00111010);
        assert(io.writes[1].first == 0x46430 && io.regs[0x46430] == 0x00002001);
        assert(s.lastPostRestoredMask == ((1U << 0) | (1U << 3)));

        // Re-running preRestore/postRestore when everything matches performs zero writes.
        io.writes.clear();
        assert(preRestore(io, s) && io.writes.empty() && s.lastPreRestoredMask == 0);
        postRestore(io, s);
        assert(io.writes.empty() && s.lastPostRestoredMask == 0);
    }

    // 4. PG0 fuse timeout fails cleanly without writing Combo PHY registers.
    {
        MockIO io; State s;
        io.regs[RegPwrWellCtl2] = 0x00000003;
        assert(capture(io, s));
        io.regs[RegDCStateEn] = BitDC9;
        io.regs[RegFuses] = 0;
        io.pg0ReadyAfterUs = PG0TimeoutUs + 100;
        io.regs[0x46408] = 0x10;
        io.writes.clear();
        assert(!preRestore(io, s));
        assert(s.pg0TimeoutCount == 1 && s.lastPg0WaitUs == PG0TimeoutUs);
        assert(io.writes.size() == 1 && io.writes[0].first == RegDCStateEn);
    }

    puts("PASS Display13SleepWells: allowlist, capture, DBUF suspend readout, DC9/PG0 exit, ordered pre/post restore, timeout.");
    return 0;
}
