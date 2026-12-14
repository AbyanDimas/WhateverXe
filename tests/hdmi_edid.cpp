#include "kern_hdmi_edid.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {

void setDTDClock(uint8_t *dtd, uint32_t clock10KHz, uint16_t hact = 3840, uint16_t vact = 2160) {
	memset(dtd, 0, 18);
	dtd[0] = static_cast<uint8_t>(clock10KHz & 0xFFU);
	dtd[1] = static_cast<uint8_t>((clock10KHz >> 8) & 0xFFU);
	dtd[2] = static_cast<uint8_t>(hact & 0xFFU);
	dtd[4] = static_cast<uint8_t>(((hact >> 8) & 0x0FU) << 4);
	dtd[5] = static_cast<uint8_t>(vact & 0xFFU);
	dtd[7] = static_cast<uint8_t>(((vact >> 8) & 0x0FU) << 4);
	dtd[17] = 0x1EU;
}

void makeValidBase(uint8_t *base, uint8_t rev, uint8_t inputDef, uint8_t features, uint32_t dtdClock10KHz, uint8_t maxRange10MHz = 0) {
	memset(base, 0, 128);
	memcpy(base, HDMIEDID::BaseHeader, 8);
	base[8] = 0x1EU; base[9] = 0x6DU;
	base[18] = 1; base[19] = rev;
	base[20] = inputDef;
	base[24] = features;
	setDTDClock(base + 54, dtdClock10KHz);
	if (maxRange10MHz) {
		uint8_t *rng = base + 72;
		rng[0] = 0x00; rng[1] = 0x00; rng[2] = 0x00; rng[3] = 0xFD;
		rng[5] = 24; rng[6] = 75; rng[7] = 30; rng[8] = 135;
		rng[9] = maxRange10MHz;
	}
	base[126] = 1;
	HDMIEDID::updateChecksum(base);
}

void testLGHDR4KExtension() {
	// Verbatim 95-byte CTA header + DBCs + DTDs captured from N97FBEDIDExtension
	// for LG HDR 4K (1e6d/7706), padded with zeros and valid CTA checksum.
	static const uint8_t prefix[95] {
		0x02, 0x03, 0x3B, 0x71, 0x4D, 0x90, 0x22, 0x20, 0x1F, 0x12, 0x03, 0x04, 0x01, 0x61, 0x60, 0x5D,
		0x5E, 0x5F, 0x23, 0x09, 0x07, 0x07, 0x6D, 0x03, 0x0C, 0x00, 0x10, 0x00, 0xB8, 0x3C, 0x20, 0x00,
		0x60, 0x01, 0x02, 0x03, 0x67, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x03, 0xE3, 0x0F, 0x00, 0x03,
		0xE3, 0x05, 0xC0, 0x00, 0xE6, 0x06, 0x05, 0x01, 0x52, 0x48, 0x5D, 0x02, 0x3A, 0x80, 0x18, 0x71,
		0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00, 0x58, 0x54, 0x21, 0x00, 0x00, 0x1E, 0x56, 0x5E, 0x00,
		0xA0, 0xA0, 0xA0, 0x29, 0x50, 0x30, 0x20, 0x35, 0x00, 0x58, 0x54, 0x21, 0x00, 0x00, 0x1A
	};
	uint8_t ext[128] {};
	memcpy(ext, prefix, sizeof(prefix));
	HDMIEDID::updateChecksum(ext);

	assert(HDMIEDID::sanitizeBlock(2, ext, sizeof(ext)));
	assert(HDMIEDID::validChecksum(ext, sizeof(ext)));
	assert(ext[0] == 0x02 && ext[1] == 0x03);
	assert(ext[3] == 0x41); // YCbCr 4:4:4 & 4:2:2 stripped, Basic Audio + 1 native DTD kept
	assert(ext[2] == 34);   // 4 + 12 (VDB) + 4 (Audio) + 14 (HDMI1.4 VSDB)

	// VDB: VIC 97 (0x61) & 96 (0x60) removed, VIC 95 (0x5f) & 1080p60 native (0x90) kept.
	assert(ext[4] == 0x4B);
	assert(ext[5] == 0x90 && ext[13] == 0x5D && ext[14] == 0x5E && ext[15] == 0x5F);
	// Audio DB preserved.
	assert(ext[16] == 0x23 && ext[17] == 0x09 && ext[18] == 0x07 && ext[19] == 0x07);
	// HDMI 1.4 VSDB: Deep Color & DC_Y444 cleared, Max_TMDS 300MHz preserved.
	assert(ext[20] == 0x6D && ext[21] == 0x03 && ext[22] == 0x0C && ext[23] == 0x00);
	assert(ext[26] == 0x00 && ext[27] == 0x3C);
	// Both 1920x1080@60 (148.5MHz) and 2560x1440@60 (241.5MHz) CTA DTDs shifted cleanly.
	assert(ext[34] == 0x02 && ext[35] == 0x3A);
	assert(ext[52] == 0x56 && ext[53] == 0x5E);
	for (unsigned i = 70; i < 127; ++i) assert(ext[i] == 0);

	// Idempotent after sanitization.
	uint8_t copy[128] {};
	memcpy(copy, ext, sizeof(ext));
	assert(!HDMIEDID::sanitizeBlock(2, ext, sizeof(ext)));
	assert(memcmp(ext, copy, sizeof(ext)) == 0);
}

void testWCANEDID() {
	// Original WCAN EDID (5c61/2270) base + CTA extension from DisplayProductID-2270.orig.
	uint8_t base[128] {
		0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x5C, 0x61, 0x70, 0x22, 0x02, 0x00, 0x00, 0x00,
		0x08, 0x20, 0x01, 0x03, 0xA2, 0x3C, 0x21, 0x78, 0x0B, 0xCF, 0x75, 0xA7, 0x55, 0x46, 0x98, 0x24,
		0x10, 0x50, 0x54, 0x25, 0x4F, 0x00, 0x81, 0x80, 0x95, 0x00, 0x90, 0x40, 0xA9, 0xC0, 0xA9, 0x40,
		0xB3, 0x00, 0x01, 0x01, 0x71, 0x40, 0x6A, 0x5E, 0x00, 0xA0, 0xA0, 0xA0, 0x29, 0x50, 0x30, 0x20,
		0x35, 0x00, 0x6C, 0x71, 0x21, 0x00, 0x00, 0x1A, 0x05, 0x76, 0x00, 0xA0, 0xA0, 0xA0, 0x29, 0x50,
		0x30, 0x20, 0x35, 0x00, 0xBC, 0x86, 0x21, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x00, 0xFC, 0x00, 0x57,
		0x43, 0x41, 0x4E, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xFD,
		0x00, 0x30, 0x4B, 0x1E, 0x70, 0x20, 0x00, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0xC7
	};
	uint8_t ext[128] {
		0x02, 0x03, 0x2B, 0xF2, 0x44, 0x11, 0x03, 0x84, 0x10, 0x23, 0x09, 0x07, 0x07, 0x83, 0x01, 0x00,
		0x00, 0x6C, 0x03, 0x0C, 0x00, 0x10, 0x00, 0x80, 0x40, 0x20, 0xA0, 0x02, 0x01, 0x41, 0x68, 0x1A,
		0x00, 0x00, 0x01, 0x01, 0x30, 0x4B, 0xE6
	};
	HDMIEDID::updateChecksum(ext);

	assert(HDMIEDID::sanitizeBlock(1, base, 128));
	assert(HDMIEDID::validChecksum(base, 128));
	assert(base[19] == 4 && base[20] == 0xA2 && base[24] == 0x03);
	assert(base[117] == 0x20); // 320 MHz range limit preserved (<= 340 MHz)
	assert(!HDMIEDID::sanitizeBlock(1, base, 128));

	assert(HDMIEDID::sanitizeBlock(2, ext, 128));
	assert(HDMIEDID::validChecksum(ext, 128));
	assert(ext[3] == 0xC2);
	assert(ext[23] == 0x00);
	assert(!HDMIEDID::sanitizeBlock(2, ext, 128));
}

void testBaseAndHDMI20Sanitization() {
	uint8_t base[128] {};
	makeValidBase(base, 4, 0xB2 /* 10-bit HDMIa */, 0x1B /* RGB + YCbCr444/422 */, 59400 /* 594MHz */, 60 /* 600MHz */);
	assert(HDMIEDID::sanitizeBlock(1, base, 128));
	assert(HDMIEDID::validChecksum(base, 128));
	assert(base[19] == 4 && base[20] == 0xA2 && base[24] == 0x03);
	const uint32_t clk = static_cast<uint32_t>(base[54]) | (static_cast<uint32_t>(base[55]) << 8);
	assert(clk == 29700);
	assert(base[81] == 34); // Range Limits byte 9 clamped to 340MHz
	assert(!HDMIEDID::sanitizeBlock(1, base, 128));

	// CVT-RB 4K60 (533.25 MHz -> 266.62 MHz) and HDMIb 12-bit preservation of HDMIb nibble
	makeValidBase(base, 4, 0xC3 /* 12-bit HDMIb */, 0x0B, 53325, 0xFF);
	assert(HDMIEDID::sanitizeBlock(1, base, 128));
	assert(HDMIEDID::validChecksum(base, 128));
	assert(base[20] == 0xA3 && base[24] == 0x03);
	assert((static_cast<uint32_t>(base[54]) | (static_cast<uint32_t>(base[55]) << 8)) == 26662);

	// CTA with only VIC 97 & VIC 101 + Dolby/HDR10+ + 4:2:0 VDB + >340MHz CTA DTD
	uint8_t ext[128] {};
	const uint8_t dbcs[] {
		0x42, 97, 101,                                          // VDB: 4K60 + 4K_DCI60
		0x67, 0x03, 0x0C, 0x00, 0x10, 0x00, 0x38, 0x50,         // HDMI1.4 VSDB: DC_30/36/Y444, 400MHz
		0x63, 0x46, 0xD0, 0x00,                                 // Dolby VSDB
		0xE4, 0x01, 0x8B, 0x84, 0x90,                           // Extended HDR10+ VSDB
		0xE2, 0x0E, 97,                                         // YCbCr 4:2:0 VDB
		0xE2, 0x07, 0x01,                                       // HDR Dynamic Metadata
		0x67, 0xD8, 0x5D, 0xC4, 0x01, 0x78, 0x80, 0x03,         // HF-VSDB
		0x23, 0x09, 0x07, 0x07                                  // Audio
	};
	constexpr uint8_t dtdOff = 4 + sizeof(dbcs);
	ext[0] = 0x02; ext[1] = 0x03; ext[2] = dtdOff; ext[3] = 0x70;
	memcpy(ext + 4, dbcs, sizeof(dbcs));
	setDTDClock(ext + dtdOff, 59400);
	HDMIEDID::updateChecksum(ext);

	assert(HDMIEDID::sanitizeBlock(2, ext, 128));
	assert(HDMIEDID::validChecksum(ext, 128));
	assert(ext[3] == 0x40);
	assert(ext[4] == 0x42 && ext[5] == 95 && ext[6] == 100);
	assert(ext[7] == 0x67 && ext[13] == 0x00 && ext[14] == 68);
	assert(ext[15] == 0x23);
	assert(ext[2] == 19);
	assert((static_cast<uint32_t>(ext[19]) | (static_cast<uint32_t>(ext[20]) << 8)) == 29700);
}

void testInvalidAndNoOpCases() {
	uint8_t cleanBase[128] {};
	makeValidBase(cleanBase, 4, 0xA2, 0x03, 29700, 34);
	uint8_t saved[128] {};
	memcpy(saved, cleanBase, 128);
	assert(!HDMIEDID::sanitizeBlock(1, cleanBase, 128));
	assert(memcmp(cleanBase, saved, 128) == 0);

	// Bad checksum, analog input, short size, bad block index, corrupt CTA offsets
	uint8_t bad[128] {};
	memcpy(bad, cleanBase, 128);
	bad[127] ^= 1;
	assert(!HDMIEDID::sanitizeBlock(1, bad, 128));

	makeValidBase(bad, 3, 0x00 /* analog */, 0x18, 59400, 60);
	memcpy(saved, bad, 128);
	assert(!HDMIEDID::sanitizeBlock(1, bad, 128));
	assert(memcmp(bad, saved, 128) == 0);

	assert(!HDMIEDID::sanitizeBlock(0, bad, 128));
	assert(!HDMIEDID::sanitizeBlock(1, nullptr, 128));
	assert(!HDMIEDID::sanitizeBlock(1, bad, 127));

	uint8_t badExt[128] {};
	badExt[0] = 0x02; badExt[1] = 0x03; badExt[2] = 10; badExt[3] = 0x70;
	badExt[4] = 0x6F; // len=15 overruns dtdOffset=10
	HDMIEDID::updateChecksum(badExt);
	memcpy(saved, badExt, 128);
	assert(!HDMIEDID::sanitizeBlock(2, badExt, 128));
	assert(memcmp(badExt, saved, 128) == 0);
}

} // namespace

int main() {
	testLGHDR4KExtension();
	testWCANEDID();
	testBaseAndHDMI20Sanitization();
	testInvalidAndNoOpCases();
	std::puts("PASS hdmi_edid: LG HDR 4K, WCAN, HDMI 2.0 4K60, CTA strip, and invalid/no-op guards");
	return 0;
}
