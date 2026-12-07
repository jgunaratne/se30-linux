/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Classic: executes a classic 68k Mac OS application binary inside System 8.
 *
 *   Classic [--headless] [--mem KB] [--sysver HEX] <mac_app_path>
 *
 * Installed as "System Folder/Classic". When Mac OS compatibility is enabled
 * in the Classic control panel, the window server starts one isolated Classic
 * process per 68k Mac application opened from the Finder.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "classic.h"

/* Prefer sacrificing a Classic guest over the window server if a small-RAM
 * Mac (e.g. 8 MB SE/30) ever exhausts physical memory. */
static void set_oom_score_adj(int score)
{
	char buf[16];
	int fd, n;

	fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	n = snprintf(buf, sizeof(buf), "%d\n", score);
	if (n > 0 && write(fd, buf, (size_t)n) < 0) {
		/* best effort */
	}
	close(fd);
}

static unsigned long host_avail_mem_kb(void)
{
	FILE *f = fopen("/proc/meminfo", "r");
	char line[128];
	unsigned long avail = 0, mfree = 0, cached = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		unsigned long v = 0;

		if (sscanf(line, "MemAvailable: %lu kB", &v) == 1)
			avail = v;
		else if (sscanf(line, "MemFree: %lu kB", &v) == 1)
			mfree = v;
		else if (sscanf(line, "Cached: %lu kB", &v) == 1)
			cached = v;
	}
	fclose(f);
	return avail ? avail : (mfree + cached);
}

static uint32_t clamp_mem_for_host(uint32_t mem_kb)
{
	unsigned long avail = host_avail_mem_kb();
	unsigned long reserve = 768;	/* keep headroom for System, Finder, kernel */
	uint32_t safe;

	if (!avail || avail >= (unsigned long)mem_kb + reserve)
		return mem_kb;
	safe = avail > reserve ? (uint32_t)(avail - reserve) : 512u;
	safe &= ~63u;
	if (safe < 512u)
		safe = 512u;
	if (safe < mem_kb) {
		fprintf(stderr,
			"Classic: capping guest RAM from %u KB to %u KB "
			"(%lu KB host memory available)\n",
			mem_kb, safe, avail);
		return safe;
	}
	return mem_kb;
}

int main(int argc, char **argv)
{
	const char *app_path = 0;
	int headless = 0, explicit_mem = 0, i;
	uint32_t mem_kb = 0;
	uint16_t sys_ver = 0;
	S8MacInfo info;
	MacVM *vm;
	const char *name;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--headless")) {
			headless = 1;
		} else if (!strcmp(argv[i], "--mem") && i + 1 < argc) {
			mem_kb = (uint32_t)atoi(argv[++i]);
			explicit_mem = 1;
		} else if (!strcmp(argv[i], "--sysver") && i + 1 < argc) {
			sys_ver = (uint16_t)strtoul(argv[++i], 0, 16);
		} else if (!app_path) {
			app_path = argv[i];
		} else {
			/* Optional document argument; ignore for now. */
		}
	}
	if (!app_path) {
		fprintf(stderr,
			"usage: %s [--headless] [--mem KB] [--sysver HEX] <mac-app>\n",
			argv[0]);
		return 2;
	}

	set_oom_score_adj(500);
	/* Classic runs at the window server's own priority. A game spins
	 * between frames, so below the server it would be stopped for as
	 * long as the server paints, which on a 16 MHz machine is several
	 * 60ths of a second: its VBL tasks would not run, and the sound
	 * that comes out of them would break up. Side by side the two take
	 * turns, the tasks are a tick or two late at worst, and the sound
	 * engine's cushion covers that. (Sound does not go by way of the
	 * server: see s8_sound_pcm.) */

	if (!s8_mac_probe(app_path, &info)) {
		fprintf(stderr, "Classic: %s is not a 68k Mac OS application\n",
			app_path);
		return 1;
	}
	name = info.name[0] ? info.name : strrchr(app_path, '/')
	       ? strrchr(app_path, '/') + 1 : app_path;

	if (!headless) {
		const char *force = getenv("S8_CLASSIC_FORCE");

		if (s8_init(name, "classic_app", S8_APP_CLASSIC)) {
			fprintf(stderr, "Classic: window server is not running\n");
			return 1;
		}
		if (!s8_classic()->enabled && !(force && *force == '1')) {
			s8_alert("alert_caution",
				 "Classic Mac OS compatibility is turned off. "
				 "Turn it on in the Classic control panel.",
				 "OK", 0, 0);
			return 0;
		}
		if (!mem_kb)
			mem_kb = s8_classic()->mem_kb;
		if (!sys_ver)
			sys_ver = s8_classic()->sys_ver;
	}
	if (!mem_kb)
		mem_kb = S8_CLASSIC_MEM_DEFAULT;
	if (!explicit_mem)
		mem_kb = clamp_mem_for_host(mem_kb);
	if (!sys_ver)
		sys_ver = S8_CLASSIC_SYS_755;

	vm = calloc(1, sizeof(*vm));
	if (!vm || vm_init(vm, mem_kb * 1024u)) {
		fprintf(stderr, "Classic: out of memory (%u KB)\n", mem_kb);
		free(vm);
		return 1;
	}
	vm->headless = headless;
	vm->sys_ver = sys_ver;
	if (!headless) {
		const S8SoundCfg *sc = s8_sound();

		vm->sound_vol = sc->muted ? 0 : sc->volume;
		vm_wr8(vm, LM_SDVOLUME, vm->sound_vol);
	}

	if (vm_open_app(vm, app_path)) {
		fprintf(stderr, "Classic: could not load %s\n", app_path);
		vm_free(vm);
		free(vm);
		return 1;
	}
#ifdef __m68k__
	fprintf(stderr, "Classic (%s): %s 68k mode (%u KB RAM)\n",
		vm->app_name, vm->native_m68k ? "native" : "interpreted",
		mem_kb);
#endif

	while (!vm->cpu.halted) {
		cpu68k_run(vm, 10000);
		if (!vm->cpu.halted) {
			uint32_t now = vm_ticks_refresh(vm);

			if (now != vm->last_vbl_tick) {
				vm_run_vbls(vm);
				if (!headless)
					vm_pump_events(vm, 0);
				else
					vm_sync_lowmem_at(vm, now);
			}
		}
	}
	if (vm->cpu.fault[0])
		fprintf(stderr, "Classic (%s): %s\n", vm->app_name,
			vm->cpu.fault);

	i = vm->cpu.exit_code;
	vm_free(vm);
	free(vm);
	if (!headless)
		s8_update();
	return i;
}
