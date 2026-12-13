// P15SleepGuard: Lilu plugin for the Lenovo P15 Gen 1 (Hackintosh, MacBookPro16,1, macOS 26.7.1 / 25G241).
//
// Problem (found 2026-11-12 from pmset's battery samples + disassembly of AppleACPIPlatform in
// BootKernelExtensions.kc): the "0x1F EFI/Bootrom failure" sleeps are not wake failures. The machine never
// powers down: during those "sleeps" the battery drained ~20 %/h (real S3: ~2 %/h).
//   AppleACPICPU::haltCPU (boot CPU, all others already halted, tracepoint 0x19)
//     -> AppleACPIPlatformExpert::sleepPlatform
//          AcpiEnterSleepStatePrep(3)            = \_PTS(3), the only method evaluated; interrupts still on
//          ml_set_interrupts_enabled(FALSE)
//          acpi_sleep_kernel(sleepKernelCallback)
//            -> handleSleepKernelCallback: tracepoint 0x1F, AcpiEnterSleepState(3)
//                 -> AcpiHwLegacySleep: write SLP_TYP, write SLP_TYP|SLP_EN to PM1a_CNT, then
//                      do { AcpiReadBitRegister(WAKE_STATUS, &v); } while (!v);        // no timeout
// When the firmware (SLP_EN traps to SMM on this board) does not complete the S3 entry, that loop spins
// forever with interrupts off: black screen, power on, hard reset needed, next boot reports 0x1F.
//
// What this plugin does (it does not know yet WHY the firmware declines; it records that):
//   - bounds the loop. After t1 ms still awake: snapshot PM1/GPE0/SMI registers, write SLP_EN again.
//     After t2 ms: snapshot, write SLP_EN again. After t3 ms: snapshot and report WAK_STS = 1, so
//     AcpiHwLegacySleep returns and XNU takes its "sleep failed, no cpu context lost" path (acpi_sleep_cpu ->
//     wake_restore): the machine comes back as if it had woken, instead of hanging.
//   - optional: p15ptsms=N sleeps N ms between \_PTS and the rest (tests a "SLP_EN too soon after _PTS" race).
//   - publishes counters + the snapshots: ioreg -rc P15SleepGuard     (and logs them after the wake).
// Boot-args: -p15sgoff (do nothing), -p15sgdbg, -p15sgbeta, p15sgt1= p15sgt2= p15sgt3= (ms), p15ptsms= (ms).

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSData.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>

static const char *pathACPI[] {
	"/System/Library/Extensions/AppleACPIPlatform.kext/Contents/MacOS/AppleACPIPlatform"
};

static KernelPatcher::KextInfo kextACPI {
	"com.apple.driver.AppleACPIPlatform", pathACPI, arrsize(pathACPI), {true}, {},
	KernelPatcher::KextInfo::Unloaded
};

// ACPICA
static constexpr uint32_t kBitRegWakeStatus = 6;       // ACPI_BITREG_WAKE_STATUS
// ACPI_TABLE_FADT offsets
static constexpr size_t kFadtPm1aEvt = 56, kFadtPm1aCnt = 64, kFadtGpe0 = 80, kFadtPm1EvtLen = 88, kFadtGpe0Len = 92;
// Intel PCH ACPI I/O block (PM1a_EVT is its base)
static constexpr uint16_t kSmiEn = 0x30, kSmiSts = 0x34;
static constexpr uint16_t kSlpTypMask = 0x1C00, kSlpEn = 0x2000;

struct Snapshot {
	uint32_t ms;            // since the first WAK_STS poll
	uint16_t pm1Sts, pm1En;
	uint32_t pm1Cnt, smiEn, smiSts;
	uint32_t gpeSts[4], gpeEn[4];
};

static mach_vm_address_t orgLegacySleep, orgReadBitRegister, orgLeaveSleepStatePrep, orgLeaveSleepState, orgEnterSleepStatePrep;
static uint8_t *gFadt, *gSleepTypeA;
static uint16_t gPm1Evt, gPm1Cnt, gGpe0, gGpe0Half;
static bool gRouted, gPortsOK;

static uint32_t gT1 = 2000, gT2 = 4000, gT3 = 8000, gPtsDelay = 0;

static volatile bool gArmed;
static uint64_t gFirstPoll, gLastPoll;
static uint32_t gStage, gSlpTyp;

static uint32_t gEntries, gStuck, gRetryWrites, gSleptAfterRetry, gBounces, gWokeWhileStuck;
static uint32_t gLastStage;          // stage reached by the most recent S3 attempt (0 = slept at once)
static Snapshot gSnap[3];
static uint32_t gSnapCount;
static bool gLogPending;

static inline uint16_t pin16(uint16_t p) { uint16_t v; __asm__ volatile("inw %w1, %w0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t pin32(uint16_t p) { uint32_t v; __asm__ volatile("inl %w1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void pout16(uint16_t p, uint16_t v) { __asm__ volatile("outw %w0, %w1" : : "a"(v), "Nd"(p)); }

static bool loadPorts() {
	if (gPortsOK) return true;
	if (!gFadt) return false;
	uint32_t evt = *reinterpret_cast<uint32_t *>(gFadt + kFadtPm1aEvt);
	uint32_t cnt = *reinterpret_cast<uint32_t *>(gFadt + kFadtPm1aCnt);
	uint32_t gpe = *reinterpret_cast<uint32_t *>(gFadt + kFadtGpe0);
	uint8_t evtLen = gFadt[kFadtPm1EvtLen], gpeLen = gFadt[kFadtGpe0Len];
	// Sanity: I/O ports, PM1 event block of 4 bytes, control block right behind it (every Intel PCH).
	if (evt < 0x400 || evt > 0xFF00 || evtLen != 4 || cnt != evt + 4) return false;
	gPm1Evt = static_cast<uint16_t>(evt); gPm1Cnt = static_cast<uint16_t>(cnt);
	if (gpe >= 0x400 && gpe <= 0xFF00 && gpeLen >= 8 && gpeLen <= 32 && !(gpeLen & 7)) {
		gGpe0 = static_cast<uint16_t>(gpe); gGpe0Half = gpeLen / 2;
	}
	gPortsOK = true;
	return true;
}

static void snapshot(uint32_t ms) {
	if (gSnapCount >= arrsize(gSnap)) return;
	Snapshot &s = gSnap[gSnapCount++];
	s.ms = ms;
	s.pm1Sts = pin16(gPm1Evt); s.pm1En = pin16(gPm1Evt + 2);
	s.pm1Cnt = pin32(gPm1Cnt);
	s.smiEn = pin32(gPm1Evt + kSmiEn); s.smiSts = pin32(gPm1Evt + kSmiSts);
	for (uint32_t i = 0; i < 4; i++) {
		bool have = gGpe0 && i * 4 < gGpe0Half;
		s.gpeSts[i] = have ? pin32(static_cast<uint16_t>(gGpe0 + i * 4)) : 0;
		s.gpeEn[i]  = have ? pin32(static_cast<uint16_t>(gGpe0 + gGpe0Half + i * 4)) : 0;
	}
}

static void writeSleepEnable() {
	uint16_t v = static_cast<uint16_t>((pin16(gPm1Cnt) & ~(kSlpTypMask | kSlpEn)) | gSlpTyp);
	pout16(gPm1Cnt, v);
	pout16(gPm1Cnt, v | kSlpEn);
	gRetryWrites++;
}

// Runs with interrupts off on the only running CPU: no locks, no logging, no blocking.
static uint32_t wrapReadBitRegister(uint32_t id, uint32_t *value) {
	uint32_t st = FunctionCast(wrapReadBitRegister, orgReadBitRegister)(id, value);
	if (!gArmed || id != kBitRegWakeStatus || st != 0 || !value)
		return st;
	if (*value) {                       // a real wake event arrived while we were still running
		if (gStage) gWokeWhileStuck++;
		gLastStage = gStage; gArmed = false;
		return st;
	}
	uint64_t now = mach_absolute_time();          // ns on x86, TSC based: fine with interrupts off
	// The stuck loop polls every few microseconds. A long gap means this is not that loop (or the CPU was
	// away, e.g. in SMM, or really slept): start counting again.
	if (!gFirstPoll || now - gLastPoll > 500ULL * 1000 * 1000) {
		gFirstPoll = now; gLastPoll = now;
		return st;
	}
	gLastPoll = now;
	uint32_t ms = static_cast<uint32_t>((now - gFirstPoll) / 1000000ULL);
	if (gStage == 0 && ms >= gT1) {
		gStuck++; snapshot(ms); writeSleepEnable(); gStage = 1;
	} else if (gStage == 1 && ms >= gT2) {
		snapshot(ms); writeSleepEnable(); gStage = 2;
	} else if (gStage == 2 && ms >= gT3) {
		snapshot(ms);
		gBounces++; gLastStage = 3; gArmed = false; gLogPending = true;
		*value = 1;                     // AcpiHwLegacySleep returns; XNU: "sleep failed, no cpu context lost"
	}
	return st;
}

static uint32_t wrapLegacySleep(uint8_t state) {
	gArmed = false;
	if (state == 3 && loadPorts()) {
		// SLP_TYP for S3: what ACPICA itself is about to write (AcpiGbl_SleepTypeA); \_S3 = 5 on this board.
		gSlpTyp = ((gSleepTypeA ? *gSleepTypeA : 5u) << 10) & kSlpTypMask;
		gFirstPoll = gLastPoll = 0; gStage = 0; gSnapCount = 0;
		gEntries++;
		gArmed = true;
	}
	uint32_t st = FunctionCast(wrapLegacySleep, orgLegacySleep)(state);
	gArmed = false;        // only reached when the platform did not sleep
	return st;
}

// First ACPICA call after a real S3 wake (thread context, interrupts still off): AcpiHwLegacySleep never
// returned, so close the bookkeeping of that attempt here.
static uint32_t wrapLeaveSleepStatePrep(uint8_t state) {
	if (gArmed) {
		gArmed = false;
		gLastStage = gStage;
		if (gStage) { gSleptAfterRetry++; gLogPending = true; }
	}
	return FunctionCast(wrapLeaveSleepStatePrep, orgLeaveSleepStatePrep)(state);
}

static void logSnapshots();

// \_WAK runs in here: thread context, interrupts on again, so the report of a helped/failed entry can be logged.
static uint32_t wrapLeaveSleepState(uint8_t state) {
	uint32_t st = FunctionCast(wrapLeaveSleepState, orgLeaveSleepState)(state);
	if (gLogPending) { gLogPending = false; logSnapshots(); }
	return st;
}

// \_PTS runs in here, interrupts on, scheduler alive on the boot CPU (the DSDT itself uses Sleep()).
static uint32_t wrapEnterSleepStatePrep(uint8_t state) {
	uint32_t st = FunctionCast(wrapEnterSleepStatePrep, orgEnterSleepStatePrep)(state);
	if (state == 3 && gPtsDelay)
		IOSleep(gPtsDelay);
	return st;
}

static void processKext(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != kextACPI.loadIndex || gRouted)
		return;
	gFadt = reinterpret_cast<uint8_t *>(patcher.solveSymbol(index, "_AcpiGbl_FADT"));
	if (!gFadt) {
		SYSLOG("p15sg", "AcpiGbl_FADT not found (patcher error %d): nothing patched", patcher.getError());
		patcher.clearError();
		return;
	}
	gSleepTypeA = reinterpret_cast<uint8_t *>(patcher.solveSymbol(index, "_AcpiGbl_SleepTypeA"));
	patcher.clearError();
	KernelPatcher::RouteRequest requests[] {
		{"_AcpiHwLegacySleep", wrapLegacySleep, orgLegacySleep},
		{"_AcpiReadBitRegister", wrapReadBitRegister, orgReadBitRegister},
		{"_AcpiLeaveSleepStatePrep", wrapLeaveSleepStatePrep, orgLeaveSleepStatePrep},
		{"_AcpiLeaveSleepState", wrapLeaveSleepState, orgLeaveSleepState},
		{"_AcpiEnterSleepStatePrep", wrapEnterSleepStatePrep, orgEnterSleepStatePrep},
	};
	if (patcher.routeMultiple(index, requests, address, size)) {
		gRouted = true;
		SYSLOG("p15sg", "routed the S3 entry: retry SLP_EN after %u/%u ms, give up after %u ms, _PTS delay %u ms",
		       gT1, gT2, gT3, gPtsDelay);
	} else {
		SYSLOG("p15sg", "routing failed (patcher error %d): nothing patched", patcher.getError());
		patcher.clearError();
	}
}

static const char *bootargOff[] {"-p15sgoff"};
static const char *bootargDebug[] {"-p15sgdbg"};
static const char *bootargBeta[] {"-p15sgbeta"};

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,
	bootargOff, arrsize(bootargOff),
	bootargDebug, arrsize(bootargDebug),
	bootargBeta, arrsize(bootargBeta),
	KernelVersion::Tahoe,
	KernelVersion::Tahoe,
	[]() {
		uint32_t v;
		if (PE_parse_boot_argn("p15sgt1", &v, sizeof(v)) && v >= 200) gT1 = v;
		if (PE_parse_boot_argn("p15sgt2", &v, sizeof(v)) && v > gT1) gT2 = v; else if (gT2 <= gT1) gT2 = gT1 * 2;
		if (PE_parse_boot_argn("p15sgt3", &v, sizeof(v)) && v > gT2) gT3 = v; else if (gT3 <= gT2) gT3 = gT2 * 2;
		if (PE_parse_boot_argn("p15ptsms", &v, sizeof(v)) && v <= 5000) gPtsDelay = v;
		lilu.onKextLoadForce(&kextACPI, 1, processKext);
	}
};

class EXPORT P15SleepGuard : public IOService {
	OSDeclareDefaultStructors(P15SleepGuard)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool serializeProperties(OSSerialize *s) const override;
};

OSDefineMetaClassAndStructors(P15SleepGuard, IOService)

IOService *P15SleepGuard::probe(IOService *provider, SInt32 *score) {
	setProperty("VersionInfo", kextVersion);
	auto service = IOService::probe(provider, score);
	return ADDPR(startSuccess) ? service : nullptr;
}

bool P15SleepGuard::start(IOService *provider) {
	if (!IOService::start(provider))
		return false;
	registerService();
	return ADDPR(startSuccess);
}

static void logSnapshots() {
	SYSLOG("p15sg", "S3 entry needed help: stage %u (1/2 = slept after that many extra SLP_EN writes, 3 = gave up, returned to wake)", gLastStage);
	for (uint32_t i = 0; i < gSnapCount; i++) {
		const Snapshot &s = gSnap[i];
		SYSLOG("p15sg", "  +%u ms: PM1_STS %04x PM1_EN %04x PM1_CNT %08x SMI_EN %08x SMI_STS %08x GPE0_STS %08x %08x %08x %08x GPE0_EN %08x %08x %08x %08x",
		       s.ms, s.pm1Sts, s.pm1En, s.pm1Cnt, s.smiEn, s.smiSts,
		       s.gpeSts[0], s.gpeSts[1], s.gpeSts[2], s.gpeSts[3], s.gpeEn[0], s.gpeEn[1], s.gpeEn[2], s.gpeEn[3]);
	}
}

bool P15SleepGuard::serializeProperties(OSSerialize *s) const {
	auto self = const_cast<P15SleepGuard *>(this);
	if (gLogPending) { gLogPending = false; logSnapshots(); }
	self->setProperty("Routed", gRouted ? kOSBooleanTrue : kOSBooleanFalse);
	self->setProperty("PortsOK", gPortsOK ? kOSBooleanTrue : kOSBooleanFalse);
	self->setProperty("PM1aEventPort", gPm1Evt, 16);
	self->setProperty("GPE0Port", gGpe0, 16);
	self->setProperty("RetryAfterMs1", gT1, 32);
	self->setProperty("RetryAfterMs2", gT2, 32);
	self->setProperty("GiveUpAfterMs", gT3, 32);
	self->setProperty("PTSDelayMs", gPtsDelay, 32);
	self->setProperty("S3Entries", gEntries, 32);
	self->setProperty("StuckEntries", gStuck, 32);
	self->setProperty("ExtraSleepEnableWrites", gRetryWrites, 32);
	self->setProperty("SleptAfterRetry", gSleptAfterRetry, 32);
	self->setProperty("ReturnedToWake", gBounces, 32);
	self->setProperty("WakeEventWhileStuck", gWokeWhileStuck, 32);
	self->setProperty("LastEntryStage", gLastStage, 32);
	self->setProperty("LastSnapshotCount", gSnapCount, 32);
	if (gSnapCount) {
		auto d = OSData::withBytes(gSnap, static_cast<unsigned int>(gSnapCount * sizeof(Snapshot)));
		if (d) { self->setProperty("LastSnapshots", d); d->release(); }
	}
	return IOService::serializeProperties(s);
}
