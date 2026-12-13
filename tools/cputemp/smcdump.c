// smcdump: list SMC keys (optionally only those starting with a prefix) with decoded values.
// build/cputemp/smcdump T    -> all temperature keys
#include <stdio.h>
#include <string.h>
#include "smc.h"

int main(int argc, char **argv) {
	const char *prefix = argc > 1 ? argv[1] : "";
	io_connect_t c = smcOpen();
	if (!c) { fprintf(stderr, "cannot open AppleSMC\n"); return 1; }
	uint32_t n = smcKeyCount(c);
	printf("%u keys\n", n);
	for (uint32_t i = 0; i < n; i++) {
		uint32_t key = smcKeyAt(c, i);
		char k[5]; smcFourCCStr(key, k);
		if (strncmp(k, prefix, strlen(prefix)) != 0) continue;
		uint32_t type = 0; uint8_t b[32];
		uint32_t size = smcRead(c, key, &type, b);
		char t[5]; smcFourCCStr(type, t);
		double v;
		if (size && smcDecode(type, b, size, &v)) printf("%s [%s] %.2f\n", k, t, v);
		else {
			printf("%s [%s] %u bytes:", k, t, size);
			for (uint32_t j = 0; j < size; j++) printf(" %02x", b[j]);
			printf("\n");
		}
	}
	IOServiceClose(c);
	return 0;
}
