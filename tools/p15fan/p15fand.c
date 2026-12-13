// p15fand: a gentler fan curve for the ThinkPad P15, through P15Fan.kext.
//
// The EC's own curve reacts to the CPU package temperature within a second, so every short turbo burst
// (50 -> 85 C for a second or two) spins the fans up. This daemon follows a smoothed temperature instead:
// an exponential moving average (rises with a ~20 s time constant, falls with ~30 s), with hysteresis and a
// rate limit per level step, and hands the fans back to the firmware's own curve when things really get hot.
//
//   p15fand           run the controller (root; installed as LaunchDaemon org.irisxemetal.p15fand)
//   p15fand -s        print the controller's latest state (no root needed)
//   p15fand -r        read the fans and EC sensors directly (root; works with the daemon running)
//   p15fand -l N      hold level N (0-7) to calibrate, until Ctrl-C (root; stop the daemon first)
//
// Failsafes (P15Fan.kext): fans go back to firmware auto if this process exits or dies, or stops sending
// keepalives for 5 s.
//
// System sleep (2026-11-09): user processes keep running while macOS powers drivers down and up, so a 1 Hz
// loop of EC method calls can hit the EC/ACPI mid-transition (every S3 attempt failed to resume after this
// daemon was installed). The run loop therefore registers for system power: on kIOMessageSystemWillSleep it
// hands the fans to firmware auto and stops ALL EC access before acknowledging; access resumes kSettleSecs
// after kIOMessageSystemHasPoweredOn (or at once on kIOMessageSystemWillNotSleep).
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <math.h>
#include <sys/stat.h>
#include "smc.h"

#define STATE_FILE "/var/run/p15fand.state"
#define AUTO 0x80

// ---- the curve (input: max of smoothed CPU package temp and smoothed EC sensors, in C)
// Level n is selected once the input reaches kUp[n]; it drops back below n once input < kUp[n] - kHyst.
static const double kUp[8] = {0, 0, 55, 62, 69, 75, 80, 84};  // level 0 never chosen, level 1 is the floor
static const int kMinLevel = 1;
static const double kHyst = 4.0;
static const double kHandoff = 88.0;      // smoothed input >= this: firmware curve takes over...
static const double kHandback = 80.0;     // ...until the smoothed input is below this again
static const double kCpuHot = 98.0;       // instant CPU >= this for kCpuHotSecs: firmware takes over
static const int kCpuHotSecs = 10;
static const double kTauUp = 20.0, kTauDown = 30.0;   // EMA time constants, seconds
static const int kUpEvery = 2, kDownEvery = 8;        // at most one level step per this many seconds
// EC sensor bytes 0x78-0x7F; 0x7B and 0x7F are not temperatures on this EC (DSDT: TMP0-2 0x78-0x7A,
// TMP3-5 0x7C-0x7E).
static const int kEcSensor[6] = {0, 1, 2, 4, 5, 6};

static io_connect_t gFan;
static volatile sig_atomic_t gStop;

// Sleep gate. gEcLock is held by the run loop for each iteration's EC work and by the power callback, so
// the callback's ack to the kernel happens only after the last EC call has returned.
static const int kSettleSecs = 5;
static pthread_mutex_t gEcLock = PTHREAD_MUTEX_INITIALIZER;
static bool gPaused;              // no EC access (under gEcLock)
static time_t gResumeAt;          // EC access allowed again from this monotonic second (under gEcLock)
static bool gWakeLeds;            // reset the LEDs when EC access resumes after a wake (under gEcLock)
static io_connect_t gRootPort;    // from IORegisterForSystemPower

static void onSignal(int sig) { (void)sig; gStop = 1; }

static io_connect_t fanOpen(void) {
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("P15Fan"));
	if (!svc) return 0;
	io_connect_t c = 0;
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &c);
	IOObjectRelease(svc);
	return kr == KERN_SUCCESS ? c : 0;
}

static int fanRead(int index, int *level, int *rpm) {
	uint64_t in = (uint64_t)index, out[2] = {0};
	uint32_t n = 2;
	if (IOConnectCallScalarMethod(gFan, 0, &in, 1, out, &n) != KERN_SUCCESS) return -1;
	*level = (int)out[0]; *rpm = (int)out[1];
	return 0;
}

static int fanSet(int level) {
	uint64_t in = (uint64_t)level;
	return IOConnectCallScalarMethod(gFan, 1, &in, 1, NULL, NULL) == KERN_SUCCESS ? 0 : -1;
}

// P15Fan 1.0.1+: put the power/lid LEDs back to "awake" (they keep blinking after S3, see P15Fan.cpp).
static int wakeLeds(void) {
	return IOConnectCallScalarMethod(gFan, 3, NULL, 0, NULL, NULL) == KERN_SUCCESS ? 0 : -1;
}

static int ecTemps(uint8_t t[8]) {
	uint64_t out = 0;
	uint32_t n = 1;
	if (IOConnectCallScalarMethod(gFan, 2, NULL, 0, &out, &n) != KERN_SUCCESS) return -1;
	for (int i = 0; i < 8; i++) t[i] = (uint8_t)(out >> (8 * i));
	return 0;
}

static bool cpuTemp(io_connect_t smc, double *t) {
	uint32_t type; uint8_t b[32];
	uint32_t n = smcRead(smc, smcFourCC("TC0P"), &type, b);
	return n && smcDecode(type, b, n, t) && *t > 0 && *t < 125;
}

static bool ecValid(uint8_t v) { return v > 0 && v < 125; }

static void stamp(char *buf, size_t n) {
	time_t now = time(NULL);
	strftime(buf, n, "%Y-%m-%d %H:%M:%S", localtime(&now));
}

static const char *levelName(int level, char *buf) {
	if (level & AUTO) return "auto";
	snprintf(buf, 8, "%d", level & 7);
	return buf;
}

static int readDirect(void) {
	if (!(gFan = fanOpen())) { fprintf(stderr, "P15Fan not available (kext not loaded, or not root)\n"); return 1; }
	io_connect_t smc = smcOpen();
	double cpu = 0;
	if (smc && cpuTemp(smc, &cpu)) printf("CPU package %.0f C\n", cpu);
	uint8_t t[8];
	if (ecTemps(t) == 0) {
		printf("EC sensors 0x78-0x7F:");
		for (int i = 0; i < 8; i++) printf(" %3u", t[i]);
		printf("\n");
	}
	for (int f = 0; f < 2; f++) {
		int level, rpm; char b[8];
		if (fanRead(f, &level, &rpm) == 0) printf("fan%d level %s (0x%02x) %d rpm\n", f + 1, levelName(level, b), level, rpm);
	}
	return 0;
}

static int holdLevel(int level) {
	if (!(gFan = fanOpen())) { fprintf(stderr, "P15Fan not available (kext not loaded, or not root)\n"); return 1; }
	signal(SIGINT, onSignal); signal(SIGTERM, onSignal);
	printf("holding level %d, Ctrl-C returns the fans to auto\n", level);
	while (!gStop) {
		if (fanSet(level)) { fprintf(stderr, "set failed\n"); break; }
		int l1, r1, l2, r2;
		if (fanRead(0, &l1, &r1) == 0 && fanRead(1, &l2, &r2) == 0)
			printf("fan1 0x%02x %4d rpm   fan2 0x%02x %4d rpm\n", l1, r1, l2, r2);
		sleep(1);
	}
	fanSet(AUTO);
	printf("fans back to auto\n");
	return 0;
}

static int showState(void) {
	FILE *f = fopen(STATE_FILE, "r");
	if (!f) { printf("p15fand is not running (no %s)\n", STATE_FILE); return 1; }
	char line[512];
	while (fgets(line, sizeof line, f)) fputs(line, stdout);
	fclose(f);
	return 0;
}

static double ema(double prev, double x) {
	double tau = x > prev ? kTauUp : kTauDown;
	return prev + (x - prev) * (1.0 - exp(-1.0 / tau));
}

static time_t monoSecs(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

// Runs on its own dispatch queue. Acks only after the run loop's current EC work is done (gEcLock).
static void onPower(void *refcon, io_service_t service, natural_t type, void *arg) {
	(void)refcon; (void)service;
	char ts[32];
	switch (type) {
	case kIOMessageCanSystemSleep:
		IOAllowPowerChange(gRootPort, (long)arg);
		break;
	case kIOMessageSystemWillSleep: {
		pthread_mutex_lock(&gEcLock);
		bool ok = gFan && fanSet(AUTO) == 0;
		gPaused = true;
		pthread_mutex_unlock(&gEcLock);
		stamp(ts, sizeof ts);
		printf("%s system sleep: fans -> firmware auto%s, EC access paused\n", ts, ok ? "" : " (set FAILED)");
		IOAllowPowerChange(gRootPort, (long)arg);
		break;
	}
	case kIOMessageSystemWillNotSleep:
	case kIOMessageSystemHasPoweredOn: {
		bool woke = type == kIOMessageSystemHasPoweredOn;
		pthread_mutex_lock(&gEcLock);
		bool was = gPaused;
		gPaused = false;
		gResumeAt = monoSecs() + (woke ? kSettleSecs : 0);
		if (woke) gWakeLeds = true;
		pthread_mutex_unlock(&gEcLock);
		if (was) {
			stamp(ts, sizeof ts);
			printf("%s %s: EC access resumes in %d s\n", ts, woke ? "system woke" : "sleep cancelled", woke ? kSettleSecs : 0);
		}
		break;
	}
	default:
		break;
	}
}

static void writeState(const char *mode, double cpu, double cpuEma, double input, const uint8_t t[8],
                       int l1, int r1, int l2, int r2) {
	FILE *f = fopen(STATE_FILE ".tmp", "w");
	if (!f) return;
	char ts[32], b1[8], b2[8];
	stamp(ts, sizeof ts);
	fprintf(f, "%s  mode %s\n", ts, mode);
	if (t) {
		fprintf(f, "CPU package %.0f C (smoothed %.1f), curve input %.1f\n", cpu, cpuEma, input);
		fprintf(f, "EC sensors 0x78-0x7F:");
		for (int i = 0; i < 8; i++) fprintf(f, " %3u", t[i]);
		fprintf(f, "\nfan1 level %s %d rpm, fan2 level %s %d rpm\n", levelName(l1, b1), r1, levelName(l2, b2), r2);
	}
	fclose(f);
	chmod(STATE_FILE ".tmp", 0644);
	rename(STATE_FILE ".tmp", STATE_FILE);
}

static int run(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGINT, onSignal); signal(SIGTERM, onSignal); signal(SIGHUP, onSignal);
	char ts[32];
	bool warned = false;
	while (!gStop && !(gFan = fanOpen())) {
		if (!warned) { stamp(ts, sizeof ts); printf("%s P15Fan not available yet, waiting\n", ts); warned = true; }
		sleep(10);
	}
	io_connect_t smc = 0;
	while (!gStop && !(smc = smcOpen())) sleep(5);
	if (gStop) return 0;

	// Without sleep notifications the loop is not safe across S3: leave the fans to the firmware and idle.
	IONotificationPortRef port = NULL;
	io_object_t notifier = 0;
	gRootPort = IORegisterForSystemPower(NULL, &port, onPower, &notifier);
	if (!gRootPort) {
		fanSet(AUTO);
		IOServiceClose(gFan); gFan = 0;
		stamp(ts, sizeof ts);
		printf("%s IORegisterForSystemPower failed: fans left to firmware auto, curve disabled\n", ts);
		while (!gStop) sleep(60);
		return 1;
	}
	IONotificationPortSetDispatchQueue(port, dispatch_queue_create("org.irisxemetal.p15fand.power", DISPATCH_QUEUE_SERIAL));

	double cpuEma = -1, ecEma[6];
	for (int i = 0; i < 6; i++) ecEma[i] = -1;
	int level = -1;          // current manual level; -1 = firmware auto
	bool handedOff = false;
	int hotSecs = 0, sinceStep = 1000, cpuFails = 0;
	stamp(ts, sizeof ts); printf("%s started (sleep-aware)\n", ts);

	while (!gStop) {
		pthread_mutex_lock(&gEcLock);
		if (gPaused || monoSecs() < gResumeAt) {
			pthread_mutex_unlock(&gEcLock);
			level = -1;              // re-apply (and log) the level once access resumes
			hotSecs = 0; sinceStep = 1000;
			writeState("paused (system sleep/wake)", 0, 0, 0, NULL, 0, 0, 0, 0);
			sleep(1);
			continue;
		}
		if (gWakeLeds) {
			gWakeLeds = false;
			bool ok = wakeLeds() == 0;
			stamp(ts, sizeof ts); printf("%s LEDs -> awake state%s\n", ts, ok ? "" : " (FAILED: P15Fan older than 1.0.1?)");
		}

		double cpu = 0;
		bool cpuOk = cpuTemp(smc, &cpu);
		uint8_t t[8] = {0};
		bool ecOk = ecTemps(t) == 0;
		cpuFails = cpuOk ? 0 : cpuFails + 1;

		if (cpuOk) cpuEma = cpuEma < 0 ? cpu : ema(cpuEma, cpu);
		double ecMax = 0;
		if (ecOk) {
			for (int i = 0; i < 6; i++) {
				uint8_t v = t[kEcSensor[i]];
				if (!ecValid(v)) continue;
				ecEma[i] = ecEma[i] < 0 ? v : ema(ecEma[i], v);
				if (ecEma[i] > ecMax) ecMax = ecEma[i];
			}
		}
		double input = cpuEma > ecMax ? cpuEma : ecMax;
		hotSecs = cpuOk && cpu >= kCpuHot ? hotSecs + 1 : 0;
		sinceStep++;

		// firmware takes over when blind or hot
		const char *why = NULL;
		bool reopen = false;
		if (cpuFails >= 3 || !ecOk) why = "sensor read failed";
		else if (input >= kHandoff) why = "hot (smoothed)";
		else if (hotSecs >= kCpuHotSecs) why = "CPU hot";
		if (why || (handedOff && input >= kHandback)) {
			if (!handedOff || level >= 0) {
				fanSet(AUTO);
				stamp(ts, sizeof ts);
				printf("%s firmware auto: %s (cpu %.0f, smoothed %.1f)\n", ts, why ? why : "still warm", cpu, input);
			}
			handedOff = true; level = -1;
		} else {
			// the curve
			int want = kMinLevel;
			for (int n = 7; n > kMinLevel; n--) if (input >= kUp[n]) { want = n; break; }
			if (level < 0) {
				level = want; sinceStep = 0;   // first set, or back from firmware auto / a sleep
				stamp(ts, sizeof ts); printf("%s level %d (smoothed %.1f)\n", ts, level, input);
			} else if (want > level && sinceStep >= kUpEvery) {
				level++; sinceStep = 0;
				stamp(ts, sizeof ts); printf("%s level %d (smoothed %.1f)\n", ts, level, input);
			} else if (want < level && input < kUp[level] - kHyst && sinceStep >= kDownEvery) {
				level--; sinceStep = 0;
				stamp(ts, sizeof ts); printf("%s level %d (smoothed %.1f)\n", ts, level, input);
			}
			handedOff = false;
			if (fanSet(level)) {
				stamp(ts, sizeof ts); printf("%s set level %d failed, reopening P15Fan\n", ts, level);
				IOServiceClose(gFan); gFan = 0;
				level = -1;
				reopen = true;
			}
		}

		if (!reopen) {
			// state for `p15fand -s`
			int l1 = 0, r1 = 0, l2 = 0, r2 = 0;
			fanRead(0, &l1, &r1); fanRead(1, &l2, &r2);
			writeState(handedOff ? "firmware auto" : "p15fand curve", cpu, cpuEma, input, t, l1, r1, l2, r2);
		}
		pthread_mutex_unlock(&gEcLock);

		if (reopen) {
			io_connect_t c = 0;
			while (!gStop && !(c = fanOpen())) sleep(5);
			pthread_mutex_lock(&gEcLock);
			gFan = c;
			pthread_mutex_unlock(&gEcLock);
			continue;
		}
		sleep(1);
	}
	pthread_mutex_lock(&gEcLock);
	if (!gPaused && gFan) fanSet(AUTO);
	pthread_mutex_unlock(&gEcLock);
	unlink(STATE_FILE);
	stamp(ts, sizeof ts); printf("%s stopped, fans back to firmware auto\n", ts);
	return 0;
}

int main(int argc, char **argv) {
	if (argc == 2 && !strcmp(argv[1], "-s")) return showState();
	if (argc == 2 && !strcmp(argv[1], "-r")) return readDirect();
	if (argc == 3 && !strcmp(argv[1], "-l")) {
		int l = atoi(argv[2]);
		if (l < 0 || l > 7) { fprintf(stderr, "level must be 0-7\n"); return 2; }
		return holdLevel(l);
	}
	if (argc == 2 && !strcmp(argv[1], "-w")) {
		if (!(gFan = fanOpen())) { fprintf(stderr, "P15Fan not available\n"); return 1; }
		int r = wakeLeds();
		printf("LEDs -> awake state%s\n", r ? " FAILED" : "");
		return r ? 1 : 0;
	}
	if (argc == 1) return run();
	fprintf(stderr, "usage: p15fand [-s | -r | -l level | -w]\n");
	return 2;
}
