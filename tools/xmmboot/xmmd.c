// xmmd: userspace IOSM host for the P15 4G modem (Intel XMM7560 = Fibocom L860-GL-16) via XMMBoot.kext.
// Port of the bring-up parts of Linux drivers/net/wwan/iosm (GPL-2.0-only; ref/linux-wwan): iosm_ipc_protocol.c
// (shared memory layout), iosm_ipc_protocol_ops.c (message ring, TD rings), iosm_ipc_imem.c (IPC INIT -> RUNNING,
// channel open), iosm_ipc_chnl_cfg.c (AT channel = pipes 4/5). Data (MUX lite) is not here yet.
//
//   sudo xmmd run                 bring IPC up, open the AT channel, serve it on a pty (path in /var/run/xmmd.tty);
//                                 Ctrl-C / SIGTERM puts the modem IPC back to UNINIT
//   sudo xmmd at "AT+CPIN?" [ms]  send one AT command through the running daemon, print the reply
//   sudo xmmd unlock              Lenovo FCC unlock (challenge/response, see PLAN.md), then AT+CFUN=1
//   sudo screen $(cat /var/run/xmmd.tty)   interactive AT terminal
#include <IOKit/IOKitLib.h>
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define TTY_FILE "/var/run/xmmd.tty"

// ---- IOSM shared memory (iosm_ipc_protocol.h / iosm_ipc_protocol_ops.h), x86-64 layout = Linux layout
#define MAX_PIPES 24
#define MSG_ENTRIES 128
struct ctx_info {
	uint64_t device_info_addr, head_array, tail_array, msg_head, msg_tail, msg_ring_addr;
	uint16_t msg_ring_entries;
	uint8_t msg_irq_vector, device_info_irq_vector;
};
struct dev_info { uint32_t execution_stage, ipc_status, device_sleep_notification; };
union msg_entry {
	struct { uint64_t tdr_addr; uint16_t tdr_entries; uint8_t pipe_nr, type; uint32_t irq_vector, backoff, cs; } open_pipe;
	struct { uint32_t r1[2]; uint16_t r2; uint8_t pipe_nr, type; uint32_t r3, r4, cs; } close_pipe;
	struct { uint32_t r1[2]; uint8_t target, state, r2, type; uint32_t r3, r4, cs; } sleep;
	struct { uint32_t r1[2]; uint16_t r2; uint8_t reset_enable, type; uint32_t r3, r4, cs; } feature;
	struct { uint32_t r1[2]; uint8_t r2[3]; uint8_t type; uint32_t r3, r4, cs; } common;
};
struct ap_shm {
	struct ctx_info ci;
	struct dev_info device_info;
	uint32_t msg_head;
	uint32_t head_array[MAX_PIPES];
	uint32_t msg_tail;
	uint32_t tail_array[MAX_PIPES];
	union msg_entry msg_ring[MSG_ENTRIES];
};
struct td { uint64_t addr; uint32_t scs; uint32_t next; } __attribute__((packed));
_Static_assert(sizeof(struct ctx_info) == 56, "ctx_info");
_Static_assert(sizeof(union msg_entry) == 24, "msg_entry");
_Static_assert(offsetof(struct ap_shm, msg_ring) == 272, "msg_ring offset");
_Static_assert(sizeof(struct td) == 16, "td");

enum { MSG_OPEN_PIPE = 1, MSG_CLOSE_PIPE = 2, MSG_SLEEP = 4, MSG_FEATURE_SET = 0xF0 };
enum { IPC_UNINIT = 0, IPC_INIT = 1, IPC_RUNNING = 2 };
enum { DB_HPDA = 0, DB_IPC = 1, DB_SLEEP = 2 };
enum { HP_MR = 0, HP_UL_WRITE_TD = 6, HP_DL_PROCESS = 7, HP_CDEV_OPEN = 9 };
#define STAGE_RUN 0x600DF00Du
#define TD_CS_ABORT 4

// ---- DMA region layout (one contiguous buffer below 4 GiB)
#define REGION_SIZE 0x8000
#define OFF_SHM 0x0000
#define OFF_TDR_UL 0x1000
#define OFF_TDR_DL 0x1100
#define OFF_BUF_UL 0x2000
#define OFF_BUF_DL 0x4000
#define AT_TDS 4
#define AT_BUF 2048
#define PIPE_AT_UL 4
#define PIPE_AT_DL 5

static io_connect_t gConn;
static volatile uint8_t *gMem;
static uint64_t gPhys;
static volatile struct ap_shm *gShm;
static volatile int gStop;

static int call(uint32_t sel, const uint64_t *in, uint32_t ni, uint64_t *out, uint32_t no) {
	uint32_t n = no;
	kern_return_t kr = IOConnectCallScalarMethod(gConn, sel, in, ni, out, out ? &n : NULL);
	if (kr != KERN_SUCCESS) { fprintf(stderr, "xmmd: selector %u failed: 0x%x\n", sel, kr); return -1; }
	return 0;
}
static uint32_t rd(uint64_t bar, uint64_t off) { uint64_t in[2] = {bar, off}, out[1] = {0xffffffff}; call(0, in, 2, out, 1); return (uint32_t)out[0]; }
static void wr(uint64_t bar, uint64_t off, uint32_t v) { uint64_t in[3] = {bar, off, v}; call(1, in, 3, NULL, 0); }
static void wr64(uint64_t off, uint64_t v) { wr(2, off, (uint32_t)v); wr(2, off + 4, (uint32_t)(v >> 32)); } // lo-hi like Linux
static void doorbell(int n, uint32_t data) { __sync_synchronize(); wr(0, 0x10 + n * 0x20, data); }
static uint32_t ipcState(void) { return rd(2, 0x60); }
static void msleep(int ms) { usleep(ms * 1000); }
static uint64_t nowMs(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000ull + t.tv_nsec / 1000000; }

// ---- MSI: a thread blocks in irqWait and pokes a pipe so the main loop wakes up
static int gIrqPipe[2];
static void *irqThread(void *arg) {
	(void)arg;
	uint64_t seen = 0, in[2] = {0, 0}, out[1];
	call(8, in, 2, out, 1); seen = out[0];
	while (!gStop) {
		in[0] = seen; in[1] = 500;
		if (call(8, in, 2, out, 1)) break;
		if (out[0] != seen) { seen = out[0]; char c = 1; (void)!write(gIrqPipe[1], &c, 1); }
	}
	return NULL;
}

// ---- message ring (ipc_protocol_free_msg_get / msg_hp_update / msg_process)
static uint32_t gOldMsgTail;
static int msgSend(union msg_entry *m, const char *what) {
	uint32_t head = gShm->msg_head, nh = (head + 1) % MSG_ENTRIES;
	if (nh == gShm->msg_tail) { fprintf(stderr, "xmmd: message ring full\n"); return -1; }
	volatile union msg_entry *e = &gShm->msg_ring[head];
	memcpy((void *)e, m, sizeof(*m));
	__sync_synchronize();
	gShm->msg_head = nh;
	gOldMsgTail = gShm->msg_tail;
	doorbell(DB_HPDA, HP_MR);
	for (uint64_t t0 = nowMs(); nowMs() - t0 < 2000;) {
		__sync_synchronize();
		uint32_t tail = gShm->msg_tail;
		if (tail == nh) {   // one message in flight at a time: done when CP's tail reaches our new head
			uint32_t cs = e->common.cs;
			gOldMsgTail = tail;
			fprintf(stderr, "xmmd: %s -> completion %u%s\n", what, cs, cs == 1 ? " (ok)" : "");
			return cs == 1 ? 0 : -1;
		}
		msleep(2);
	}
	fprintf(stderr, "xmmd: %s -> timeout (msg_tail %u, head %u)\n", what, gShm->msg_tail, gShm->msg_head);
	return -1;
}

// ---- pipes (ipc_protocol_msg_prepipe_open, dl_td_prepare, ul_td_send)
struct pipe { int nr, n; uint32_t oldTail; volatile struct td *tdr; uint64_t tdrPhys; uint32_t bufOff; };
static struct pipe gUl = {PIPE_AT_UL, AT_TDS, 0, NULL, 0, OFF_BUF_UL}, gDl = {PIPE_AT_DL, AT_TDS, 0, NULL, 0, OFF_BUF_DL};

static int pipeOpen(struct pipe *p, uint32_t tdrOff) {
	p->tdr = (volatile struct td *)(gMem + tdrOff);
	p->tdrPhys = gPhys + tdrOff;
	p->oldTail = 0;
	memset((void *)p->tdr, 0, p->n * sizeof(struct td));
	gShm->head_array[p->nr] = 0;
	gShm->tail_array[p->nr] = 0;
	union msg_entry m; memset(&m, 0, sizeof m);
	m.open_pipe.type = MSG_OPEN_PIPE; m.open_pipe.pipe_nr = p->nr; m.open_pipe.tdr_addr = p->tdrPhys;
	m.open_pipe.tdr_entries = p->n; m.open_pipe.irq_vector = 0; m.open_pipe.backoff = 0;
	char what[32]; snprintf(what, sizeof what, "open pipe %d", p->nr);
	return msgSend(&m, what);
}

static int dlFill(struct pipe *p) {   // queue empty DL buffers from head up to hw tail - 1
	int added = 0;
	for (;;) {
		uint32_t head = gShm->head_array[p->nr], tail = gShm->tail_array[p->nr], nh = (head + 1) % p->n;
		if (nh == tail) break;
		p->tdr[head].addr = gPhys + p->bufOff + head * AT_BUF;
		p->tdr[head].scs = AT_BUF & 0xFFFFFF;
		p->tdr[head].next = 0;
		__sync_synchronize();
		gShm->head_array[p->nr] = nh;
		added++;
	}
	return added;
}

static int ulSend(const uint8_t *data, size_t len) {   // one TD per chunk; returns bytes queued
	size_t done = 0;
	while (done < len) {
		uint32_t head = gShm->head_array[gUl.nr], tail = gShm->tail_array[gUl.nr];
		gUl.oldTail = tail;
		if ((head + 1) % gUl.n == tail) break;   // ring full
		size_t c = len - done; if (c > AT_BUF) c = AT_BUF;
		memcpy((void *)(gMem + gUl.bufOff + head * AT_BUF), data + done, c);
		gUl.tdr[head].addr = gPhys + gUl.bufOff + head * AT_BUF;
		gUl.tdr[head].scs = (uint32_t)c & 0xFFFFFF;
		gUl.tdr[head].next = 0;
		__sync_synchronize();
		gShm->head_array[gUl.nr] = (head + 1) % gUl.n;
		done += c;
	}
	if (done) doorbell(DB_HPDA, HP_UL_WRITE_TD);
	return (int)done;
}

static void dlDrain(int masterFd) {   // ipc_imem_dl_pipe_process for the AT pipe
	uint32_t tail = gShm->tail_array[gDl.nr];
	int any = 0;
	while (gDl.oldTail != tail) {
		volatile struct td *t = &gDl.tdr[gDl.oldTail];
		uint32_t scs = t->scs, sz = scs & 0xFFFFFF, cs = scs >> 24;
		if (cs != TD_CS_ABORT && sz <= AT_BUF && sz && masterFd >= 0) {
			const uint8_t *b = (const uint8_t *)(gMem + gDl.bufOff + gDl.oldTail * AT_BUF);
			if (write(masterFd, b, sz) < 0 && errno != EAGAIN) perror("xmmd: pty write");
		}
		gDl.oldTail = (gDl.oldTail + 1) % gDl.n;
		any = 1;
	}
	if (dlFill(&gDl) || any) doorbell(DB_HPDA, HP_DL_PROCESS);
}

static void ipcUninit(void) {
	doorbell(DB_IPC, IPC_UNINIT);
	for (int i = 0; i < 100 && ipcState() != IPC_UNINIT; i++) msleep(2);
	fprintf(stderr, "xmmd: IPC state now %u\n", ipcState());
}

static void onSig(int s) { (void)s; gStop = 1; }

static int openConn(void) {
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XMMBoot"));
	if (!svc) { fprintf(stderr, "XMMBoot.kext not loaded\n"); return -1; }
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &gConn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS) { fprintf(stderr, "IOServiceOpen failed 0x%x (run as root)\n", kr); return -1; }
	return 0;
}

static int run(void) {
	if (openConn()) return 1;
	uint64_t in[2], out[2];
	uint32_t stage = rd(2, 0x00);
	if (stage == 0xffffffff) {   // memory decoding off -> enable it first
		in[0] = 1; in[1] = 0; call(6, in, 2, out, 1); stage = rd(2, 0x00);
	}
	fprintf(stderr, "xmmd: exec stage 0x%08x, IPC state %u\n", stage, ipcState());
	if (stage != STAGE_RUN) { fprintf(stderr, "xmmd: modem not in RUN stage, giving up\n"); return 1; }
	if (ipcState() != IPC_UNINIT) { fprintf(stderr, "xmmd: IPC not UNINIT (earlier run?), resetting it\n"); ipcUninit(); }
	if (ipcState() != IPC_UNINIT) { fprintf(stderr, "xmmd: IPC did not go back to UNINIT\n"); return 1; }

	// Free buffers of earlier runs (modem IPC is UNINIT, nothing DMAs into them), then allocate ours.
	for (uint64_t id = 0; id < 64; id++) { uint64_t i1[1] = {id}; uint32_t n = 0; IOConnectCallScalarMethod(gConn, 5, i1, 1, NULL, &n); }
	in[0] = REGION_SIZE; in[1] = 3;   // contiguous, below 4 GiB
	if (call(2, in, 2, out, 2)) return 1;
	uint64_t id = out[0], pages = out[1];
	mach_vm_address_t va = 0; mach_vm_size_t vs = 0;
	if (IOConnectMapMemory64(gConn, (uint32_t)id, mach_task_self(), &va, &vs, kIOMapAnywhere) != KERN_SUCCESS) { fprintf(stderr, "xmmd: map failed\n"); return 1; }
	gMem = (volatile uint8_t *)va;
	for (uint64_t i = 0; i < pages; i++) {
		uint64_t pi[2] = {id, i}, po[1];
		if (call(3, pi, 2, po, 1)) return 1;
		if (i == 0) gPhys = po[0];
		else if (po[0] != gPhys + i * 0x1000) { fprintf(stderr, "xmmd: DMA region not contiguous\n"); return 1; }
	}
	if (gPhys >> 32) { fprintf(stderr, "xmmd: DMA region above 4 GiB\n"); return 1; }
	fprintf(stderr, "xmmd: DMA region id %llu, %llu pages at phys 0x%llx\n", id, pages, gPhys);
	memset((void *)gMem, 0, REGION_SIZE);
	gShm = (volatile struct ap_shm *)(gMem + OFF_SHM);

	// Context info (ipc_protocol_init)
	uint64_t s = gPhys + OFF_SHM;
	gShm->ci.device_info_addr = s + offsetof(struct ap_shm, device_info);
	gShm->ci.head_array = s + offsetof(struct ap_shm, head_array);
	gShm->ci.tail_array = s + offsetof(struct ap_shm, tail_array);
	gShm->ci.msg_head = s + offsetof(struct ap_shm, msg_head);
	gShm->ci.msg_tail = s + offsetof(struct ap_shm, msg_tail);
	gShm->ci.msg_ring_addr = s + offsetof(struct ap_shm, msg_ring);
	gShm->ci.msg_ring_entries = MSG_ENTRIES;
	gShm->ci.msg_irq_vector = 0;
	gShm->ci.device_info_irq_vector = 0;
	__sync_synchronize();

	// Bus mastering + MSI on, then IPC INIT -> RUNNING (ipc_imem_ipc_init_check)
	in[0] = 1; in[1] = 1; if (call(6, in, 2, out, 1)) return 1;
	fprintf(stderr, "xmmd: PCI command 0x%04llx\n", out[0] & 0xffff);
	in[0] = 1; if (call(7, in, 1, out, 1)) return 1;
	pipe(gIrqPipe); fcntl(gIrqPipe[0], F_SETFL, O_NONBLOCK);
	pthread_t th; pthread_create(&th, NULL, irqThread, NULL);
	signal(SIGINT, onSig); signal(SIGTERM, onSig); signal(SIGPIPE, SIG_IGN);

	doorbell(DB_IPC, IPC_INIT);
	int ok = 0;
	for (int i = 0; i < 500; i++) { if (ipcState() == IPC_INIT) { ok = 1; break; } msleep(20); }
	if (!ok) { fprintf(stderr, "xmmd: modem did not reach IPC INIT (state %u)\n", ipcState()); goto fail; }
	wr64(0x6C, 0); wr64(0x74, 0);   // AP window: everything
	wr64(0x64, s);                  // context info
	doorbell(DB_IPC, IPC_RUNNING);
	ok = 0;
	for (int i = 0; i < 250; i++) {
		__sync_synchronize();
		if (gShm->device_info.ipc_status == IPC_RUNNING) { ok = 1; break; }
		msleep(20);
	}
	fprintf(stderr, "xmmd: device info: stage 0x%08x ipc %u sleep %u; mmio ipc %u\n", gShm->device_info.execution_stage,
	        gShm->device_info.ipc_status, gShm->device_info.device_sleep_notification, ipcState());
	if (!ok) { fprintf(stderr, "xmmd: modem did not reach IPC RUNNING\n"); goto fail; }

	// Runtime entry (ipc_imem_handle_irq): device sleep message + in-band crash signalling. We keep the device
	// awake (EXIT_SLEEP) so no PM handshake is needed.
	union msg_entry m;
	memset(&m, 0, sizeof m); m.sleep.type = MSG_SLEEP; m.sleep.target = 1; m.sleep.state = 1;
	msgSend(&m, "device sleep: stay awake");
	memset(&m, 0, sizeof m); m.feature.type = MSG_FEATURE_SET; m.feature.reset_enable = 1 << 7;
	msgSend(&m, "feature set: in-band crash");

	// AT channel IAT0 = UL pipe 4 / DL pipe 5, 4 TDs, 2 KiB DL buffers (ipc_chnl_cfg)
	if (pipeOpen(&gUl, OFF_TDR_UL) || pipeOpen(&gDl, OFF_TDR_DL)) goto fail;
	dlFill(&gDl);
	doorbell(DB_HPDA, HP_CDEV_OPEN);

	int master = posix_openpt(O_RDWR | O_NOCTTY);
	if (master < 0 || grantpt(master) || unlockpt(master)) { perror("xmmd: pty"); goto fail; }
	const char *sl = ptsname(master);
	int slave = open(sl, O_RDWR | O_NOCTTY);   // held open + raw, so the tty never echoes modem output back
	struct termios tio; tcgetattr(slave, &tio); cfmakeraw(&tio); tcsetattr(slave, TCSANOW, &tio);
	fcntl(master, F_SETFL, O_NONBLOCK);
	FILE *f = fopen(TTY_FILE, "w"); if (f) { fprintf(f, "%s\n", sl); fclose(f); }
	fprintf(stderr, "xmmd: AT port ready on %s (written to %s)\n", sl, TTY_FILE);

	uint8_t buf[4096];
	size_t pend = 0;
	uint64_t lastMmio = nowMs();
	while (!gStop) {
		struct pollfd pf[2] = {{master, POLLIN, 0}, {gIrqPipe[0], POLLIN, 0}};
		poll(pf, 2, 20);
		char c; while (read(gIrqPipe[0], &c, 1) > 0) {}
		if (nowMs() - lastMmio > 1000) {   // shared memory goes stale if the modem resets: watch MMIO too
			lastMmio = nowMs();
			uint32_t st = rd(2, 0x00);
			if (st != STAGE_RUN) {
				fprintf(stderr, "xmmd: modem MMIO exec stage now 0x%08x (%s) - modem reset or left the bus\n", st,
				        st == 0xffffffff ? "gone from PCIe; needs a reboot" : "not RUN");
				unlink(TTY_FILE);
				gStop = 1;
				in[0] = 0; call(7, in, 1, out, 1);
				in[0] = 1; in[1] = 0; call(6, in, 2, out, 1);
				return 1;
			}
		}
		__sync_synchronize();
		if (gShm->device_info.ipc_status != IPC_RUNNING || gShm->device_info.execution_stage != STAGE_RUN) {
			fprintf(stderr, "xmmd: modem left RUN/RUNNING: stage 0x%08x ipc %u\n", gShm->device_info.execution_stage, gShm->device_info.ipc_status);
			break;
		}
		dlDrain(master);
		if (pend < sizeof buf) {
			ssize_t n = read(master, buf + pend, sizeof buf - pend);
			if (n > 0) pend += n;
		}
		if (pend) {
			int sent = ulSend(buf, pend);
			if (sent > 0) { memmove(buf, buf + sent, pend - sent); pend -= sent; }
		}
	}
	fprintf(stderr, "xmmd: stopping\n");
	unlink(TTY_FILE);
fail:
	gStop = 1;
	ipcUninit();
	in[0] = 0; call(7, in, 1, out, 1);
	in[0] = 1; in[1] = 0; call(6, in, 2, out, 1);   // bus mastering off
	return 1;
}

// ---- client side: one AT command through the daemon's pty
static int atOpen(void) {
	char path[128] = {0};
	FILE *f = fopen(TTY_FILE, "r");
	if (!f || !fgets(path, sizeof path, f)) { fprintf(stderr, "xmmd not running (no %s)\n", TTY_FILE); if (f) fclose(f); return -1; }
	fclose(f);
	path[strcspn(path, "\n")] = 0;
	int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) { perror(path); return -1; }
	tcflush(fd, TCIFLUSH);
	return fd;
}

// Sends cmd, collects the reply until a final result code or the timeout. Returns 0 on OK.
static int atCmd(int fd, const char *cmd, int timeoutMs, char *reply, size_t rsz) {
	char line[512]; snprintf(line, sizeof line, "%s\r", cmd);
	tcflush(fd, TCIFLUSH);
	if (write(fd, line, strlen(line)) < 0) { perror("write"); return -1; }
	size_t n = 0; reply[0] = 0;
	for (uint64_t t0 = nowMs(); nowMs() - t0 < (uint64_t)timeoutMs;) {
		struct pollfd pf = {fd, POLLIN, 0};
		poll(&pf, 1, 50);
		ssize_t r = read(fd, reply + n, rsz - 1 - n);
		if (r > 0) {
			n += r; reply[n] = 0;
			if (strstr(reply, "\nOK\r") || strstr(reply, "\nOK\n") || !strncmp(reply, "OK\r", 3)) return 0;
			if (strstr(reply, "ERROR")) return 1;
		}
	}
	return 2;
}

static int atClient(const char *cmd, int timeoutMs) {
	if (!strncasecmp(cmd, "at+cfun=0", 9)) {   // 2026-11-12: CFUN=0 then =1 dropped the modem off PCIe until reboot
		fprintf(stderr, "refusing AT+CFUN=0: on this modem it led to the device leaving the PCIe bus (needs a reboot)\n");
		return 1;
	}
	int fd = atOpen(); if (fd < 0) return 1;
	char reply[8192];
	int rc = atCmd(fd, cmd, timeoutMs, reply, sizeof reply);
	fputs(reply, stdout);
	if (rc == 2) fprintf(stderr, "(timeout, no final result)\n");
	close(fd);
	return rc;
}

static int unlock(void) {
	int fd = atOpen(); if (fd < 0) return 1;
	char reply[4096];
	if (atCmd(fd, "at+gtfcclockgen", 3000, reply, sizeof reply)) { printf("gtfcclockgen failed:\n%s\n", reply); return 1; }
	char *p = strstr(reply, "0x"); if (!p) p = strchr(reply, ':');
	if (!p) { printf("no challenge in reply:\n%s\n", reply); return 1; }
	if (*p == ':') p++;
	uint32_t ch = (uint32_t)strtoul(p, NULL, 0);
	uint8_t msg[8] = {ch, ch >> 8, ch >> 16, ch >> 24, 0x3d, 0xf8, 0xc7, 0x19}, h[32];
	CC_SHA256(msg, 8, h);
	uint32_t resp = h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24;
	printf("challenge 0x%08x -> response %u\n", ch, resp);
	char cmd[64]; snprintf(cmd, sizeof cmd, "at+gtfcclockver=%u", resp);
	int rc = atCmd(fd, cmd, 3000, reply, sizeof reply); printf("%s", reply);
	if (rc) return 1;
	rc = atCmd(fd, "at+gtfcclockmodeunlock", 3000, reply, sizeof reply); printf("%s", reply);
	rc = atCmd(fd, "at+cfun=1", 15000, reply, sizeof reply); printf("%s", reply);
	close(fd);
	return rc;
}

int main(int argc, char **argv) {
	if (argc >= 2 && !strcmp(argv[1], "run")) return run();
	if (argc >= 3 && !strcmp(argv[1], "at")) return atClient(argv[2], argc >= 4 ? atoi(argv[3]) : 5000);
	if (argc >= 2 && !strcmp(argv[1], "unlock")) return unlock();
	fprintf(stderr, "usage: xmmd run | at \"AT...\" [timeout_ms] | unlock\n");
	return 2;
}
