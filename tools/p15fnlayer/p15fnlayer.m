// p15fnlayer: the macOS version of the Gentoo fn-layer.py (ThinkPad P15 Gen 1, built-in keyboard).
//
// Page Up is fn (hidutil UserKeyMapping, tools/p15keymap: the scancode e0 49 -> 0x49|0x80 = c9 "bit flip" key).
// While it is held:
//   Esc        flips the keyboard controller's real FnLock bit (P15Keys.kext -> HKEY.SMKS 0x1/0x0, GMKS bit 0);
//              the Esc light and the F-row follow, like the factory Fn+Esc
//   Space      keyboard light off -> low -> high (P15Keys.kext -> HKEY.MLCS)
//   F1         mute            F2 / F3   volume down / up       F4  mic mute
//   F5 / F6    brightness down / up      F9  System Settings
//   Left/Right Home / End      Up/Down   Page Up / Page Down (Page Up itself is gone)
//   With FnLock on the controller sends the media keys itself; holding fn turns them back into F-keys.
// Holding a combo repeats it (volume, arrows). Every other key passes through untouched.
// An event tap (needs Accessibility for this app), run at login by a LaunchAgent (install-agent.sh).
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreAudio/CoreAudio.h>
#import <IOKit/IOKitLib.h>

#define MAGIC 0x50313546LL  // marks events we post ourselves, so the tap lets them through

enum {
  kF1 = 0x7a, kF2 = 0x78, kF3 = 0x63, kF4 = 0x76, kF5 = 0x60, kF6 = 0x61, kF9 = 0x65,
  kEsc = 0x35, kSpace = 0x31, kLeft = 0x7b, kRight = 0x7c, kDown = 0x7d, kUp = 0x7e,
  kHome = 0x73, kEnd = 0x77, kPgUp = 0x74, kPgDn = 0x79, kFn = 0x3f,
};
enum { NX_VOLUP = 0, NX_VOLDOWN = 1, NX_BRIGHTUP = 2, NX_BRIGHTDOWN = 3, NX_MUTE = 7 };
enum { A_NONE, A_KEY, A_MEDIA, A_ACTION };

static CFMachPortRef gTap;
static bool gFn;
static struct { int kind, code; } gActive[128];  // what the press of each physical key turned into
static io_connect_t gConn;

static void say(const char *fmt, ...) {
  char t[32]; time_t now = time(NULL); strftime(t, sizeof t, "%F %T", localtime(&now));
  va_list ap; va_start(ap, fmt); fprintf(stderr, "%s p15fnlayer: ", t); vfprintf(stderr, fmt, ap); va_end(ap);
  fputc('\n', stderr);
}

// ---------------- P15Keys.kext (FnLock bit, keyboard light) ----------------
static bool kcall(uint32_t sel, uint64_t *in, uint32_t nin, uint64_t *out) {
  if (!gConn) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("P15Keys"));
    if (!s) { say("P15Keys.kext is not loaded (boot the starter that has it)"); return false; }
    kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0, &gConn);
    IOObjectRelease(s);
    if (kr) { say("open P15Keys failed 0x%x", kr); gConn = 0; return false; }
  }
  uint32_t nout = 1; uint64_t dummy;
  kern_return_t kr = IOConnectCallScalarMethod(gConn, sel, in, nin, out ? out : &dummy, &nout);
  if (kr) { say("P15Keys call %u failed 0x%x", sel, kr); IOServiceClose(gConn); gConn = 0; return false; }
  return true;
}

static void toggleFnLock(void) {
  uint64_t g, r, g2;
  if (!kcall(0, NULL, 0, &g)) return;
  uint64_t on = !(g & 1);
  if (!kcall(1, &on, 1, &r)) return;
  kcall(0, NULL, 0, &g2);
  say("FnLock %s (GMKS 0x%llx -> 0x%llx, SMKS returned 0x%llx)", on ? "on" : "off", g, g2, r);
}

static void cycleKbdLight(void) {
  uint64_t l, r;
  if (!kcall(2, NULL, 0, &l)) return;
  uint64_t cur = l & 3, next = cur >= 2 ? 0 : cur + 1;
  if (kcall(3, &next, 1, &r)) say("keyboard light %llu -> %llu", cur, next);
}

// ---------------- mic mute (default input device) ----------------
static void toggleMicMute(void) {
  AudioObjectPropertyAddress a = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal,
                                  kAudioObjectPropertyElementMain};
  AudioDeviceID dev = 0; UInt32 sz = sizeof dev;
  if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, &dev) || !dev) { say("no input device"); return; }
  AudioObjectPropertyAddress m = {kAudioDevicePropertyMute, kAudioDevicePropertyScopeInput, kAudioObjectPropertyElementMain};
  UInt32 mute = 0; sz = sizeof mute; Boolean settable = false;
  if (AudioObjectHasProperty(dev, &m) && !AudioObjectIsPropertySettable(dev, &m, &settable) && settable &&
      !AudioObjectGetPropertyData(dev, &m, 0, NULL, &sz, &mute)) {
    mute = !mute;
    if (!AudioObjectSetPropertyData(dev, &m, 0, NULL, sizeof mute, &mute)) { say("mic %s", mute ? "muted" : "on"); return; }
  }
  // no mute control: input volume 0 <-> what it was
  static Float32 saved = 0.75f;
  AudioObjectPropertyAddress v = {kAudioDevicePropertyVolumeScalar, kAudioDevicePropertyScopeInput, kAudioObjectPropertyElementMain};
  Float32 vol = 0; sz = sizeof vol;
  if (!AudioObjectHasProperty(dev, &v)) { v.mElement = 1; if (!AudioObjectHasProperty(dev, &v)) { say("mic has no mute or volume"); return; } }
  if (AudioObjectGetPropertyData(dev, &v, 0, NULL, &sz, &vol)) return;
  Float32 nv = vol > 0 ? 0 : saved;
  if (vol > 0) saved = vol;
  AudioObjectSetPropertyData(dev, &v, 0, NULL, sizeof nv, &nv);
  say("mic input volume %.2f -> %.2f", vol, nv);
}

static void openSettings(void) {
  [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:@"/System/Applications/System Settings.app"]];
}

// ---------------- posting ----------------
static void postMedia(int key) {  // one press (down + up)
  for (int down = 1; down >= 0; down--) {
    NSEvent *e = [NSEvent otherEventWithType:NSEventTypeSystemDefined location:NSZeroPoint
                               modifierFlags:(down ? 0xa00 : 0xb00) timestamp:0 windowNumber:0 context:nil
                                     subtype:8 data1:((key << 16) | ((down ? 0xa : 0xb) << 8)) data2:-1];
    CGEventRef c = [e CGEvent];
    CGEventSetIntegerValueField(c, kCGEventSourceUserData, MAGIC);
    CGEventPost(kCGHIDEventTap, c);
  }
}

static void postKey(int code, bool down) {
  CGEventRef c = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, down);
  CGEventSetIntegerValueField(c, kCGEventSourceUserData, MAGIC);
  CGEventPost(kCGHIDEventTap, c);
  CFRelease(c);
}

// ---------------- the layer ----------------
static void decide(int k) {  // physical key k went down while fn is held
  int kind = A_NONE, code = 0;
  switch (k) {
  case kF1: kind = A_MEDIA; code = NX_MUTE; break;
  case kF2: kind = A_MEDIA; code = NX_VOLDOWN; break;
  case kF3: kind = A_MEDIA; code = NX_VOLUP; break;
  case kF5: kind = A_MEDIA; code = NX_BRIGHTDOWN; break;
  case kF6: kind = A_MEDIA; code = NX_BRIGHTUP; break;
  case kLeft: kind = A_KEY; code = kHome; break;
  case kRight: kind = A_KEY; code = kEnd; break;
  case kUp: kind = A_KEY; code = kPgUp; break;
  case kDown: kind = A_KEY; code = kPgDn; break;
  case kEsc: case kSpace: case kF4: case kF9: kind = A_ACTION; code = k; break;
  }
  gActive[k].kind = kind; gActive[k].code = code;
}

static void runAction(int k) {
  switch (k) {
  case kEsc: toggleFnLock(); break;
  case kSpace: cycleKbdLight(); break;
  case kF4: toggleMicMute(); break;
  case kF9: openSettings(); break;
  }
}

static int fkeyForMedia(int nx) {  // FnLock on: the controller sent a media key, fn held -> F-key
  switch (nx) {
  case NX_MUTE: return kF1;
  case NX_VOLDOWN: return kF2;
  case NX_VOLUP: return kF3;
  case NX_BRIGHTDOWN: return kF5;
  case NX_BRIGHTUP: return kF6;
  }
  return -1;
}

static CGEventRef tap(CGEventTapProxy proxy, CGEventType type, CGEventRef ev, void *ctx) {
  if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
    CGEventTapEnable(gTap, true);
    return ev;
  }
  if (CGEventGetIntegerValueField(ev, kCGEventSourceUserData) == MAGIC) return ev;

  if (type == kCGEventFlagsChanged) {
    if (CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode) == kFn)
      gFn = (CGEventGetFlags(ev) & kCGEventFlagMaskSecondaryFn) != 0;
    return ev;
  }

  if (type == kCGEventKeyDown || type == kCGEventKeyUp) {
    int k = (int)CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
    if (k < 0 || k >= 128) return ev;
    bool down = type == kCGEventKeyDown;
    bool rep = CGEventGetIntegerValueField(ev, kCGKeyboardEventAutorepeat) != 0;
    if (down && !rep) {
      if (gFn) decide(k); else gActive[k].kind = A_NONE;
    }
    int kind = gActive[k].kind, code = gActive[k].code;
    if (!down) gActive[k].kind = A_NONE;
    switch (kind) {
    case A_KEY:
      CGEventSetIntegerValueField(ev, kCGKeyboardEventKeycode, code);
      return ev;
    case A_MEDIA:
      if (down) postMedia(code);  // first press and every repeat while held
      return NULL;
    case A_ACTION:
      if (down && !rep) runAction(code);
      return NULL;
    default:
      return ev;
    }
  }

  if ((int)type == (int)NSEventTypeSystemDefined && gFn) {
    NSEvent *e = [NSEvent eventWithCGEvent:ev];
    if (e.subtype != 8) return ev;
    int f = fkeyForMedia((int)((e.data1 >> 16) & 0xffff));
    if (f < 0) return ev;
    postKey(f, ((e.data1 >> 8) & 0xff) == 0xa);
    return NULL;
  }
  return ev;
}

int main(void) {
  @autoreleasepool {
    setvbuf(stderr, NULL, _IOLBF, 0);
    NSDictionary *opt = @{(__bridge id)kAXTrustedCheckOptionPrompt : @YES};
    if (!AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opt)) {
      say("waiting for Accessibility permission (System Settings > Privacy & Security > Accessibility > P15FnLayer)");
      while (!AXIsProcessTrusted()) sleep(2);
    }
    CGEventMask m = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
                    CGEventMaskBit(kCGEventFlagsChanged) | CGEventMaskBit(NSEventTypeSystemDefined);
    gTap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, m, tap, NULL);
    if (!gTap) { say("cannot create the event tap"); return 1; }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), CFMachPortCreateRunLoopSource(NULL, gTap, 0), kCFRunLoopCommonModes);
    CGEventTapEnable(gTap, true);
    uint64_t g;
    if (kcall(0, NULL, 0, &g)) say("running; FnLock is %s (GMKS 0x%llx)", (g & 1) ? "on" : "off", g);
    else say("running; FnLock/keyboard light need P15Keys.kext");
    CFRunLoopRun();
  }
  return 0;
}
