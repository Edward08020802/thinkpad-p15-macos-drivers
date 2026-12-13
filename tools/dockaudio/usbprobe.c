#include <stdio.h>
#include <stdint.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>

static void dump_desc(const uint8_t *p, size_t len) {
    size_t off = 0;
    while (off + 2 <= len) {
        uint8_t bLen = p[off];
        uint8_t bType = p[off + 1];
        if (bLen < 2 || off + bLen > len) break;
        printf("  [+%03zu] len=%u type=0x%02x:", off, bLen, bType);
        for (uint8_t i = 2; i < bLen; i++) printf(" %02x", p[off + i]);
        if (bType == 0x04 && bLen >= 9) {
            printf("  --> INTERFACE num=%u alt=%u eps=%u class=0x%02x sub=0x%02x proto=0x%02x",
                   p[off+2], p[off+3], p[off+4], p[off+5], p[off+6], p[off+7]);
        } else if (bType == 0x05 && bLen >= 7) {
            uint16_t mps = p[off+4] | (p[off+5] << 8);
            printf("  --> ENDPOINT addr=0x%02x (%s) attr=0x%02x maxPkt=%u (0x%04x) interval=%u",
                   p[off+2], (p[off+2] & 0x80) ? "IN" : "OUT", p[off+3], mps & 0x7ff, mps, p[off+6]);
        }
        printf("\n");
        off += bLen;
    }
}

int main(void) {
    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBDeviceClassName);
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &it) != KERN_SUCCESS) return 1;
    io_service_t dev;
    while ((dev = IOIteratorNext(it))) {
        CFNumberRef vidRef = IORegistryEntryCreateCFProperty(dev, CFSTR("idVendor"), kCFAllocatorDefault, 0);
        CFNumberRef pidRef = IORegistryEntryCreateCFProperty(dev, CFSTR("idProduct"), kCFAllocatorDefault, 0);
        int vid = 0, pid = 0;
        if (vidRef) { CFNumberGetValue(vidRef, kCFNumberIntType, &vid); CFRelease(vidRef); }
        if (pidRef) { CFNumberGetValue(pidRef, kCFNumberIntType, &pid); CFRelease(pidRef); }
        if (vid == 0x17ef && pid == 0x30b0) {
            printf("Found ThinkPad USB-C Dock Audio (0x%04x:0x%04x)\n", vid, pid);
            IOCFPlugInInterface **plug = NULL;
            SInt32 score = 0;
            kern_return_t kr = IOCreatePlugInInterfaceForService(dev, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
            printf("IOCreatePlugInInterfaceForService -> 0x%x\n", kr);
            if (kr == KERN_SUCCESS && plug) {
                IOUSBDeviceInterface **udev = NULL;
                (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), (LPVOID *)&udev);
                (*plug)->Release(plug);
                if (udev) {
                    IOUSBConfigurationDescriptorPtr cfg = NULL;
                    kr = (*udev)->GetConfigurationDescriptorPtr(udev, 0, &cfg);
                    printf("GetConfigurationDescriptorPtr -> 0x%x (wTotalLength=%u)\n", kr, cfg ? OSSwapLittleToHostInt16(cfg->wTotalLength) : 0);
                    if (kr == KERN_SUCCESS && cfg) {
                        dump_desc((const uint8_t *)cfg, OSSwapLittleToHostInt16(cfg->wTotalLength));
                    }
                    (*udev)->Release(udev);
                }
            }
        }
        IOObjectRelease(dev);
    }
    IOObjectRelease(it);
    return 0;
}
