#!/usr/bin/env python3
"""Replay production Display13 and TGL Port DDC wrappers for HDMI 8-bit RGB sanitization."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "WhateverXe/kern_xe.cpp").read_text()

def extract(signature):
    return re.search(re.escape(signature) + r".*?\n\}", source, re.S).group(0)

prod_fns = "\n".join([
    extract("bool XE::display13HDMIPort("),
    extract("uint32_t XE::wrapAlderLakeNPortDDC("),
    extract("uint32_t XE::wrapTGLPortDDC("),
])

code = r'''
#include "kern_display13_fb_memory.hpp"
#include "kern_display13_fb_topology.hpp"
#include "kern_hdmi_edid.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using mach_vm_address_t = uintptr_t;
#define FunctionCast(f, p) reinterpret_cast<decltype(&f)>(p)

struct Meta {
    unsigned size = 0x580;
    unsigned getClassSize() { return size; }
};
struct OSObject {
    alignas(8) uint8_t bytes[0x600] {};
    Meta meta;
    Meta *getMetaClass() { return &meta; }
};
struct IORegistryEntry {
    std::map<std::string, std::vector<uint8_t>> props;
    static IORegistryEntry *getRegistryRoot() {
        static IORegistryEntry r;
        return &r;
    }
    void setProperty(const char *k, const void *v, unsigned n) {
        auto *p = static_cast<const uint8_t *>(v);
        props[k].assign(p, p + n);
    }
};

static bool display13HDMIRawEDID = false;
static bool tglHDMIRGB8EDID = false;

static unsigned orgCalls = 0;
static uint32_t orgResult = 0;
static uint8_t rawBlock[128] {};
static unsigned panelCacheCalls = 0;
static unsigned traceCalls = 0;

uint32_t fakeAlderLakeNPortDDC(OSObject *, uint32_t, uint8_t *data, bool) {
    ++orgCalls;
    if (!orgResult && data) memcpy(data, rawBlock, 128);
    return orgResult;
}

uint32_t fakeTGLPortDDC(void *, uint32_t, uint8_t *data, bool) {
    ++orgCalls;
    if (!orgResult && data) memcpy(data, rawBlock, 128);
    return orgResult;
}

struct XE {
    void *adlnPlatform = nullptr;
    Display13OutputWiring adlnOutputWiring {};
    mach_vm_address_t orgAlderLakeNPortDDC = reinterpret_cast<mach_vm_address_t>(fakeAlderLakeNPortDDC);
    mach_vm_address_t orgTGLPortDDC = reinterpret_cast<mach_vm_address_t>(fakeTGLPortDDC);

    static bool display13HDMIPort(void *port);
    static uint32_t wrapAlderLakeNPortDDC(OSObject *port, uint32_t block, uint8_t *data, bool force);
    static uint32_t wrapTGLPortDDC(void *port, uint32_t block, uint8_t *data, bool force);
    static void cachePanelDepth(void *, uint32_t, const uint8_t *, uint32_t) { ++panelCacheCalls; }
    static void tglTrace(unsigned, unsigned, bool, uint32_t, bool, uint32_t, uint32_t) { ++traceCalls; }
};

static XE gXE, *callbackXE = &gXE;

PRODUCTION

static void fillBaseEDID(uint8_t *edid, uint8_t b20, uint8_t b24, uint32_t clk10KHz) {
    memset(edid, 0, 128);
    memcpy(edid, HDMIEDID::BaseHeader, 8);
    edid[18] = 1; edid[19] = 4;
    edid[20] = b20; edid[24] = b24;
    edid[54] = static_cast<uint8_t>(clk10KHz & 0xFFU);
    edid[55] = static_cast<uint8_t>((clk10KHz >> 8) & 0xFFU);
    edid[56] = 0x00; edid[58] = 0xF0;
    edid[59] = 0x70; edid[61] = 0x80;
    edid[126] = 1;
    HDMIEDID::updateChecksum(edid);
}

int main() {
    auto &root = *IORegistryEntry::getRegistryRoot();
    alignas(void *) uint8_t platform[Display13FBTopology::Bytes] {};
    alignas(void *) uint8_t donor[Display13FBTopology::Bytes] {};
    donor[0x12] = 9;
    const uint32_t panelRecord[6] {0, 0, 0, 0, 2, 0x18};
    memcpy(donor + 0x20, panelRecord, sizeof(panelRecord));
    for (unsigned d = 1; d < 9; ++d) {
        const uint32_t rec[6] {d, d >= 3 ? d + 6 : d + 1, 1, d >= 3 ? 1U : 0U, 0x400, 0x201};
        memcpy(donor + 0x20 + 24 * d, rec, sizeof(rec));
    }

    // Configure real Display13 topology: DDI 0 = eDP, DDI 1 = HDMI, DDI 4 = TC-DP, DDI 3 = TC-HDMI
    gXE.adlnOutputWiring = {};
    gXE.adlnOutputWiring.valid = true;
    gXE.adlnOutputWiring.panel = 1U << 0;
    gXE.adlnOutputWiring.dp = 1U << 4;
    gXE.adlnOutputWiring.hdmi = (1U << 1) | (1U << 3);
    gXE.adlnOutputWiring.ddc[1] = 2;
    gXE.adlnOutputWiring.ddc[3] = 9;
    assert(Display13FBTopology::apply(platform, sizeof(platform), donor, gXE.adlnOutputWiring));
    gXE.adlnPlatform = platform;

    OSObject port {};
    auto bindDDI = [&](unsigned ddi) {
        uint32_t *found = nullptr;
        for (unsigned i = 0; i < platform[0x12]; ++i) {
            auto *p = reinterpret_cast<uint32_t *>(platform + 0x20 + 24 * i);
            if (p[0] == ddi) { found = p; break; }
        }
        assert(found);
        *reinterpret_cast<uint32_t **>(port.bytes + 0x548) = found;
    };

    // 1. Display13 HDMI active by default: sanitizes 10-bit/YCbCr Base & CTA EDID
    bindDDI(1);
    fillBaseEDID(rawBlock, 0xB2, 0x18, 59400);
    uint8_t out[128] {};
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xA2 && out[24] == 0x00);
    assert((static_cast<uint32_t>(out[54]) | (static_cast<uint32_t>(out[55]) << 8)) == 29700);
    assert(HDMIEDID::validChecksum(out, 128));
    assert(root.props["N97FBEDIDBase"] == std::vector<uint8_t>(out, out + 128));
    uint64_t diag[6] {};
    assert(root.props["WEXDisplay13HDMIEDIDBase"].size() == sizeof(diag));
    memcpy(diag, root.props["WEXDisplay13HDMIEDIDBase"].data(), sizeof(diag));
    assert(diag[1] == 1 && diag[2] == 1 && diag[4] == 0 && diag[5] == 1);

    memset(rawBlock, 0, sizeof(rawBlock));
    rawBlock[0] = 0x02; rawBlock[1] = 0x03; rawBlock[2] = 4; rawBlock[3] = 0x71;
    HDMIEDID::updateChecksum(rawBlock);
    assert(XE::wrapAlderLakeNPortDDC(&port, 2, out, false) == 0);
    assert(out[3] == 0x41 && HDMIEDID::validChecksum(out, 128));
    assert(root.props["N97FBEDIDExtension"] == std::vector<uint8_t>(out, out + 128));
    assert(root.props["WEXDisplay13HDMIEDIDExtension"].size() == sizeof(diag));

    // 2. Display13 TC-HDMI (DDI 3 TMDS) also sanitized
    fillBaseEDID(rawBlock, 0xB2, 0x18, 59400);
    bindDDI(3);
    memset(out, 0, sizeof(out));
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, true) == 0);
    assert(out[20] == 0xA2 && out[24] == 0x00);

    // 3. Opt-out (-wex-hdmi-raw-edid) leaves HDMI EDID unmodified
    display13HDMIRawEDID = true;
    memset(out, 0, sizeof(out));
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xB2 && out[24] == 0x18);
    display13HDMIRawEDID = false;

    // 4. Display13 non-HDMI (TC-DP on DDI 4) is never modified
    bindDDI(4);
    memset(out, 0, sizeof(out));
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xB2 && out[24] == 0x18);

    // 5. Undersized port object on HDMI is rejected safely without crashing
    bindDDI(1);
    port.meta.size = 0x540;
    memset(out, 0, sizeof(out));
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xB2);
    port.meta.size = 0x580;

    // 6. DDC failure leaves output untouched
    orgResult = 1;
    memset(out, 0x5A, sizeof(out));
    assert(XE::wrapAlderLakeNPortDDC(&port, 1, out, false) == 1);
    assert(out[0] == 0x5A);
    orgResult = 0;

    // 7. Display12/TGL DDC wrapper: untouched by default, sanitizes TMDS only with -wex-hdmi-rgb8
    uint32_t tglCfg[6] {1, 2, 2, 0, 0x800, 0x202};
    *reinterpret_cast<uint32_t **>(port.bytes + 0x548) = tglCfg;
    tglHDMIRGB8EDID = false;
    assert(XE::wrapTGLPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xB2 && out[24] == 0x18);

    tglHDMIRGB8EDID = true;
    assert(XE::wrapTGLPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xA2 && out[24] == 0x00 && HDMIEDID::validChecksum(out, 128));

    tglCfg[2] = 1; // TGL DP untouched even with -wex-hdmi-rgb8
    assert(XE::wrapTGLPortDDC(&port, 1, out, false) == 0);
    assert(out[20] == 0xB2 && out[24] == 0x18);

    std::puts("PASS hdmi_edid_route: production Display13 & TGL PortDDC wrappers");
    return 0;
}
'''.replace("PRODUCTION", prod_fns)

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    cpp = tmp / "test.cpp"
    exe = tmp / "test"
    cpp.write_text(code)
    subprocess.run([
        "clang++", "-std=c++17", "-O1", "-g", "-fsanitize=address,undefined",
        "-I" + str(root / "WhateverXe"), str(cpp), "-o", str(exe)
    ], check=True)
    subprocess.run([str(exe)], check=True)
