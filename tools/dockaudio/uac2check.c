#include <stdio.h>
#include <stdint.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>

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
            IOCFPlugInInterface **plug = NULL;
            SInt32 score = 0;
            if (IOCreatePlugInInterfaceForService(dev, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score) == KERN_SUCCESS && plug) {
                IOUSBDeviceInterface **udev = NULL;
                (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), (LPVOID *)&udev);
                (*plug)->Release(plug);
                if (udev) {
                    // Query UAC2 RANGE (0x02) on Clock Source 0x28, CS_SAM_FREQ_CONTROL (0x01), Interface 0
                    uint8_t buf[64] = {0};
                    IOUSBDevRequest req = {
                        .bmRequestType = USBmakebmRequestType(kUSBIn, kUSBClass, kUSBInterface),
                        .bRequest = 0x02, // UAC2_CS_RANGE
                        .wValue = (0x01 << 8) | 0x00, // SAM_FREQ_CONTROL
                        .wIndex = (0x28 << 8) | 0x00, // Clock Source 0x28, Interface 0
                        .wLength = sizeof(buf),
                        .pData = buf
                    };
                    kern_return_t kr = (*udev)->DeviceRequest(udev, &req);
                    printf("Clock 0x28 RANGE -> kr=0x%x wLenDone=%u\n", kr, req.wLenDone);
                    if (kr == KERN_SUCCESS && req.wLenDone >= 2) {
                        uint16_t n = buf[0] | (buf[1] << 8);
                        printf("  numSubRanges = %u\n", n);
                        for (uint16_t i = 0; i < n && 2 + (i + 1) * 12 <= req.wLenDone; i++) {
                            uint32_t minR = buf[2 + i*12] | (buf[3 + i*12]<<8) | (buf[4 + i*12]<<16) | (buf[5 + i*12]<<24);
                            uint32_t maxR = buf[6 + i*12] | (buf[7 + i*12]<<8) | (buf[8 + i*12]<<16) | (buf[9 + i*12]<<24);
                            uint32_t resR = buf[10+ i*12] | (buf[11+ i*12]<<8) | (buf[12+ i*12]<<16) | (buf[13+ i*12]<<24);
                            printf("  range %u: min=%u Hz max=%u Hz res=%u Hz\n", i, minR, maxR, resR);
                        }
                    }
                    // Query current sample rate CUR (0x01)
                    uint32_t curRate = 0;
                    IOUSBDevRequest curReq = {
                        .bmRequestType = USBmakebmRequestType(kUSBIn, kUSBClass, kUSBInterface),
                        .bRequest = 0x01, // UAC2_CS_CUR
                        .wValue = (0x01 << 8) | 0x00,
                        .wIndex = (0x28 << 8) | 0x00,
                        .wLength = 4,
                        .pData = &curRate
                    };
                    kr = (*udev)->DeviceRequest(udev, &curReq);
                    printf("Clock 0x28 CUR -> kr=0x%x curRate=%u Hz\n", kr, curRate);

                    // Query Feature Unit 0x25 Volume RANGE (CN=1, CS=0x02)
                    uint8_t vbuf[32] = {0};
                    IOUSBDevRequest vreq = {
                        .bmRequestType = USBmakebmRequestType(kUSBIn, kUSBClass, kUSBInterface),
                        .bRequest = 0x02,
                        .wValue = (0x02 << 8) | 0x01, // FU_VOLUME_CONTROL, ch 1
                        .wIndex = (0x25 << 8) | 0x00, // FU 0x25, Interface 0
                        .wLength = sizeof(vbuf),
                        .pData = vbuf
                    };
                    kr = (*udev)->DeviceRequest(udev, &vreq);
                    printf("FU 0x25 Volume RANGE -> kr=0x%x wLenDone=%u\n", kr, vreq.wLenDone);
                    if (kr == KERN_SUCCESS && vreq.wLenDone >= 8) {
                        int16_t minV = vbuf[2] | (vbuf[3]<<8);
                        int16_t maxV = vbuf[4] | (vbuf[5]<<8);
                        int16_t resV = vbuf[6] | (vbuf[7]<<8);
                        printf("  vol range: min=%d (%.2f dB) max=%d (%.2f dB) res=%d\n",
                               minV, minV/256.0, maxV, maxV/256.0, resV);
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
