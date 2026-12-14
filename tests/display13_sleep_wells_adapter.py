#!/usr/bin/env python3
"""Exercise the production Display13FBSleepWellsIO MMIO write allowlist."""
from pathlib import Path
from production_source import read_source
import re, subprocess, tempfile

r = Path(__file__).resolve().parents[1]
s = read_source(r / 'WhateverXe/kern_xe.cpp')
adapter = re.search(r'struct Display13FBSleepWellsIO \{.*?\n\};', s, re.S).group()

code = r'''
#include "kern_display13_sleep_wells.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

struct IOMemoryMap {
    std::vector<uint32_t> words = std::vector<uint32_t>(0x1000000 / 4);
    uintptr_t getVirtualAddress() { return reinterpret_cast<uintptr_t>(words.data()); }
    unsigned getLength() { return 0x1000000; }
    uint32_t &reg(unsigned r) { return words[r / 4]; }
};
void IODelay(unsigned) {}

ADAPTER

int main() {
    using namespace Display13SleepWells;
    IOMemoryMap map;
    Display13FBSleepWellsIO io{&map};

    // Allowed DC_STATE_EN and captured Pre/Post registers write through.
    io.write(RegDCStateEn, 0x12345678U);
    assert(map.reg(RegDCStateEn) == 0x12345678U);
    for (unsigned i = 0; i < PreCount; ++i) {
        io.write(PreFields[i].reg, 0xA5A50000U | i);
        assert(map.reg(PreFields[i].reg) == (0xA5A50000U | i));
    }
    for (unsigned i = 0; i < PostCount; ++i) {
        io.write(PostFields[i].reg, 0x5A5A0000U | i);
        assert(map.reg(PostFields[i].reg) == (0x5A5A0000U | i));
    }

    // Power-well requests, DBUF slices, transcoder/plane controls, and HPD are not writable here.
    for (uint32_t denied : {RegPwrWellCtl1, RegPwrWellCtl2, RegPwrWellAux2, RegPwrWellDdi2,
                            RegFuses, 0x45008U, 0x44FE8U, 0x44300U, 0x70008U, 0x70180U, 0x7027CU, 0x44470U}) {
        map.reg(denied) = 0xCAFEBABEU;
        io.write(denied, 0x11111111U);
        assert(map.reg(denied) == 0xCAFEBABEU);
    }

    // Null map or unaligned/out-of-range reads return UINT32_MAX without faulting.
    Display13FBSleepWellsIO nullIO{nullptr};
    assert(nullIO.read(RegDCStateEn) == UINT32_MAX);
    assert(io.read(RegDCStateEn + 1U) == UINT32_MAX);
    assert(io.read(0x1000000U) == UINT32_MAX);
    puts("PASS Display13FBSleepWellsIO adapter allowlist.");
    return 0;
}
'''.replace('ADAPTER', adapter)

with tempfile.TemporaryDirectory(prefix='d13-sleep-wells-io-') as d:
    p = Path(d)
    (p / 'test.cpp').write_text(code)
    subprocess.run(['clang++', '-std=c++17', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I' + str(r / 'WhateverXe'), str(p / 'test.cpp'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
