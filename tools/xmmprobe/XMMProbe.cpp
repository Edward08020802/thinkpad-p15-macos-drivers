// XMMProbe: first step of the P15's 4G modem port (Intel XMM7560 = Fibocom L860-GL-16, PCI 8086:7560) to macOS.
//
// A passive, read-only probe loaded by OpenCore, like tools/nvprobe. It matches the Intel XMM modem in its own
// IOMatchCategory, reads PCI config space (ids, BARs, power state, MSI, PCIe link) and the IOSM "scratchpad"
// registers in BAR2 that Linux's iosm driver reads first (drivers/net/wwan/iosm/iosm_ipc_mmio.c): execution stage
// (ROM/PSI/EBL/RUN/CRASH), chip info, ROM exit code, IPC status, CP version and capabilities. Results go to the
// kernel log ("XMMProbe:") and to its registry entry (`ioreg -r -c XMMProbe -l -w0`, property "XMMProbe").
//
// It never writes MMIO (BAR0 holds the doorbells and is not even read), never rings a doorbell and never changes
// the power state. Boot-args: xmmprobe=0 disables it; xmmprobe=2 additionally turns on PCI memory decoding if the
// firmware left it off (one config-space write), otherwise BAR2 is skipped in that case.
//
// Register offsets and stage/state values: Linux iosm (GPL-2.0), ref/linux-wwan, commit 602042bf29f6.

#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("XMMProbe: " fmt "\n", ##__VA_ARGS__)

class XMMProbe : public IOService {
  OSDeclareDefaultStructors(XMMProbe)
public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
private:
  void readConfig(IOPCIDevice *pci, OSDictionary *out);
  void readScratchpad(volatile uint8_t *sp, uint64_t len, OSDictionary *out);
};

OSDefineMetaClassAndStructors(XMMProbe, IOService)

namespace {

// iosm_ipc_mmio.c
const uint32_t kExecStage = 0x00, kChipInfo = 0x04, kRomExitCode = 0x40, kPsiAddress = 0x54, kPsiSize = 0x5c,
               kIpcStatus = 0x60, kContextInfo = 0x64, kApWinBase = 0x6c, kApWinEnd = 0x74, kCpVersion = 0xf0,
               kCpCapabilities = 0xf4;
const uint32_t kChipInfoSize = 60;          // MMIO_CHIP_INFO_SIZE: byte 1 + 2 must equal this
const uint32_t kScratchpadNeeded = 0xf8;    // last register read is CP_CAPABILITIES (0xf4)
const uint32_t kIosmCpVersion = 0x0100;     // IOSM_CP_VERSION: capabilities valid from here
const uint32_t kUlAggr = 1u << 8, kDlAggr = 1u << 9, kUlFlowCredit = 1u << 21;

const char *execStageName(uint32_t s) {
  switch (s) {
    case 0x600DF00D: return "RUN";        // firmware up, IPC can be started
    case 0x8BADF00D: return "CRASH";
    case 0xBADC0DED: return "CD_READY";   // core dump ready
    case 0xFEEDB007: return "BOOT";       // boot ROM: wants PSI/EBL/firmware from the host (Linux devlink flash)
    case 0xFEEDBEEF: return "PSI";
    case 0xFEEDCAFE: return "EBL";
    case 0xFFFFFFFF: return "INVALID (all ones: no response)";
    default: return "unknown";
  }
}

const char *ipcStateName(uint32_t s) {
  switch (s) {
    case 0: return "UNINIT"; case 1: return "INIT"; case 2: return "RUNNING";
    case 3: return "RECOVERY"; case 4: return "ERROR"; case 5: return "DONT_CARE";
    default: return "unknown";
  }
}

inline uint32_t rd32(volatile uint8_t *b, uint32_t off) { return *reinterpret_cast<volatile uint32_t *>(b + off); }
inline uint8_t rd8(volatile uint8_t *b, uint32_t off) { return *reinterpret_cast<volatile uint8_t *>(b + off); }
inline uint64_t rd64(volatile uint8_t *b, uint32_t off) {      // lo-hi, as Linux io-64-nonatomic-lo-hi
  return rd32(b, off) | static_cast<uint64_t>(rd32(b, off + 4)) << 32;
}

void put(OSDictionary *d, const char *key, uint64_t v, unsigned bits = 32) {
  if (!d) return;
  OSNumber *n = OSNumber::withNumber(v, bits);
  if (n) { d->setObject(key, n); n->release(); }
}

void putStr(OSDictionary *d, const char *key, const char *s) {
  if (!d) return;
  OSString *str = OSString::withCString(s);
  if (str) { d->setObject(key, str); str->release(); }
}

uint32_t gMode = 1;

} // namespace

IOService *XMMProbe::probe(IOService *provider, SInt32 *score) {
  PE_parse_boot_argn("xmmprobe", &gMode, sizeof(gMode));
  if (gMode == 0) { LOG("disabled by xmmprobe=0"); return nullptr; }
  IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
  if (!pci) return nullptr;
  uint16_t ven = pci->configRead16(kIOPCIConfigVendorID), dev = pci->configRead16(kIOPCIConfigDeviceID);
  if (ven != 0x8086 || (dev != 0x7560 && dev != 0x7360)) {
    LOG("ignoring %04x:%04x (not an Intel XMM7360/7560 modem)", ven, dev);
    return nullptr;
  }
  return IOService::probe(provider, score);
}

void XMMProbe::readConfig(IOPCIDevice *pci, OSDictionary *out) {
  struct { uint8_t off; uint8_t size; const char *name; } cfg[] = {
    {0x00, 2, "vendor"}, {0x02, 2, "device"}, {0x04, 2, "command"}, {0x06, 2, "status"},
    {0x08, 4, "class_rev"}, {0x2c, 2, "subsys_vendor"}, {0x2e, 2, "subsys_id"},
    {0x10, 4, "bar0"}, {0x14, 4, "bar1"}, {0x18, 4, "bar2"}, {0x1c, 4, "bar3"}, {0x20, 4, "bar4"},
    {0x24, 4, "bar5"}, {0x3c, 2, "int_line_pin"},
  };
  for (auto &c : cfg) {
    uint32_t v = c.size == 1 ? pci->configRead8(c.off) : c.size == 2 ? pci->configRead16(c.off)
                                                                      : pci->configRead32(c.off);
    LOG("cfg %-14s 0x%02x = 0x%08x", c.name, c.off, v);
    put(out, c.name, v);
  }

  // Capability list: power management (D-state), MSI (iosm uses one vector), PCIe (link).
  UInt8 off = 0;
  if (pci->findPCICapability(kIOPCIPowerManagementCapability, &off) && off) {
    uint16_t pmcsr = pci->configRead16(off + 4);
    LOG("PM cap at 0x%02x: PMCSR 0x%04x -> D%u", off, pmcsr, pmcsr & 3);
    put(out, "pm_pmcsr", pmcsr);
    put(out, "pm_dstate", pmcsr & 3);
  }
  off = 0;
  if (pci->findPCICapability(kIOPCIMSICapability, &off) && off) {
    uint16_t ctl = pci->configRead16(off + 2);
    LOG("MSI cap at 0x%02x: control 0x%04x (enabled %u, %u vectors capable, 64-bit %u)", off, ctl, ctl & 1,
        1u << ((ctl >> 1) & 7), (ctl >> 7) & 1);
    put(out, "msi_control", ctl);
  }
  off = 0;
  if (pci->findPCICapability(kIOPCIPCIExpressCapability, &off) && off) {
    uint16_t lnkctl = pci->configRead16(off + 0x10), lnksta = pci->configRead16(off + 0x12);
    uint32_t devcap2 = pci->configRead32(off + 0x24);
    LOG("PCIe cap at 0x%02x: link control 0x%04x (ASPM %u), link status 0x%04x (gen %u x%u), devcap2 0x%08x", off,
        lnkctl, lnkctl & 3, lnksta, lnksta & 0xf, (lnksta >> 4) & 0x3f, devcap2);
    put(out, "pcie_link_control", lnkctl);
    put(out, "pcie_link_status", lnksta);
    put(out, "pcie_devcap2", devcap2);
  }
}

void XMMProbe::readScratchpad(volatile uint8_t *sp, uint64_t len, OSDictionary *out) {
  uint32_t stage = rd32(sp, kExecStage);
  LOG("BAR2 scratchpad len 0x%llx: exec stage 0x%08x = %s", len, stage, execStageName(stage));
  put(out, "exec_stage", stage);
  putStr(out, "exec_stage_name", execStageName(stage));
  if (stage == 0xffffffff) {
    LOG("scratchpad reads all-ones: modem off, in D3 or link down; stopping");
    return;
  }

  // Chip info: byte 0 version, byte 1 size - 2 (Linux rejects anything but 60 bytes).
  uint8_t chipVer = rd8(sp, kChipInfo), chipSize = static_cast<uint8_t>(rd8(sp, kChipInfo + 1) + 2);
  uint8_t chip[kChipInfoSize];
  for (uint32_t i = 0; i < kChipInfoSize; i++) chip[i] = rd8(sp, kChipInfo + i);
  LOG("chip info version %u size %u (Linux expects %u)", chipVer, chipSize, kChipInfoSize);
  put(out, "chip_info_version", chipVer);
  put(out, "chip_info_size", chipSize);
  if (out) {
    OSData *d = OSData::withBytes(chip, sizeof chip);
    if (d) { out->setObject("chip_info", d); d->release(); }
  }

  uint32_t rom = rd32(sp, kRomExitCode), ipc = rd32(sp, kIpcStatus), psiSize = rd32(sp, kPsiSize);
  uint64_t psi = rd64(sp, kPsiAddress), ctx = rd64(sp, kContextInfo);
  uint64_t winBase = rd64(sp, kApWinBase), winEnd = rd64(sp, kApWinEnd);
  uint32_t cpVer = rd32(sp, kCpVersion), cpCap = rd32(sp, kCpCapabilities);
  LOG("rom exit code 0x%08x, ipc status %u = %s", rom, ipc, ipcStateName(ipc));
  LOG("psi addr 0x%llx size 0x%x, context info 0x%llx, ap window 0x%llx-0x%llx", psi, psiSize, ctx, winBase, winEnd);
  bool capsValid = cpVer >= kIosmCpVersion;
  bool aggr = capsValid && (cpCap & (kUlAggr | kDlAggr));
  LOG("cp version 0x%08x, capabilities 0x%08x -> mux %s, ul flow credit %u", cpVer, cpCap,
      aggr ? "AGGREGATION" : "LITE", capsValid && (cpCap & kUlFlowCredit) ? 1 : 0);
  put(out, "rom_exit_code", rom);
  put(out, "ipc_status", ipc);
  putStr(out, "ipc_status_name", ipcStateName(ipc));
  put(out, "psi_address", psi, 64);
  put(out, "psi_size", psiSize);
  put(out, "context_info", ctx, 64);
  put(out, "ap_win_base", winBase, 64);
  put(out, "ap_win_end", winEnd, 64);
  put(out, "cp_version", cpVer);
  put(out, "cp_capabilities", cpCap);
  putStr(out, "mux_protocol", aggr ? "AGGREGATION" : "LITE");
}

bool XMMProbe::start(IOService *provider) {
  if (!IOService::start(provider)) return false;
  IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
  if (!pci) return false;
  LOG("start (read-only, mode %u)", gMode);

  OSDictionary *out = OSDictionary::withCapacity(40);
  readConfig(pci, out);

  uint16_t cmd = pci->configRead16(kIOPCIConfigCommand);
  if (!(cmd & kIOPCICommandMemorySpace) && gMode == 2) {
    LOG("memory decoding off (command 0x%04x): enabling it (xmmprobe=2)", cmd);
    pci->setMemoryEnable(true);
    cmd = pci->configRead16(kIOPCIConfigCommand);
    put(out, "command_after_enable", cmd);
  }
  if (!(cmd & kIOPCICommandMemorySpace)) {
    LOG("memory decoding off (command 0x%04x), skipping BAR2 (boot-arg xmmprobe=2 enables it)", cmd);
    putStr(out, "result", "memory decoding off");
  } else if (IOMemoryMap *map = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2)) {
    uint64_t len = map->getLength();
    volatile uint8_t *sp = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    put(out, "bar2_length", len, 64);
    if (!sp || len < kScratchpadNeeded) {
      LOG("BAR2 map too small (0x%llx)", len);
      putStr(out, "result", "BAR2 too small");
    } else {
      readScratchpad(sp, len, out);
      putStr(out, "result", "ok");
    }
    map->release();
  } else {
    LOG("BAR2 map failed");
    putStr(out, "result", "BAR2 map failed");
  }
  // BAR0 (doorbells) is only sized, never read: a doorbell register access is how the host talks to the modem.
  if (IOMemoryMap *map0 = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0)) {
    put(out, "bar0_length", map0->getLength(), 64);
    map0->release();
  }

  if (out) { setProperty("XMMProbe", out); out->release(); }
  LOG("done");
  return true;
}

void XMMProbe::stop(IOService *provider) {
  IOService::stop(provider);
}
