// usbreset: re-enumerate ONE USB device (default: ThinkPad USB-C Dock Audio 17ef:30b0) without touching the rest
// of the dock. Captures the device (root: macOS detaches its drivers), then releases it; on release macOS resets
// the device and lets drivers (AppleUSBAudio -> usbaudiod) match again. Like unplugging only that device.
// Build: tools/dockaudio/build.sh    Run: sudo build/dockaudio/usbreset [vid pid]   (hex, e.g. 17ef 30b0)
#import <Foundation/Foundation.h>
#import <IOUSBHost/IOUSBHost.h>
#include <stdlib.h>

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        unsigned vid = 0x17ef, pid = 0x30b0;
        if (argc == 3) { vid = (unsigned)strtoul(argv[1], NULL, 16); pid = (unsigned)strtoul(argv[2], NULL, 16); }
        CFMutableDictionaryRef m = [IOUSBHostDevice createMatchingDictionaryWithVendorID:@(vid) productID:@(pid)
            bcdDevice:nil deviceClass:nil deviceSubclass:nil deviceProtocol:nil speed:nil productIDArray:nil];
        io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, m);   // consumes m
        if (!s) { fprintf(stderr, "usbreset: no USB device %04x:%04x\n", vid, pid); return 2; }
        NSError *e = nil;
        IOUSBHostDevice *d = [[IOUSBHostDevice alloc] initWithIOService:s options:IOUSBHostObjectInitOptionsDeviceCapture
                                                                  queue:nil error:&e interestHandler:nil];
        IOObjectRelease(s);
        if (!d) { fprintf(stderr, "usbreset: capture failed: %s\n", e.description.UTF8String); return 1; }
        printf("usbreset: captured %04x:%04x, releasing (device resets, drivers rematch)\n", vid, pid);
        [d destroy];
        return 0;
    }
}
