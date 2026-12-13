//
//  P15Battery.cpp - battery status for the Lenovo P15 Gen 1 on macOS (Lilu plugin)
//
//  Why the battery is missing: the P15's DSDT reads the battery through 16/32-bit fields in the
//  embedded controller (EC) region (SBRC/SBFC/SBVO/... at EC 0xa0-0xaf, SBCH 32-bit). ACPICA merges
//  EC fields of up to 7 bytes into one region access ("allow full data read from EC address space"),
//  and Apple's handler, AppleACPIEC::ecSpaceHandler, rejects every access that is not exactly 8 bits
//  with AE_BAD_PARAMETER (0x1001). So _BIF/_BIX/_BST fail and SMCBatteryManager sees no battery.
//
//  Fix: route ecSpaceHandler and split a wide access into byte accesses through Apple's own handler,
//  little-endian, as Linux's acpi_ec_space_handler does. 8-bit accesses go straight to Apple's code.
//  Fields wider than 64 bits (128-bit SBMN/SBDN names for _BIF/_BIX) arrive with a byte buffer: see bufferRead.
//  SMCBatteryManager (VirtualSMC) stays the battery driver towards macOS; this kext only makes the
//  ACPI battery methods work. Counters: `ioreg -rc P15Battery -d1` (property "ECWide").
//
//  Boot-args: -p15batoff disables, -p15batdbg logs every wide access, -p15batbeta allows newer macOS.
//  Like every Lilu plugin it is inert in Safe Mode (Lilu does not run there), which is the way back
//  if it ever misbehaves.
//

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSBoolean.h>

// ACPICA status codes as AppleACPIEC returns them
static constexpr uint32_t AE_OK = 0;
static constexpr uint32_t AE_BAD_PARAMETER = 0x1001;
static constexpr uint32_t ACPI_READ = 0, ACPI_WRITE = 1;
static constexpr unsigned long EC_SPACE_SIZE = 0x100;

static const char *pathACPIEC[] {
	"/System/Library/Extensions/AppleACPIPlatform.kext/Contents/PlugIns/AppleACPIEC.kext/Contents/MacOS/AppleACPIEC"
};

// sys[Loaded] = true: AppleACPIEC is in the boot kernel collection and already running when we start
static KernelPatcher::KextInfo kextACPIEC {
	"com.apple.driver.AppleACPIEC", pathACPIEC, arrsize(pathACPIEC), {true}, {}, KernelPatcher::KextInfo::Unloaded
};

// static UInt32 AppleACPIEC::ecSpaceHandler(UInt32 function, unsigned long address, UInt32 bitWidth,
//                                           unsigned long *value, void *handlerContext, void *regionContext)
// = ACPI_ADR_SPACE_HANDLER; handlerContext is the AppleACPIEC instance.
static const char *symEcSpaceHandler = "__ZN11AppleACPIEC14ecSpaceHandlerEjmjPmPvS1_";
using EcSpaceHandler = uint32_t (*)(uint32_t, unsigned long, uint32_t, unsigned long *, void *, void *);
static mach_vm_address_t orgEcSpaceHandler {};

static bool routed {false};
static bool logEvery {false};
static volatile SInt32 nWideReads {0}, nWideWrites {0}, nBufferReads {0}, nByteAccesses {0}, nErrors {0}, nRejected {0};
static volatile SInt32 loggedFirst {0}, loggedBuffer {0};
static volatile UInt32 lastAddress {0}, lastWidth {0}, lastStatus {0};

// Fields wider than 64 bits (the P15's SBMN/SBDN, 128-bit model/device name read by GBIX for _BIF/_BIX).
// Apple's AcpiExExtractFromField (26.7.1, disassembled) only lets such a width reach the handler in its
// "simple case" (field starts at bit 0 and is exactly one access wide): it zeroes the caller's buffer, which
// is at least bitWidth/8 bytes, and passes it as the value pointer; every other path caps the access at 64 bits.
// So value is a byte buffer of bitWidth/8 bytes here, as Linux's EC handler assumes. Reads only.
static uint32_t bufferRead(EcSpaceHandler org, unsigned long address, uint32_t bytes, uint8_t *buffer,
                           void *handlerContext, void *regionContext) {
	for (uint32_t i = 0; i < bytes; i++) {
		unsigned long byte = 0;
		uint32_t status = org(ACPI_READ, address + i, 8, &byte, handlerContext, regionContext);
		OSIncrementAtomic(&nByteAccesses);
		if (status != AE_OK) {
			OSIncrementAtomic(&nErrors);
			lastAddress = static_cast<UInt32>(address + i);
			lastWidth = bytes * 8;
			lastStatus = status;
			SYSLOG("p15bat", "EC buffer read 0x%02lx (byte %u of %u) failed 0x%x", address + i, i, bytes, status);
			return status;
		}
		buffer[i] = static_cast<uint8_t>(byte);
	}
	OSIncrementAtomic(&nBufferReads);
	lastAddress = static_cast<UInt32>(address);
	lastWidth = bytes * 8;
	lastStatus = AE_OK;
	if (logEvery || OSCompareAndSwap(0, 1, reinterpret_cast<volatile UInt32 *>(&loggedBuffer)))
		SYSLOG("p15bat", "EC buffer read 0x%02lx width %u: %02x %02x %02x %02x ...", address, bytes * 8, buffer[0],
		       buffer[1], buffer[2], buffer[3]);
	return AE_OK;
}

static uint32_t wideEcSpaceHandler(uint32_t function, unsigned long address, uint32_t bitWidth,
                                   unsigned long *value, void *handlerContext, void *regionContext) {
	auto org = reinterpret_cast<EcSpaceHandler>(orgEcSpaceHandler);

	// Everything Apple's handler accepts (and everything we do not understand) goes to it unchanged.
	// Wider than 64 bits: reads only (writes would need ACPICA's insert path, which nothing here uses).
	const bool buffer = bitWidth > 64 && function == ACPI_READ;
	if (bitWidth == 8 || bitWidth == 0 || (bitWidth & 7) != 0 || (bitWidth > 64 && !buffer) || value == nullptr ||
	    (function != ACPI_READ && function != ACPI_WRITE)) {
		if (bitWidth != 8)
			OSIncrementAtomic(&nRejected);
		return org(function, address, bitWidth, value, handlerContext, regionContext);
	}

	const uint32_t bytes = bitWidth / 8;
	if (address >= EC_SPACE_SIZE || address + bytes > EC_SPACE_SIZE) {
		OSIncrementAtomic(&nRejected);
		return AE_BAD_PARAMETER;
	}

	if (buffer)
		return bufferRead(org, address, bytes, reinterpret_cast<uint8_t *>(value), handlerContext, regionContext);

	const unsigned long in = *value;
	unsigned long out = 0;
	for (uint32_t i = 0; i < bytes; i++) {
		unsigned long byte = function == ACPI_WRITE ? (in >> (8 * i)) & 0xff : 0;
		uint32_t status = org(function, address + i, 8, &byte, handlerContext, regionContext);
		OSIncrementAtomic(&nByteAccesses);
		if (status != AE_OK) {
			OSIncrementAtomic(&nErrors);
			lastAddress = static_cast<UInt32>(address + i);
			lastWidth = bitWidth;
			lastStatus = status;
			SYSLOG("p15bat", "EC %s 0x%02lx (byte %u of %u) failed 0x%x", function == ACPI_READ ? "read" : "write",
			       address + i, i, bytes, status);
			return status;
		}
		out |= (byte & 0xff) << (8 * i);
	}

	if (function == ACPI_READ) {
		*value = out;
		OSIncrementAtomic(&nWideReads);
	} else {
		OSIncrementAtomic(&nWideWrites);
	}
	lastAddress = static_cast<UInt32>(address);
	lastWidth = bitWidth;
	lastStatus = AE_OK;

	if (logEvery || OSCompareAndSwap(0, 1, reinterpret_cast<volatile UInt32 *>(&loggedFirst)))
		SYSLOG("p15bat", "EC %s 0x%02lx width %u -> 0x%lx", function == ACPI_READ ? "read" : "write", address, bitWidth,
		       function == ACPI_READ ? out : in);
	return AE_OK;
}

static void processKext(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index != kextACPIEC.loadIndex)
		return;
	KernelPatcher::RouteRequest request(symEcSpaceHandler, wideEcSpaceHandler, orgEcSpaceHandler);
	if (patcher.routeMultiple(index, &request, 1, address, size) && orgEcSpaceHandler) {
		routed = true;
		SYSLOG("p15bat", "routed AppleACPIEC::ecSpaceHandler, wide EC accesses are split into bytes");
	} else {
		SYSLOG("p15bat", "failed to route AppleACPIEC::ecSpaceHandler (patcher error %d)", patcher.getError());
		patcher.clearError();
	}
}

static const char *bootargOff[] {"-p15batoff"};
static const char *bootargDebug[] {"-p15batdbg"};
static const char *bootargBeta[] {"-p15batbeta"};

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,   // not Safe Mode / installer: Safe Mode stays a clean way back
	bootargOff, arrsize(bootargOff),
	bootargDebug, arrsize(bootargDebug),
	bootargBeta, arrsize(bootargBeta),
	KernelVersion::BigSur,
	KernelVersion::Tahoe,
	[]() {
		logEvery = checkKernelArgument("-p15batdbg");
		lilu.onKextLoadForce(&kextACPIEC, 1, processKext);
	}
};

// IOService that reports the counters (LILU_CUSTOM_IOKIT_INIT replaces plugin_start's default class).
class EXPORT P15Battery : public IOService {
	OSDeclareDefaultStructors(P15Battery)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	bool serializeProperties(OSSerialize *s) const override;
};

OSDefineMetaClassAndStructors(P15Battery, IOService)

IOService *P15Battery::probe(IOService *provider, SInt32 *score) {
	setProperty("VersionInfo", kextVersion);
	auto service = IOService::probe(provider, score);
	return ADDPR(startSuccess) ? service : nullptr;
}

bool P15Battery::start(IOService *provider) {
	if (!IOService::start(provider))
		return false;
	registerService();
	return ADDPR(startSuccess);
}

static void dictSet(OSDictionary *dict, const char *key, unsigned long long value) {
	auto num = OSNumber::withNumber(value, 64);
	if (num) {
		dict->setObject(key, num);
		num->release();
	}
}

bool P15Battery::serializeProperties(OSSerialize *s) const {
	auto dict = OSDictionary::withCapacity(10);
	if (dict) {
		dict->setObject("Routed", routed ? kOSBooleanTrue : kOSBooleanFalse);
		dictSet(dict, "WideReads", static_cast<UInt32>(nWideReads));
		dictSet(dict, "WideWrites", static_cast<UInt32>(nWideWrites));
		dictSet(dict, "BufferReads", static_cast<UInt32>(nBufferReads));
		dictSet(dict, "ByteAccesses", static_cast<UInt32>(nByteAccesses));
		dictSet(dict, "Errors", static_cast<UInt32>(nErrors));
		dictSet(dict, "PassedThroughNon8", static_cast<UInt32>(nRejected));
		dictSet(dict, "LastAddress", lastAddress);
		dictSet(dict, "LastWidth", lastWidth);
		dictSet(dict, "LastStatus", lastStatus);
		const_cast<P15Battery *>(this)->setProperty("ECWide", dict);
		dict->release();
	}
	return IOService::serializeProperties(s);
}
