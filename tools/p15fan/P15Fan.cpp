// P15Fan.kext: lets the p15fand daemon set the ThinkPad P15's fan level through the EC, with failsafes.
//
// Attaches (own IOMatchCategory, next to AppleACPIEC) to the EC's ACPI device (PNP0C09) and calls
// \_SB.PCI0.LPCB.EC.PFAN from SSDT-P15FAN.aml (see mkssdt.py), so every EC access goes through ACPICA and
// Apple's own EC handler, serialized with the firmware's methods.
//
// Root-only user client, selectors:
//   0 fan(index 0/1)        -> (level byte, rpm)
//   1 set(level)            level 0-7 = manual, 0x80 = firmware auto. Each call is also the keepalive.
//   2 temps()               -> EC bytes 0x78-0x7F (TMP0-5), little-endian
// Failsafes, all returning the fans to firmware auto (HFSP = 0x80):
//   - the client that set a manual level closes its connection or dies (the daemon exits / crashes / is killed)
//   - no set() for kWatchdogMs while manual (the daemon hangs, or the machine just woke)
//   - the kext stops
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/c++/OSNumber.h>
#include <kern/clock.h>

#define LOG(fmt, ...) IOLog("P15Fan: " fmt "\n", ##__VA_ARGS__)

static const uint32_t kAuto = 0x80;
static const uint32_t kWatchdogMs = 5000;

class P15FanUserClient;

class P15Fan : public IOService {
  OSDeclareDefaultStructors(P15Fan)
public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;

  IOReturn readFan(uint32_t index, uint64_t *level, uint64_t *rpm);
  IOReturn setLevel(P15FanUserClient *client, uint32_t level);
  IOReturn readTemps(uint64_t *temps);
  IOReturn wakeLeds();
  void clientGone(P15FanUserClient *client);

private:
  IOReturn pfan(uint32_t op, uint32_t arg, UInt64 *result);
  void setAutoLocked(const char *why);
  static void watchdog(OSObject *owner, IOTimerEventSource *sender);

  IOACPIPlatformDevice *fEC = nullptr;
  IOLock *fLock = nullptr;
  IOWorkLoop *fLoop = nullptr;
  IOTimerEventSource *fTimer = nullptr;
  P15FanUserClient *fOwner = nullptr;   // client that set a manual level (not retained; cleared in clientGone)
  bool fManual = false;
  uint64_t fLastSet = 0;                // mach absolute time of the last set()
  uint32_t fLevel = kAuto;
};

OSDefineMetaClassAndStructors(P15Fan, IOService)

IOReturn P15Fan::pfan(uint32_t op, uint32_t arg, UInt64 *result) {
  OSNumber *a = OSNumber::withNumber(op, 32), *b = OSNumber::withNumber(arg, 32);
  if (!a || !b) { if (a) a->release(); if (b) b->release(); return kIOReturnNoMemory; }
  OSObject *params[2] = {a, b};
  UInt64 r = 0;
  IOReturn ret = fEC->evaluateInteger("PFAN", &r, params, 2);
  a->release(); b->release();
  if (result) *result = r;
  return ret;
}

void P15Fan::setAutoLocked(const char *why) {
  IOReturn r = pfan(1, kAuto, nullptr);
  if (fManual || r != kIOReturnSuccess) LOG("fans -> firmware auto (%s)%s", why, r ? " FAILED" : "");
  fManual = false; fOwner = nullptr; fLevel = kAuto;
}

bool P15Fan::start(IOService *provider) {
  if (!IOService::start(provider)) return false;
  fEC = OSDynamicCast(IOACPIPlatformDevice, provider);
  if (!fEC) return false;
  if (fEC->validateObject("PFAN") != kIOReturnSuccess) {
    LOG("no PFAN method under the EC (SSDT-P15FAN.aml not loaded?), not starting");
    return false;
  }
  UInt64 f0 = 0, f1 = 0;
  if (pfan(0, 0, &f0) != kIOReturnSuccess || pfan(0, 1, &f1) != kIOReturnSuccess) {
    LOG("PFAN read failed, not starting");
    return false;
  }
  LOG("fan1 level 0x%02llx %llu rpm, fan2 level 0x%02llx %llu rpm", f0 & 0xff, (f0 >> 8) & 0xffff,
      f1 & 0xff, (f1 >> 8) & 0xffff);
  fLock = IOLockAlloc();
  fLoop = IOWorkLoop::workLoop();
  fTimer = fLoop ? IOTimerEventSource::timerEventSource(this, &P15Fan::watchdog) : nullptr;
  if (!fLock || !fLoop || !fTimer || fLoop->addEventSource(fTimer) != kIOReturnSuccess) {
    LOG("allocation failed");
    stop(provider);
    return false;
  }
  fTimer->setTimeoutMS(1000);
  setProperty("Watchdog ms", kWatchdogMs, 32);
  registerService();
  return true;
}

void P15Fan::stop(IOService *provider) {
  if (fTimer) { fTimer->cancelTimeout(); if (fLoop) fLoop->removeEventSource(fTimer); fTimer->release(); fTimer = nullptr; }
  if (fLoop) { fLoop->release(); fLoop = nullptr; }
  if (fLock) { IOLockLock(fLock); setAutoLocked("stop"); IOLockUnlock(fLock); IOLockFree(fLock); fLock = nullptr; }
  IOService::stop(provider);
}

void P15Fan::watchdog(OSObject *owner, IOTimerEventSource *sender) {
  P15Fan *self = OSDynamicCast(P15Fan, owner);
  if (!self || !self->fLock) return;
  IOLockLock(self->fLock);
  if (self->fManual) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - self->fLastSet, &ns);
    if (ns > (uint64_t)kWatchdogMs * 1000000ULL) self->setAutoLocked("watchdog: no keepalive");
  }
  IOLockUnlock(self->fLock);
  sender->setTimeoutMS(1000);
}

IOReturn P15Fan::readFan(uint32_t index, uint64_t *level, uint64_t *rpm) {
  if (index > 1) return kIOReturnBadArgument;
  UInt64 v = 0;
  IOLockLock(fLock);
  IOReturn r = pfan(0, index, &v);
  IOLockUnlock(fLock);
  *level = v & 0xff; *rpm = (v >> 8) & 0xffff;
  return r;
}

IOReturn P15Fan::setLevel(P15FanUserClient *client, uint32_t level) {
  if (level > 7 && level != kAuto) return kIOReturnBadArgument;
  IOLockLock(fLock);
  IOReturn r;
  if (level == kAuto) {
    setAutoLocked("daemon");
    r = kIOReturnSuccess;
  } else {
    r = pfan(1, level, nullptr);
    if (r == kIOReturnSuccess) {
      if (!fManual || level != fLevel) LOG("fans -> level %u", level);
      fManual = true; fOwner = client; fLevel = level;
      fLastSet = mach_absolute_time();
    }
  }
  IOLockUnlock(fLock);
  return r;
}

IOReturn P15Fan::readTemps(uint64_t *temps) {
  UInt64 v = 0;
  IOLockLock(fLock);
  IOReturn r = pfan(2, 0, &v);
  IOLockUnlock(fLock);
  *temps = v;
  return r;
}

// After S3 the EC keeps the power button / lid LEDs in their "sleeping" blink: the DSDT's _WAK does not touch
// them, Windows and Linux reset them through \_SI._SST(1), and macOS never calls _SST. Do what _SST(1) does,
// minus its BEEP: EC.LED(0, 0x80) power on, LED(0x0A, 0x80) lid logo on, LED(7, 0) standby off.
IOReturn P15Fan::wakeLeds() {
  static const uint32_t seq[3][2] = {{0x00, 0x80}, {0x0A, 0x80}, {0x07, 0x00}};
  if (fEC->validateObject("LED") != kIOReturnSuccess) return kIOReturnUnsupported;
  IOReturn ret = kIOReturnSuccess;
  IOLockLock(fLock);
  for (int i = 0; i < 3; i++) {
    OSNumber *a = OSNumber::withNumber(seq[i][0], 32), *b = OSNumber::withNumber(seq[i][1], 32);
    if (a && b) {
      OSObject *params[2] = {a, b};
      IOReturn r = fEC->evaluateObject("LED", nullptr, params, 2);
      if (r != kIOReturnSuccess) ret = r;
    } else ret = kIOReturnNoMemory;
    if (a) a->release();
    if (b) b->release();
  }
  IOLockUnlock(fLock);
  LOG("LEDs -> awake state%s", ret ? " FAILED" : "");
  return ret;
}

void P15Fan::clientGone(P15FanUserClient *client) {
  if (!fLock) return;
  IOLockLock(fLock);
  if (fManual && fOwner == client) setAutoLocked("daemon disconnected");
  IOLockUnlock(fLock);
}

// ---- user client
class P15FanUserClient : public IOUserClient {
  OSDeclareDefaultStructors(P15FanUserClient)
public:
  bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
  bool start(IOService *provider) override;
  IOReturn clientClose() override;
  IOReturn clientDied() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                          OSObject *target, void *reference) override;
private:
  P15Fan *fFan = nullptr;
  bool fGone = false;
};

OSDefineMetaClassAndStructors(P15FanUserClient, IOUserClient)

IOReturn P15Fan::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) {
  P15FanUserClient *uc = OSTypeAlloc(P15FanUserClient);
  if (!uc) return kIOReturnNoMemory;
  if (!uc->initWithTask(owningTask, securityID, type)) { uc->release(); return kIOReturnNotPrivileged; }
  if (!uc->attach(this) || !uc->start(this)) { uc->detach(this); uc->release(); return kIOReturnError; }
  *handler = uc;
  return kIOReturnSuccess;
}

bool P15FanUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type) {
  if (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) return false;
  return IOUserClient::initWithTask(owningTask, securityID, type);
}

bool P15FanUserClient::start(IOService *provider) {
  fFan = OSDynamicCast(P15Fan, provider);
  return fFan && IOUserClient::start(provider);
}

IOReturn P15FanUserClient::clientClose() {
  if (!fGone) { fGone = true; fFan->clientGone(this); }
  terminate();
  return kIOReturnSuccess;
}

IOReturn P15FanUserClient::clientDied() {
  return clientClose();
}

IOReturn P15FanUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                                          IOExternalMethodDispatch *, OSObject *, void *) {
  const uint64_t *in = a->scalarInput; uint64_t *out = a->scalarOutput;
  if (fGone) return kIOReturnNotAttached;
  switch (selector) {
  case 0:
    if (a->scalarInputCount != 1 || a->scalarOutputCount != 2) return kIOReturnBadArgument;
    return fFan->readFan((uint32_t)in[0], &out[0], &out[1]);
  case 1:
    if (a->scalarInputCount != 1 || in[0] > 0xff) return kIOReturnBadArgument;
    return fFan->setLevel(this, (uint32_t)in[0]);
  case 2:
    if (a->scalarInputCount != 0 || a->scalarOutputCount != 1) return kIOReturnBadArgument;
    return fFan->readTemps(&out[0]);
  case 3:
    if (a->scalarInputCount != 0) return kIOReturnBadArgument;
    return fFan->wakeLeds();
  default:
    return kIOReturnUnsupported;
  }
}
