// P15MEWake: Lilu plugin for the Lenovo P15 Gen 1 (Hackintosh, MacBookPro16,1, macOS 26.7.1 / 25G241).
//
// Problem (found 2026-11-10 from the panic log + the IGFB log lines + disassembly of the CFL framebuffer in
// SystemKernelExtensions.kc): every SECOND wake after a boot hangs for 180 s and panics ("Wake transition timed
// out ... Suspected bundle: com.apple.driver.AppleIntelCFLGraphicsFramebuffer", failure code 0x80 0x27).
//
// AppleIntelFramebufferController::clientNotify(client, wake) keeps one global "Controller Sleeping" flag.
//   client 2 = the framebuffer (AppleIntelFramebuffer::doSetPowerState / hwRestoreState),
//   client 1 = AppleIntelMEClientController (PAVP/HDCP through the Intel ME),
//   client 0 = the accelerator ("does not require PAVP init, not waiting for Controller").
// When client 1 reports "wake" while the flag says Sleeping, it loops
//       while (gControllerSleeping) { unlock; IOSleep(10); lock; }          // no timeout
// inside AppleIntelMEClientController::setPowerState. On this machine the framebuffer's own wake (client 2,
// which clears the flag) only runs AFTER the ME client's setPowerState has returned (first wake: client 1 at
// 18:22:00.026, client 2 at 18:22:00.925), so the loop can never end. The first sleep after a boot does not set
// the flag (client 2's sleep is treated as "repeated sleep!!" because it never reported a wake before), which
// is why the first wake always works and the second one always hangs.
//
// Fix: turn the loop's entry test into an unconditional skip, so the ME client never waits for the framebuffer -
// exactly what already happens on every first wake.
//   clientNotify + 0x21f:  80 3D BE FD 0E 00 01   cmp byte [rip+0xEFDBE], 1    ; gControllerSleeping == 1 ?
//   clientNotify + 0x226:  75 32                  jne +0x32                    ; no  -> go on
//                       -> EB 32                  jmp +0x32                    ; always go on
// The pattern contains this build's RIP displacement, so on another macOS build it simply does not match and
// nothing is patched (see "Patched" in the registry: ioreg -rc P15MEWake).
// Boot-args: -p15meoff (do nothing), -p15medbg, -p15mebeta.

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>

static const char *pathCFLFB[] {
	"/System/Library/Extensions/AppleIntelCFLGraphicsFramebuffer.kext/Contents/MacOS/AppleIntelCFLGraphicsFramebuffer"
};

static KernelPatcher::KextInfo kextCFLFB {
	"com.apple.driver.AppleIntelCFLGraphicsFramebuffer", pathCFLFB, arrsize(pathCFLFB), {}, {},
	KernelPatcher::KextInfo::Unloaded
};

static const uint8_t findWait[]    {0x80, 0x3D, 0xBE, 0xFD, 0x0E, 0x00, 0x01, 0x75, 0x32};
static const uint8_t replaceWait[] {0x80, 0x3D, 0xBE, 0xFD, 0x0E, 0x00, 0x01, 0xEB, 0x32};

static bool seen {false};
static bool patched {false};

static void processKext(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != kextCFLFB.loadIndex || seen)
		return;
	seen = true;
	KernelPatcher::LookupPatch patch {&kextCFLFB, findWait, replaceWait, sizeof(findWait), 1};
	patcher.applyLookupPatch(&patch);
	if (patcher.getError() == KernelPatcher::Error::NoError) {
		patched = true;
		SYSLOG("p15me", "patched clientNotify: the ME client no longer waits for the framebuffer on wake");
	} else {
		SYSLOG("p15me", "clientNotify pattern not found (patcher error %d): nothing patched", patcher.getError());
		patcher.clearError();
	}
}

static const char *bootargOff[] {"-p15meoff"};
static const char *bootargDebug[] {"-p15medbg"};
static const char *bootargBeta[] {"-p15mebeta"};

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,   // not Safe Mode / installer: Safe Mode stays a clean way back
	bootargOff, arrsize(bootargOff),
	bootargDebug, arrsize(bootargDebug),
	bootargBeta, arrsize(bootargBeta),
	KernelVersion::Tahoe,
	KernelVersion::Tahoe,
	[]() {
		lilu.onKextLoadForce(&kextCFLFB, 1, processKext);
	}
};

class EXPORT P15MEWake : public IOService {
	OSDeclareDefaultStructors(P15MEWake)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool serializeProperties(OSSerialize *s) const override;
};

OSDefineMetaClassAndStructors(P15MEWake, IOService)

IOService *P15MEWake::probe(IOService *provider, SInt32 *score) {
	setProperty("VersionInfo", kextVersion);
	auto service = IOService::probe(provider, score);
	return ADDPR(startSuccess) ? service : nullptr;
}

bool P15MEWake::start(IOService *provider) {
	if (!IOService::start(provider))
		return false;
	registerService();
	return ADDPR(startSuccess);
}

bool P15MEWake::serializeProperties(OSSerialize *s) const {
	auto self = const_cast<P15MEWake *>(this);
	self->setProperty("FramebufferSeen", seen ? kOSBooleanTrue : kOSBooleanFalse);
	self->setProperty("Patched", patched ? kOSBooleanTrue : kOSBooleanFalse);
	return IOService::serializeProperties(s);
}
