// xmmctl: root tool for the P15 4G modem (Intel XMM7560) through XMMBoot.kext's user client.
// Step 1 of the iosm port (PLAN.md "4G modem (WWAN) port"): look at the modem; later commands bring IPC up.
//
//   sudo xmmctl info            enable PCI memory decoding if off (NOT bus mastering), decode the IOSM scratchpad
//   sudo xmmctl rd <bar> <off>  read a 32-bit register (bar 0 = doorbells, 2 = scratchpad)
//   sudo xmmctl wr <bar> <off> <val>
//   sudo xmmctl cfg <off>       PCI config space dword
//   sudo xmmctl enable <mem 0|1> <busmaster 0|1>
//   sudo xmmctl irq on|off      register/unregister the MSI vector
//   sudo xmmctl irqwait <ms>    wait for the next MSI
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static io_connect_t gConn;

static int call(uint32_t sel, const uint64_t *in, uint32_t ni, uint64_t *out, uint32_t no) {
	uint32_t n = no;
	kern_return_t kr = IOConnectCallScalarMethod(gConn, sel, in, ni, out, out ? &n : NULL);
	if (kr != KERN_SUCCESS) { fprintf(stderr, "selector %u failed: 0x%x\n", sel, kr); return -1; }
	return 0;
}

static uint32_t rd(uint64_t bar, uint64_t off) {
	uint64_t in[2] = {bar, off}, out[1] = {0xffffffff};
	call(0, in, 2, out, 1);
	return (uint32_t)out[0];
}
static uint32_t cfg(uint64_t off) { uint64_t in[1] = {off}, out[1] = {0}; call(4, in, 1, out, 1); return (uint32_t)out[0]; }
static uint64_t rd64(uint64_t bar, uint64_t off) { return rd(bar, off) | (uint64_t)rd(bar, off + 4) << 32; }

static const char *stageName(uint32_t s) {
	switch (s) {
	case 0x600DF00D: return "RUN (firmware up; IPC can start)";
	case 0x8BADF00D: return "CRASH";
	case 0xBADC0DED: return "CD_READY (core dump ready)";
	case 0xFEEDB007: return "BOOT (boot ROM: wants firmware from the host)";
	case 0xFEEDBEEF: return "PSI";
	case 0xFEEDCAFE: return "EBL";
	case 0xFFFFFFFF: return "all ones (no response)";
	default: return "unknown";
	}
}
static const char *ipcName(uint32_t s) {
	static const char *n[] = {"UNINIT", "INIT", "RUNNING", "RECOVERY", "ERROR", "DONT_CARE"};
	return s < 6 ? n[s] : "unknown";
}

// Walk the standard capability list; returns the offset or 0.
static uint32_t findCap(uint8_t id) {
	uint32_t p = (cfg(0x34) & 0xfc);
	for (int guard = 0; p && guard < 48; guard++) {
		uint32_t h = cfg(p);
		if ((h & 0xff) == id) return p;
		p = (h >> 8) & 0xfc;
	}
	return 0;
}

static int info(void) {
	uint32_t cmdsts = cfg(0x04), cmd = cmdsts & 0xffff;
	printf("PCI %04x:%04x sub %04x:%04x class 0x%06x, command 0x%04x\n", cfg(0) & 0xffff, cfg(0) >> 16,
	       cfg(0x2c) & 0xffff, cfg(0x2c) >> 16, cfg(0x08) >> 8, cmd);
	uint32_t pm = findCap(0x01), msi = findCap(0x05), px = findCap(0x10);
	if (pm) printf("power state D%u (PMCSR 0x%04x)\n", cfg(pm + 4) & 3, cfg(pm + 4) & 0xffff);
	if (msi) printf("MSI control 0x%04x (enabled %u)\n", cfg(msi) >> 16, (cfg(msi) >> 16) & 1);
	if (px) { uint32_t l = cfg(px + 0x10); printf("PCIe link control 0x%04x, status 0x%04x (gen %u x%u)\n", l & 0xffff, l >> 16, (l >> 16) & 0xf, (l >> 20) & 0x3f); }
	if (!(cmd & 2)) {
		uint64_t in[2] = {1, (cmd >> 2) & 1}, out[1];
		if (call(6, in, 2, out, 1)) return 1;
		printf("enabled memory decoding: command 0x%04llx (bus mastering unchanged)\n", out[0] & 0xffff);
	}
	uint32_t stage = rd(2, 0x00);
	printf("exec stage      0x%08x  %s\n", stage, stageName(stage));
	if (stage == 0xffffffff) return 2;
	uint8_t chip[60];
	for (int i = 0; i < 60; i += 4) { uint32_t v = rd(2, 0x04 + i); memcpy(chip + i, &v, 4); }
	printf("chip info       version %u, size %u (Linux expects 60):", chip[0], chip[1] + 2);
	for (int i = 0; i < 60; i++) printf("%s%02x", i % 16 ? " " : "\n                ", chip[i]);
	printf("\n");
	uint32_t ipc = rd(2, 0x60), ver = rd(2, 0xf0), cap = rd(2, 0xf4);
	printf("rom exit code   0x%08x\n", rd(2, 0x40));
	printf("ipc status      %u  %s\n", ipc, ipcName(ipc));
	printf("psi addr/size   0x%llx / 0x%x\n", (unsigned long long)rd64(2, 0x54), rd(2, 0x5c));
	printf("context info    0x%llx\n", (unsigned long long)rd64(2, 0x64));
	printf("ap window       0x%llx - 0x%llx\n", (unsigned long long)rd64(2, 0x6c), (unsigned long long)rd64(2, 0x74));
	int valid = ver >= 0x100;
	printf("cp version      0x%08x, capabilities 0x%08x -> mux %s, ul flow credit %d\n", ver, cap,
	       valid && (cap & (3u << 8)) ? "AGGREGATION" : "LITE", valid && (cap & (1u << 21)) ? 1 : 0);
	return 0;
}

int main(int argc, char **argv) {
	if (argc < 2) { fprintf(stderr, "usage: xmmctl info|rd|wr|cfg|enable|irq|irqwait ... (see source)\n"); return 2; }
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XMMBoot"));
	if (!svc) { fprintf(stderr, "XMMBoot.kext not loaded\n"); return 1; }
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &gConn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS) { fprintf(stderr, "IOServiceOpen failed 0x%x (run as root)\n", kr); return 1; }
	const char *c = argv[1];
	int rc = 0;
	if (!strcmp(c, "info")) rc = info();
	else if (!strcmp(c, "rd") && argc == 4) printf("0x%08x\n", rd(strtoull(argv[2], 0, 0), strtoull(argv[3], 0, 0)));
	else if (!strcmp(c, "wr") && argc == 5) {
		uint64_t in[3] = {strtoull(argv[2], 0, 0), strtoull(argv[3], 0, 0), strtoull(argv[4], 0, 0)};
		rc = call(1, in, 3, NULL, 0) ? 1 : 0;
	} else if (!strcmp(c, "cfg") && argc == 3) printf("0x%08x\n", cfg(strtoull(argv[2], 0, 0)));
	else if (!strcmp(c, "enable") && argc == 4) {
		uint64_t in[2] = {strtoull(argv[2], 0, 0), strtoull(argv[3], 0, 0)}, out[1];
		if (!call(6, in, 2, out, 1)) printf("command 0x%04llx\n", out[0] & 0xffff); else rc = 1;
	} else if (!strcmp(c, "irq") && argc == 3) {
		uint64_t in[1] = {!strcmp(argv[2], "on")}, out[1];
		if (!call(7, in, 1, out, 1)) printf("MSI index %lld\n", (long long)out[0]); else rc = 1;
	} else if (!strcmp(c, "irqwait") && argc == 3) {
		uint64_t in[2] = {0, strtoull(argv[2], 0, 0)}, out[1];
		// seen = current count: first read it with a zero timeout, then wait for a change.
		in[1] = 0; call(8, in, 2, out, 1); in[0] = out[0]; in[1] = strtoull(argv[2], 0, 0);
		if (!call(8, in, 2, out, 1)) printf("MSI count %llu -> %llu\n", (unsigned long long)in[0], (unsigned long long)out[0]); else rc = 1;
	} else { fprintf(stderr, "bad command\n"); rc = 2; }
	IOServiceClose(gConn);
	return rc;
}
