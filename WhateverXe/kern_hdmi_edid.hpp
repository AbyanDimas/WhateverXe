// Constrain native HDMI sink EDIDs to 8-bit RGB within unscrambled TMDS limits.
#ifndef KERN_HDMI_EDID_HPP
#define KERN_HDMI_EDID_HPP

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace HDMIEDID {

static constexpr uint8_t BaseHeader[8] {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
static constexpr uint32_t MaxTMDS10KHz = 34000;
static constexpr uint8_t MaxRangeClock10MHz = 34;
static constexpr uint8_t MaxVSDBClock5MHz = 68;

inline uint8_t checksum(const uint8_t *block) {
	if (!block) return 0;
	uint8_t sum = 0;
	for (unsigned i = 0; i < 128; ++i) sum = static_cast<uint8_t>(sum + block[i]);
	return sum;
}

inline bool validChecksum(const uint8_t *block, size_t size) {
	return block && size >= 128 && checksum(block) == 0;
}

inline void updateChecksum(uint8_t *block) {
	if (!block) return;
	uint8_t sum = 0;
	for (unsigned i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + block[i]);
	block[127] = static_cast<uint8_t>(0U - sum);
}

inline bool isHighRateHDMI20VIC(uint8_t svd) {
	if ((svd >= 1 && svd <= 64) || (svd >= 129 && svd <= 192)) return false;
	return svd == 91 || svd == 92 || svd == 96 || svd == 97 ||
		svd == 101 || svd == 102 || svd == 106 || svd == 107 || svd >= 114;
}

inline bool sanitizeDTD(uint8_t *dtd) {
	if (!dtd) return false;
	if (dtd[0] == 0 && dtd[1] == 0) {
		if (dtd[2] == 0 && dtd[3] == 0xFD && dtd[9] != 0xFF && dtd[9] > MaxRangeClock10MHz) {
			dtd[9] = MaxRangeClock10MHz;
			return true;
		}
		return false;
	}
	uint32_t clock = static_cast<uint32_t>(dtd[0]) | (static_cast<uint32_t>(dtd[1]) << 8);
	if (clock <= MaxTMDS10KHz) return false;
	while (clock > MaxTMDS10KHz && (clock / 2) >= 2500) clock /= 2;
	if (clock > MaxTMDS10KHz) clock = MaxTMDS10KHz;
	dtd[0] = static_cast<uint8_t>(clock & 0xFFU);
	dtd[1] = static_cast<uint8_t>((clock >> 8) & 0xFFU);
	return true;
}

inline bool sanitizeBase(uint8_t *edid, size_t size) {
	if (!validChecksum(edid, size)) return false;
	if (memcmp(edid, BaseHeader, sizeof(BaseHeader)) != 0) return false;
	if (edid[18] != 1 || (edid[19] != 3 && edid[19] != 4)) return false;
	if ((edid[20] & 0x80U) == 0) return false;

	bool changed = false;
	const uint8_t oldRevision = edid[19];
	if (oldRevision != 4) {
		edid[19] = 4;
		changed = true;
	}
	const uint8_t iface = edid[20] & 0x0FU;
	const uint8_t target20 = (oldRevision == 4 && (iface == 1 || iface == 2 || iface == 3))
		? static_cast<uint8_t>(0xA0U | iface)
		: 0xA2U;
	if (edid[20] != target20) {
		edid[20] = target20;
		changed = true;
	}
	if ((edid[24] & 0x18U) != 0) {
		edid[24] &= static_cast<uint8_t>(~0x18U);
		changed = true;
	}
	for (unsigned i = 0; i < 4; ++i) {
		if (sanitizeDTD(edid + 54 + i * 18)) changed = true;
	}
	if (changed) updateChecksum(edid);
	return changed;
}

inline bool sanitizeCTA(uint8_t *ext, size_t size) {
	if (!validChecksum(ext, size)) return false;
	if (ext[0] != 0x02 || ext[1] < 0x03) return false;

	const uint8_t dtdOffset = ext[2];
	if (dtdOffset == 0) {
		if ((ext[3] & 0x30U) != 0) {
			ext[3] &= static_cast<uint8_t>(~0x30U);
			updateChecksum(ext);
			return true;
		}
		return false;
	}
	if (dtdOffset < 4 || dtdOffset > 127) return false;

	for (unsigned scan = 4; scan < dtdOffset;) {
		const uint8_t len = ext[scan] & 0x1FU;
		if (scan + 1U + len > dtdOffset) return false;
		scan += 1U + len;
	}

	uint8_t rebuilt[128] {};
	memcpy(rebuilt, ext, 4);
	bool changed = false;
	if ((rebuilt[3] & 0x30U) != 0) {
		rebuilt[3] &= static_cast<uint8_t>(~0x30U);
		changed = true;
	}

	unsigned outPos = 4;
	auto append = [&](uint8_t tag, const uint8_t *payload, uint8_t len) {
		rebuilt[outPos++] = static_cast<uint8_t>(((tag & 0x07U) << 5) | (len & 0x1FU));
		if (len) memcpy(rebuilt + outPos, payload, len);
		outPos += len;
	};

	for (unsigned pos = 4; pos < dtdOffset;) {
		const uint8_t header = ext[pos];
		const uint8_t tag = (header >> 5) & 0x07U;
		const uint8_t len = header & 0x1FU;
		const uint8_t *payload = ext + pos + 1U;
		pos += 1U + len;

		if (tag == 2) {
			uint8_t vdb[31] {};
			uint8_t vdbLen = 0;
			bool dropped4k = false, has4k30 = false;
			bool dropped4kDCI = false, has4k30DCI = false;
			for (uint8_t i = 0; i < len; ++i) {
				const uint8_t svd = payload[i];
				if (svd == 95) has4k30 = true;
				if (svd == 100) has4k30DCI = true;
				if (isHighRateHDMI20VIC(svd)) {
					changed = true;
					if (svd == 96 || svd == 97) dropped4k = true;
					if (svd == 101 || svd == 102) dropped4kDCI = true;
					continue;
				}
				vdb[vdbLen++] = svd;
			}
			if (dropped4k && !has4k30 && vdbLen < sizeof(vdb) && outPos + 1U + vdbLen + 1U <= dtdOffset) {
				vdb[vdbLen++] = 95;
			}
			if (dropped4kDCI && !has4k30DCI && vdbLen < sizeof(vdb) && outPos + 1U + vdbLen + 1U <= dtdOffset) {
				vdb[vdbLen++] = 100;
			}
			if (vdbLen > 0) append(tag, vdb, vdbLen);
			else changed = true;
			continue;
		}

		if (tag == 3) {
			if (len >= 3 && payload[0] == 0xD8 && payload[1] == 0x5D && payload[2] == 0xC4) {
				changed = true;
				continue;
			}
			if (len >= 3 && payload[0] == 0x46 && payload[1] == 0xD0 && payload[2] == 0x00) {
				changed = true;
				continue;
			}
			if (len >= 3 && payload[0] == 0x8B && payload[1] == 0x84 && payload[2] == 0x90) {
				changed = true;
				continue;
			}
			if (len >= 3 && payload[0] == 0x03 && payload[1] == 0x0C && payload[2] == 0x00) {
				uint8_t vsdb[31] {};
				memcpy(vsdb, payload, len);
				if (len >= 6 && (vsdb[5] & 0xFEU) != 0) {
					vsdb[5] &= 0x01U;
					changed = true;
				}
				if (len >= 7 && vsdb[6] > MaxVSDBClock5MHz) {
					vsdb[6] = MaxVSDBClock5MHz;
					changed = true;
				}
				append(tag, vsdb, len);
				continue;
			}
		}

		if (tag == 7 && len >= 1) {
			const uint8_t extTag = payload[0];
			if (extTag == 0x05 || extTag == 0x06 || extTag == 0x07 || extTag == 0x0E || extTag == 0x0F) {
				changed = true;
				continue;
			}
			if (extTag == 0x01 && len >= 4 &&
				((payload[1] == 0x46 && payload[2] == 0xD0 && payload[3] == 0x00) ||
				 (payload[1] == 0x8B && payload[2] == 0x84 && payload[3] == 0x90))) {
				changed = true;
				continue;
			}
		}

		append(tag, payload, len);
	}

	rebuilt[2] = static_cast<uint8_t>(outPos);
	if (outPos != dtdOffset) changed = true;

	const unsigned dtdBytes = 127U - dtdOffset;
	if (dtdBytes > 0) memcpy(rebuilt + outPos, ext + dtdOffset, dtdBytes);
	for (unsigned d = outPos; d + 18U <= 127U; d += 18U) {
		if (sanitizeDTD(rebuilt + d)) changed = true;
	}

	if (!changed) return false;
	updateChecksum(rebuilt);
	memcpy(ext, rebuilt, 128);
	return true;
}

inline bool sanitizeBlock(uint32_t block, uint8_t *data, size_t size) {
	if (!data || size < 128) return false;
	if (block == 1) return sanitizeBase(data, size);
	if (block >= 2) return sanitizeCTA(data, size);
	return false;
}

}

#endif
