// Raw backlight of the P15's built-in panel through IOGraphics display parameters.
// macOS's own brightness control is missing here: AppleIntelPanelA publishes no "brightness" parameter, so
// DisplayServices reports the display as not adjustable. The framebuffer's raw backlight parameter "bklt"
// (0-65535 on AppleBacklightDisplay) does work, so the Brightness app drives that directly.
#pragma once
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static inline io_service_t bkltDisplay(void) {
	return IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleBacklightDisplay"));
}

// Returns false if the display or the parameter is missing.
static inline bool bkltGet(int32_t *value, int32_t *max) {
	io_service_t d = bkltDisplay();
	if (!d) return false;
	SInt32 v = 0, mn = 0, mx = 0;
	IOReturn r = IODisplayGetIntegerRangeParameter(d, kNilOptions, CFSTR("bklt"), &v, &mn, &mx);
	IOObjectRelease(d);
	if (r != kIOReturnSuccess || mx <= 0) return false;
	*value = v; *max = mx;
	return true;
}

static inline bool bkltSet(int32_t value) {
	io_service_t d = bkltDisplay();
	if (!d) return false;
	IOReturn r = IODisplaySetIntegerParameter(d, kNilOptions, CFSTR("bklt"), value);
	if (r == kIOReturnSuccess) IODisplayCommitParameters(d, kNilOptions);
	IOObjectRelease(d);
	return r == kIOReturnSuccess;
}
#pragma clang diagnostic pop
