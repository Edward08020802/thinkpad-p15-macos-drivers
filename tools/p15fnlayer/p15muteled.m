// p15muteled: keeps the ThinkPad P15's F1 (speaker mute) and F4 (mic mute) key lights in step with macOS, like
// Linux's audio LED trigger does with thinkpad_acpi's platform::mute / platform::micmute.
// CoreAudio listeners on the default output and input device (mute, volume, device changes) -> P15Keys.kext ->
// HKEY.SSMS (F1 light) / HKEY.MMTS (F4 light). A device counts as muted when it is muted or its volume is 0
// (P15FnLayer's mic mute falls back to input volume 0 on devices without a mute control).
// Re-applies after wake. Needs no permission; run at login by install-agent.sh. Log: ~/Library/Logs/p15muteled.log
#import <AppKit/AppKit.h>
#import <CoreAudio/CoreAudio.h>
#import <IOKit/IOKitLib.h>

static io_connect_t gConn;
static AudioDeviceID gOut, gIn;
static int gLastOut = -1, gLastIn = -1;
static bool gWarned;

static void say(const char *fmt, ...) {
  char t[32]; time_t now = time(NULL); strftime(t, sizeof t, "%F %T", localtime(&now));
  va_list ap; va_start(ap, fmt); fprintf(stderr, "%s p15muteled: ", t); vfprintf(stderr, fmt, ap); va_end(ap);
  fputc('\n', stderr);
}

static bool kset(uint32_t sel, uint64_t on) {
  if (!gConn) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("P15Keys"));
    if (!s) { if (!gWarned) say("P15Keys.kext is not loaded on this boot; lights stay as they are"); gWarned = true; return false; }
    kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0, &gConn);
    IOObjectRelease(s);
    if (kr) { say("open P15Keys failed 0x%x", kr); gConn = 0; return false; }
  }
  uint64_t out = 0; uint32_t nout = sel == 5 ? 1 : 0;
  kern_return_t kr = IOConnectCallScalarMethod(gConn, sel, &on, 1, nout ? &out : NULL, &nout);
  if (kr) { say("P15Keys call %u failed 0x%x", sel, kr); IOServiceClose(gConn); gConn = 0; return false; }
  return true;
}

static AudioDeviceID defaultDevice(bool input) {
  AudioObjectPropertyAddress a = {input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
                                  kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  AudioDeviceID d = 0; UInt32 sz = sizeof d;
  return AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, &d) ? 0 : d;
}

static int isMuted(AudioDeviceID dev, AudioObjectPropertyScope scope) {
  if (!dev) return 0;
  AudioObjectPropertyAddress m = {kAudioDevicePropertyMute, scope, kAudioObjectPropertyElementMain};
  UInt32 v = 0, sz = sizeof v;
  if (AudioObjectHasProperty(dev, &m) && !AudioObjectGetPropertyData(dev, &m, 0, NULL, &sz, &v) && v) return 1;
  AudioObjectPropertyAddress vol = {kAudioDevicePropertyVolumeScalar, scope, kAudioObjectPropertyElementMain};
  if (!AudioObjectHasProperty(dev, &vol)) vol.mElement = 1;
  Float32 f = 1; sz = sizeof f;
  if (AudioObjectHasProperty(dev, &vol) && !AudioObjectGetPropertyData(dev, &vol, 0, NULL, &sz, &f) && f <= 0.0001f) return 1;
  return 0;
}

static void apply(bool force) {
  int o = isMuted(gOut, kAudioObjectPropertyScopeOutput), i = isMuted(gIn, kAudioObjectPropertyScopeInput);
  if (force || o != gLastOut) {
    if (kset(5, o)) { if (o != gLastOut) say("F1 mute light %s", o ? "on" : "off"); gLastOut = o; }
  }
  if (force || i != gLastIn) {
    if (kset(6, i)) { if (i != gLastIn) say("F4 mic-mute light %s", i ? "on" : "off"); gLastIn = i; }
  }
}

static AudioObjectPropertyListenerBlock gChanged;

static void watchDevice(AudioDeviceID dev, AudioObjectPropertyScope scope, bool add) {
  if (!dev) return;
  AudioObjectPropertySelector sels[] = {kAudioDevicePropertyMute, kAudioDevicePropertyVolumeScalar};
  for (int k = 0; k < 2; k++) {
    AudioObjectPropertyAddress a = {sels[k], scope, kAudioObjectPropertyElementWildcard};
    if (add) AudioObjectAddPropertyListenerBlock(dev, &a, dispatch_get_main_queue(), gChanged);
    else AudioObjectRemovePropertyListenerBlock(dev, &a, dispatch_get_main_queue(), gChanged);
  }
}

static void rebind(void) {
  AudioDeviceID o = defaultDevice(false), i = defaultDevice(true);
  if (o != gOut) { watchDevice(gOut, kAudioObjectPropertyScopeOutput, false); gOut = o; watchDevice(gOut, kAudioObjectPropertyScopeOutput, true); }
  if (i != gIn) { watchDevice(gIn, kAudioObjectPropertyScopeInput, false); gIn = i; watchDevice(gIn, kAudioObjectPropertyScopeInput, true); }
  apply(false);
}

int main(void) {
  @autoreleasepool {
    setvbuf(stderr, NULL, _IOLBF, 0);
    gChanged = ^(UInt32 n, const AudioObjectPropertyAddress *addrs) { apply(false); };
    AudioObjectPropertyListenerBlock devChanged = ^(UInt32 n, const AudioObjectPropertyAddress *addrs) { rebind(); };
    AudioObjectPropertySelector sys[] = {kAudioHardwarePropertyDefaultOutputDevice, kAudioHardwarePropertyDefaultInputDevice};
    for (int k = 0; k < 2; k++) {
      AudioObjectPropertyAddress a = {sys[k], kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
      AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &a, dispatch_get_main_queue(), devChanged);
    }
    rebind();
    apply(true);
    say("running; speaker %s, mic %s", gLastOut == 1 ? "muted" : "not muted", gLastIn == 1 ? "muted" : "not muted");
    [[[NSWorkspace sharedWorkspace] notificationCenter] addObserverForName:NSWorkspaceDidWakeNotification object:nil
        queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) { apply(true); }];
    CFRunLoopRun();
  }
  return 0;
}
