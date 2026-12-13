// P15Keys.kext: lets the P15 Fn layer (p15fnlayer, Page Up = fn) flip the keyboard controller's FnLock bit and set
// the keyboard light, through the ThinkPad HKEY device's own firmware methods. Values measured on Gentoo 2026-11-28
// with acpi_call while the user pressed the factory Fn+Esc (see the Gentoo fn-layer.py):
//   HKEY.GMKS        bit 0 = FnLock: 0x603 on, 0x602 off (the factory Fn+Esc flips exactly this bit)
//   HKEY.SMKS 0x1/0x0  FnLock on / off. Only these two values are ever written here: SMKS with bit 16 set writes
//                    bit 1 instead, a different setting.
//   HKEY.MLCG(0) & 3 keyboard light level 0-2; HKEY.MLCS(level) sets it (what Linux thinkpad_acpi does)
//   HKEY.SSMS 1/0    F1 speaker-mute light on/off (AUDC SMI), HKEY.GSMS reads it back
//   HKEY.MMTS 2/0    F4 mic-mute light on/off (EC.LED 0x0E); both as Linux thinkpad_acpi's platform::mute/micmute
// Attaches to HKEY (_HID LEN0268) with its own IOMatchCategory; does nothing until a client calls it.
//
// User client (any user: only these calls, arguments range-checked), selectors:
//   0 getFnLock()        -> GMKS
//   1 setFnLock(0 | 1)   -> SMKS result
//   2 getKbdLight()      -> MLCG(0)
//   3 setKbdLight(0..2)  -> MLCS result
//   4 getMuteLight()     -> GSMS(0)
//   5 setMuteLight(0|1)  -> SSMS result
//   6 setMicMuteLight(0|1)  MMTS(2 | 0), no result
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/c++/OSNumber.h>

#define LOG(fmt, ...) IOLog("P15Keys: " fmt "\n", ##__VA_ARGS__)

class P15Keys : public IOService {
  OSDeclareDefaultStructors(P15Keys)
public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
  IOReturn call(const char *method, int nargs, uint32_t arg, uint64_t *result, bool noResult = false);

private:
  IOACPIPlatformDevice *fHKEY = nullptr;
  IOLock *fLock = nullptr;
};

OSDefineMetaClassAndStructors(P15Keys, IOService)

IOReturn P15Keys::call(const char *method, int nargs, uint32_t arg, uint64_t *result, bool noResult) {
  OSNumber *a = nullptr;
  OSObject *params[1] = {nullptr};
  if (nargs) {
    a = OSNumber::withNumber(arg, 32);
    if (!a) return kIOReturnNoMemory;
    params[0] = a;
  }
  UInt64 r = 0;
  IOLockLock(fLock);
  IOReturn ret = noResult  // MMTS returns nothing
      ? fHKEY->evaluateObject(method, nullptr, nargs ? params : nullptr, (IOItemCount)nargs)
      : fHKEY->evaluateInteger(method, &r, nargs ? params : nullptr, (IOItemCount)nargs);
  if (ret == kIOReturnSuccess && !strcmp(method, "GMKS")) setProperty("GMKS", r, 32);
  if (ret == kIOReturnSuccess && !strcmp(method, "MLCG")) setProperty("MLCG", r, 32);
  if (ret == kIOReturnSuccess && !strcmp(method, "SSMS")) setProperty("MuteLight", arg, 32);
  if (ret == kIOReturnSuccess && !strcmp(method, "MMTS")) setProperty("MicMuteLight", arg ? 1 : 0, 32);
  IOLockUnlock(fLock);
  if (a) a->release();
  if (result) *result = r;
  return ret;
}

bool P15Keys::start(IOService *provider) {
  if (!IOService::start(provider)) return false;
  fHKEY = OSDynamicCast(IOACPIPlatformDevice, provider);
  if (!fHKEY) return false;
  static const char *need[] = {"GMKS", "SMKS", "MLCG", "MLCS"};
  for (const char *m : need)
    if (fHKEY->validateObject(m) != kIOReturnSuccess) { LOG("HKEY has no %s, not starting", m); return false; }
  static const char *optional[] = {"GSMS", "SSMS", "MMTS"};
  for (const char *m : optional)
    if (fHKEY->validateObject(m) != kIOReturnSuccess) LOG("HKEY has no %s (that light will not work)", m);
  fLock = IOLockAlloc();
  if (!fLock) return false;
  uint64_t g = 0, l = 0;
  IOReturn rg = call("GMKS", 0, 0, &g), rl = call("MLCG", 1, 0, &l);
  LOG("started on HKEY: GMKS=0x%llx (FnLock %s)%s, MLCG=0x%llx (light %llu)%s", g, (g & 1) ? "on" : "off",
      rg ? " READ FAILED" : "", l, l & 3, rl ? " READ FAILED" : "");
  registerService();
  return true;
}

void P15Keys::stop(IOService *provider) {
  if (fLock) { IOLockFree(fLock); fLock = nullptr; }
  IOService::stop(provider);
}

// ---- user client
class P15KeysUserClient : public IOUserClient {
  OSDeclareDefaultStructors(P15KeysUserClient)
public:
  bool start(IOService *provider) override;
  IOReturn clientClose() override;
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                          OSObject *target, void *reference) override;
private:
  P15Keys *fKeys = nullptr;
};

OSDefineMetaClassAndStructors(P15KeysUserClient, IOUserClient)

IOReturn P15Keys::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) {
  P15KeysUserClient *uc = OSTypeAlloc(P15KeysUserClient);
  if (!uc) return kIOReturnNoMemory;
  if (!uc->initWithTask(owningTask, securityID, type)) { uc->release(); return kIOReturnError; }
  if (!uc->attach(this) || !uc->start(this)) { uc->detach(this); uc->release(); return kIOReturnError; }
  *handler = uc;
  return kIOReturnSuccess;
}

bool P15KeysUserClient::start(IOService *provider) {
  fKeys = OSDynamicCast(P15Keys, provider);
  return fKeys && IOUserClient::start(provider);
}

IOReturn P15KeysUserClient::clientClose() {
  terminate();
  return kIOReturnSuccess;
}

IOReturn P15KeysUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                                           IOExternalMethodDispatch *, OSObject *, void *) {
  const uint64_t *in = a->scalarInput;
  uint64_t *out = a->scalarOutputCount ? &a->scalarOutput[0] : nullptr;
  IOReturn r;
  switch (selector) {
  case 0:
    if (a->scalarInputCount != 0) return kIOReturnBadArgument;
    return fKeys->call("GMKS", 0, 0, out);
  case 1:
    if (a->scalarInputCount != 1 || in[0] > 1) return kIOReturnBadArgument;
    r = fKeys->call("SMKS", 1, (uint32_t)in[0], out);
    LOG("FnLock -> %s%s", in[0] ? "on" : "off", r ? " FAILED" : "");
    return r;
  case 2:
    if (a->scalarInputCount != 0) return kIOReturnBadArgument;
    return fKeys->call("MLCG", 1, 0, out);
  case 3:
    if (a->scalarInputCount != 1 || in[0] > 2) return kIOReturnBadArgument;
    return fKeys->call("MLCS", 1, (uint32_t)in[0], out);
  case 4:
    if (a->scalarInputCount != 0) return kIOReturnBadArgument;
    return fKeys->call("GSMS", 1, 0, out);
  case 5:
    if (a->scalarInputCount != 1 || in[0] > 1) return kIOReturnBadArgument;
    return fKeys->call("SSMS", 1, (uint32_t)in[0], out);
  case 6:
    if (a->scalarInputCount != 1 || in[0] > 1) return kIOReturnBadArgument;
    return fKeys->call("MMTS", 1, in[0] ? 2 : 0, nullptr, true);
  default:
    return kIOReturnUnsupported;
  }
}
