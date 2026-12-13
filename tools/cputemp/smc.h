// Minimal AppleSMC user-client reader (works unprivileged). Used by smcdump (CLI) and the CPUTemp app.
// Protocol: IOConnectCallStructMethod(selector 2) with an 80-byte SMCParam; command in data8:
// 5 = read key, 8 = key at index, 9 = key info.
#pragma once
#include <IOKit/IOKitLib.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
	uint32_t key;
	struct { uint8_t major, minor, build, reserved; uint16_t release; } vers;
	struct { uint16_t version, length; uint32_t cpuPLimit, gpuPLimit, memPLimit; } pLimit;
	struct { uint32_t dataSize, dataType; uint8_t dataAttributes; } keyInfo;
	uint8_t result, status, data8;
	uint32_t data32;
	uint8_t bytes[32];
} SMCParam;

_Static_assert(sizeof(SMCParam) == 80, "SMCParam must be 80 bytes");

enum { kSMCUserClientCall = 2, kSMCReadKey = 5, kSMCKeyAtIndex = 8, kSMCKeyInfo = 9 };

static inline uint32_t smcFourCC(const char *s) {
	return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint32_t)s[3];
}

static inline void smcFourCCStr(uint32_t v, char out[5]) {
	out[0] = (char)(v >> 24); out[1] = (char)(v >> 16); out[2] = (char)(v >> 8); out[3] = (char)v; out[4] = 0;
}

static inline io_connect_t smcOpen(void) {
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSMC"));
	if (!svc) return 0;
	io_connect_t conn = 0;
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
	IOObjectRelease(svc);
	return kr == KERN_SUCCESS ? conn : 0;
}

static inline bool smcCall(io_connect_t c, SMCParam *in, SMCParam *out) {
	size_t outSize = sizeof(*out);
	kern_return_t kr = IOConnectCallStructMethod(c, kSMCUserClientCall, in, sizeof(*in), out, &outSize);
	return kr == KERN_SUCCESS && out->result == 0;
}

// Reads key; returns size (0 on failure), fills type (fourcc) and up to 32 bytes.
static inline uint32_t smcRead(io_connect_t c, uint32_t key, uint32_t *type, uint8_t bytes[32]) {
	SMCParam in = {0}, out = {0};
	in.key = key; in.data8 = kSMCKeyInfo;
	if (!smcCall(c, &in, &out)) return 0;
	uint32_t size = out.keyInfo.dataSize;
	if (type) *type = out.keyInfo.dataType;
	if (size == 0 || size > 32) return 0;
	in.keyInfo.dataSize = size; in.data8 = kSMCReadKey;
	SMCParam val = {0};
	if (!smcCall(c, &in, &val)) return 0;
	for (uint32_t i = 0; i < size; i++) bytes[i] = val.bytes[i];
	return size;
}

static inline uint32_t smcKeyCount(io_connect_t c) {
	uint32_t type; uint8_t b[32];
	if (smcRead(c, smcFourCC("#KEY"), &type, b) != 4) return 0;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static inline uint32_t smcKeyAt(io_connect_t c, uint32_t index) {
	SMCParam in = {0}, out = {0};
	in.data8 = kSMCKeyAtIndex; in.data32 = index;
	return smcCall(c, &in, &out) ? out.key : 0;
}

// Temperature-like value as double; returns false for types it does not know.
static inline bool smcDecode(uint32_t type, const uint8_t *b, uint32_t size, double *v) {
	if (type == smcFourCC("sp78") && size == 2) { *v = (int16_t)(b[0] << 8 | b[1]) / 256.0; return true; }
	if (type == smcFourCC("flt ") && size == 4) { float f; uint8_t *p = (uint8_t *)&f; for (int i = 0; i < 4; i++) p[i] = b[i]; *v = f; return true; }
	if (type == smcFourCC("ui8 ") && size == 1) { *v = b[0]; return true; }
	if (type == smcFourCC("ui16") && size == 2) { *v = b[0] << 8 | b[1]; return true; }
	if (type == smcFourCC("fpe2") && size == 2) { *v = (b[0] << 8 | b[1]) / 4.0; return true; }
	if (type == smcFourCC("sp96") && size == 2) { *v = (int16_t)(b[0] << 8 | b[1]) / 64.0; return true; }
	return false;
}
