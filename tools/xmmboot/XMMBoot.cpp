// XMMBoot: thin kernel side of the P15 4G modem port (Intel XMM7560 = Fibocom L860-GL-16, PCI 8086:7560).
//
// Same split as the NVIDIA stack (tools/nvboot + tools/nvgsp): this kext only gives a root-only user client access
// to the hardware; the protocol (a port of Linux's iosm) runs in userspace (tools/xmmboot/xmmctl.c, later xmmd).
//
// At boot it is PASSIVE: it maps BAR0 (doorbells, 4 KiB) and BAR2 (IOSM scratchpad) and registers its user client.
// It does not enable memory decoding, bus mastering or MSI and never touches MMIO by itself. Everything happens on
// request from the root tool:
//   0 rd32(bar, off) -> val          1 wr32(bar, off, val)
//   2 dmaAlloc(size, flags) -> (id, pages)   flags bit0 contiguous, bit1 below 4 GiB
//   3 dmaPage(id, index) -> phys     4 cfgRd32(off) -> val     5 dmaFree(id)
//   6 setEnables(memory, busMaster) -> PCI command register after the change
//   7 irqEnable(on) -> MSI index used (registers / enables an IOInterruptEventSource on the MSI vector)
//   8 irqWait(seenCount, timeoutMs) -> current count (blocks until the MSI count differs from seenCount)
//   clientMemoryForType(id) maps DMA buffer id into the client.
// Boot-arg xmmboot=0 disables it. Register map and protocol: PLAN.md "4G modem (WWAN) port".

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>

#define LOG(fmt, ...) IOLog("XMMBoot: " fmt "\n", ##__VA_ARGS__)

namespace {
const uint32_t kMaxDmaBufs = 64;
struct DmaBuf { IOBufferMemoryDescriptor *md; IODMACommand *dc; uint32_t pages; };
}

class XMMBoot : public IOService {
  OSDeclareDefaultStructors(XMMBoot)
  friend class XMMBootUserClient;
public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
private:
  IOPCIDevice *fPci = nullptr;
  IOMemoryMap *fMap[2] = {};               // [0] = BAR0, [1] = BAR2
  volatile uint8_t *fBar[2] = {};
  uint64_t fBarLen[2] = {};
  IOLock *fLock = nullptr;                 // serialises MMIO/config/DMA requests
  IOLock *fIrqLock = nullptr;              // irq counter + waiters (never held with fLock)
  IOWorkLoop *fWorkLoop = nullptr;
  IOInterruptEventSource *fIrqSrc = nullptr;
  int fMsiIndex = -1;
  volatile uint64_t fIrqCount = 0;
  DmaBuf fBufs[kMaxDmaBufs] = {};

  int barSlot(uint64_t bar) const { return bar == 0 ? 0 : bar == 2 ? 1 : -1; }
  bool mmioOk(uint64_t bar, uint64_t off) const {
    int s = barSlot(bar);
    return s >= 0 && fBar[s] && !(off & 3) && off + 4 <= fBarLen[s];
  }
  uint32_t rd(uint64_t bar, uint64_t off) { return *reinterpret_cast<volatile uint32_t *>(fBar[barSlot(bar)] + off); }
  void wr(uint64_t bar, uint64_t off, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(fBar[barSlot(bar)] + off) = v; }
  IOReturn dmaAlloc(uint64_t size, uint64_t flags, uint64_t *id, uint64_t *pages);
  IOReturn dmaPage(uint64_t id, uint64_t index, uint64_t *phys);
  IOReturn dmaFree(uint64_t id);
  IOMemoryDescriptor *dmaMd(uint64_t id) { return id < kMaxDmaBufs ? fBufs[id].md : nullptr; }
  uint32_t setEnables(bool mem, bool bm);
  IOReturn irqEnable(bool on, uint64_t *index);
  uint64_t irqWait(uint64_t seen, uint64_t timeoutMs);
  void handleIrq(IOInterruptEventSource *src, int count);
};

OSDefineMetaClassAndStructors(XMMBoot, IOService)

IOService *XMMBoot::probe(IOService *provider, SInt32 *score) {
  uint32_t mode = 1;
  PE_parse_boot_argn("xmmboot", &mode, sizeof(mode));
  if (mode == 0) { LOG("disabled by xmmboot=0"); return nullptr; }
  IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
  if (!pci) return nullptr;
  uint16_t ven = pci->configRead16(kIOPCIConfigVendorID), dev = pci->configRead16(kIOPCIConfigDeviceID);
  if (ven != 0x8086 || (dev != 0x7560 && dev != 0x7360)) return nullptr;
  return IOService::probe(provider, score);
}

bool XMMBoot::start(IOService *provider) {
  if (!IOService::start(provider)) return false;
  fPci = OSDynamicCast(IOPCIDevice, provider);
  if (!fPci) return false;
  fLock = IOLockAlloc();
  fIrqLock = IOLockAlloc();
  if (!fLock || !fIrqLock) return false;
  const UInt8 regs[2] = {kIOPCIConfigBaseAddress0, kIOPCIConfigBaseAddress2};
  for (int i = 0; i < 2; i++) {
    fMap[i] = fPci->mapDeviceMemoryWithRegister(regs[i]);
    if (fMap[i]) {
      fBar[i] = reinterpret_cast<volatile uint8_t *>(fMap[i]->getVirtualAddress());
      fBarLen[i] = fMap[i]->getLength();
    }
    LOG("BAR%d mapped: %s, length 0x%llx", i * 2, fMap[i] ? "yes" : "no", fBarLen[i]);
  }
  // Find the MSI vector (IOSM uses one); registered only on irqEnable.
  for (int i = 0; i < 8; i++) {
    int type = 0;
    if (fPci->getInterruptType(i, &type) != kIOReturnSuccess) break;
    if (type & kIOInterruptTypePCIMessaged) { fMsiIndex = i; break; }
  }
  setProperty("xmmboot-msi-index", (unsigned long long)(uint32_t)fMsiIndex, 32);
  setProperty("xmmboot-command", fPci->configRead16(kIOPCIConfigCommand), 16);
  registerService();
  LOG("ready (passive; command 0x%04x, MSI index %d); user client for root only",
      fPci->configRead16(kIOPCIConfigCommand), fMsiIndex);
  return true;
}

void XMMBoot::stop(IOService *provider) {
  if (fIrqSrc) {
    fIrqSrc->disable();
    if (fWorkLoop) fWorkLoop->removeEventSource(fIrqSrc);
    fIrqSrc->release(); fIrqSrc = nullptr;
  }
  if (fWorkLoop) { fWorkLoop->release(); fWorkLoop = nullptr; }
  for (int i = 0; i < 2; i++) if (fMap[i]) { fMap[i]->release(); fMap[i] = nullptr; fBar[i] = nullptr; }
  // DMA buffers are deliberately not freed: the modem may still be DMAing into them.
  IOService::stop(provider);
}

uint32_t XMMBoot::setEnables(bool mem, bool bm) {
  fPci->setMemoryEnable(mem);
  fPci->setBusMasterEnable(bm);
  uint16_t cmd = fPci->configRead16(kIOPCIConfigCommand);
  LOG("command register now 0x%04x (memory %d, bus master %d requested)", cmd, mem, bm);
  return cmd;
}

void XMMBoot::handleIrq(IOInterruptEventSource *, int) {
  IOLockLock(fIrqLock);
  fIrqCount++;
  IOLockWakeup(fIrqLock, (event_t)&fIrqCount, false);
  IOLockUnlock(fIrqLock);
}

IOReturn XMMBoot::irqEnable(bool on, uint64_t *index) {
  *index = (uint64_t)(int64_t)fMsiIndex;
  if (fMsiIndex < 0) return kIOReturnUnsupported;
  if (on) {
    if (fIrqSrc) return kIOReturnSuccess;
    if (!fWorkLoop) fWorkLoop = IOWorkLoop::workLoop();
    if (!fWorkLoop) return kIOReturnNoMemory;
    fIrqSrc = IOInterruptEventSource::interruptEventSource(
        this, OSMemberFunctionCast(IOInterruptEventAction, this, &XMMBoot::handleIrq), fPci, fMsiIndex);
    if (!fIrqSrc) return kIOReturnNoResources;
    if (fWorkLoop->addEventSource(fIrqSrc) != kIOReturnSuccess) { fIrqSrc->release(); fIrqSrc = nullptr; return kIOReturnError; }
    fIrqSrc->enable();
    LOG("MSI index %d enabled", fMsiIndex);
  } else if (fIrqSrc) {
    fIrqSrc->disable();
    fWorkLoop->removeEventSource(fIrqSrc);
    fIrqSrc->release(); fIrqSrc = nullptr;
    LOG("MSI disabled");
  }
  return kIOReturnSuccess;
}

uint64_t XMMBoot::irqWait(uint64_t seen, uint64_t timeoutMs) {
  if (timeoutMs > 60000) timeoutMs = 60000;
  uint64_t deadline;
  clock_interval_to_deadline((uint32_t)timeoutMs, kMillisecondScale, &deadline);
  IOLockLock(fIrqLock);
  while (fIrqCount == seen) {
    if (IOLockSleepDeadline(fIrqLock, (event_t)&fIrqCount, deadline, THREAD_INTERRUPTIBLE) != THREAD_AWAKENED) break;
  }
  uint64_t now = fIrqCount;
  IOLockUnlock(fIrqLock);
  return now;
}

IOReturn XMMBoot::dmaAlloc(uint64_t size, uint64_t flags, uint64_t *id, uint64_t *pages) {
  if (size == 0 || size > (64ULL << 20)) return kIOReturnBadArgument;
  size = (size + 0xfff) & ~0xfffULL;
  uint32_t slot = kMaxDmaBufs;
  for (uint32_t i = 0; i < kMaxDmaBufs; i++) if (!fBufs[i].md) { slot = i; break; }
  if (slot == kMaxDmaBufs) return kIOReturnNoResources;
  IOOptionBits opt = kIODirectionInOut | ((flags & 1) ? kIOMemoryPhysicallyContiguous : 0);
  uint64_t mask = (flags & 2) ? 0x00000000fffff000ULL : 0x0000fffffffff000ULL;
  IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opt, size, mask);
  if (!md) return kIOReturnNoMemory;
  if (md->prepare() != kIOReturnSuccess) { md->release(); return kIOReturnNoMemory; }
  memset(md->getBytesNoCopy(), 0, size);
  IODMACommand *dc = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0x1000, IODMACommand::kMapped, 0, 1);
  if (!dc || dc->setMemoryDescriptor(md) != kIOReturnSuccess) {
    if (dc) dc->release();
    md->complete(); md->release(); return kIOReturnNoMemory;
  }
  fBufs[slot] = {md, dc, (uint32_t)(size >> 12)};
  *id = slot; *pages = size >> 12;
  return kIOReturnSuccess;
}

IOReturn XMMBoot::dmaPage(uint64_t id, uint64_t index, uint64_t *phys) {
  if (id >= kMaxDmaBufs || !fBufs[id].md || index >= fBufs[id].pages) return kIOReturnBadArgument;
  UInt64 off = index << 12; IODMACommand::Segment64 seg; UInt32 n = 1;
  if (fBufs[id].dc->gen64IOVMSegments(&off, &seg, &n) != kIOReturnSuccess || n != 1) return kIOReturnError;
  *phys = seg.fIOVMAddr;
  return kIOReturnSuccess;
}

IOReturn XMMBoot::dmaFree(uint64_t id) {
  if (id >= kMaxDmaBufs || !fBufs[id].md) return kIOReturnBadArgument;
  fBufs[id].dc->clearMemoryDescriptor(); fBufs[id].dc->release();
  fBufs[id].md->complete(); fBufs[id].md->release();
  fBufs[id] = {};
  return kIOReturnSuccess;
}

// ---- user client (root only)
class XMMBootUserClient : public IOUserClient {
  OSDeclareDefaultStructors(XMMBootUserClient)
public:
  bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
  bool start(IOService *provider) override;
  IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                          OSObject *target, void *reference) override;
  IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
private:
  XMMBoot *fOwner = nullptr;
};

OSDefineMetaClassAndStructors(XMMBootUserClient, IOUserClient)

IOReturn XMMBoot::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) {
  XMMBootUserClient *uc = OSTypeAlloc(XMMBootUserClient);
  if (!uc) return kIOReturnNoMemory;
  if (!uc->initWithTask(owningTask, securityID, type)) { uc->release(); return kIOReturnNotPrivileged; }
  if (!uc->attach(this) || !uc->start(this)) { uc->detach(this); uc->release(); return kIOReturnError; }
  *handler = uc;
  return kIOReturnSuccess;
}

bool XMMBootUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type) {
  if (clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) return false;
  return IOUserClient::initWithTask(owningTask, securityID, type);
}

bool XMMBootUserClient::start(IOService *provider) {
  fOwner = OSDynamicCast(XMMBoot, provider);
  return fOwner && IOUserClient::start(provider);
}

IOReturn XMMBootUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                                           IOExternalMethodDispatch *, OSObject *, void *) {
  const uint64_t *in = a->scalarInput; uint64_t *out = a->scalarOutput;
  uint32_t ni = a->scalarInputCount, no = a->scalarOutputCount;
  if (selector == 8) {   // blocking wait: outside fLock
    if (ni != 2 || no != 1) return kIOReturnBadArgument;
    out[0] = fOwner->irqWait(in[0], in[1]);
    return kIOReturnSuccess;
  }
  IOReturn r = kIOReturnSuccess;
  IOLockLock(fOwner->fLock);
  switch (selector) {
  case 0:
    if (ni != 2 || no != 1 || !fOwner->mmioOk(in[0], in[1])) { r = kIOReturnBadArgument; break; }
    out[0] = fOwner->rd(in[0], in[1]); break;
  case 1:
    if (ni != 3 || !fOwner->mmioOk(in[0], in[1])) { r = kIOReturnBadArgument; break; }
    fOwner->wr(in[0], in[1], (uint32_t)in[2]); break;
  case 2:
    if (ni != 2 || no != 2) { r = kIOReturnBadArgument; break; }
    r = fOwner->dmaAlloc(in[0], in[1], &out[0], &out[1]); break;
  case 3:
    if (ni != 2 || no != 1) { r = kIOReturnBadArgument; break; }
    r = fOwner->dmaPage(in[0], in[1], &out[0]); break;
  case 4:
    if (ni != 1 || no != 1 || in[0] > 0xffc || (in[0] & 3)) { r = kIOReturnBadArgument; break; }
    out[0] = fOwner->fPci->extendedConfigRead32(in[0]); break;
  case 5:
    if (ni != 1) { r = kIOReturnBadArgument; break; }
    r = fOwner->dmaFree(in[0]); break;
  case 6:
    if (ni != 2 || no != 1) { r = kIOReturnBadArgument; break; }
    out[0] = fOwner->setEnables(in[0] != 0, in[1] != 0); break;
  case 7:
    if (ni != 1 || no != 1) { r = kIOReturnBadArgument; break; }
    r = fOwner->irqEnable(in[0] != 0, &out[0]); break;
  default: r = kIOReturnUnsupported;
  }
  IOLockUnlock(fOwner->fLock);
  return r;
}

IOReturn XMMBootUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) {
  IOMemoryDescriptor *md = fOwner->dmaMd(type);
  if (!md) return kIOReturnBadArgument;
  md->retain(); *memory = md; *options = 0;
  return kIOReturnSuccess;
}
