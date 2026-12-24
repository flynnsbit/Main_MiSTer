/*
 * Copyright (c) 2014, Aleksander Osman
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice, this
 *   list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <inttypes.h>
#include <stdbool.h>
#include <fcntl.h>
#include <time.h>

#include "../../spi.h"
#include "../../user_io.h"
#include "../../file_io.h"
#include "../../fpga_io.h"
#include "../../shmem.h"
#include "../../ide.h"
#include "../../cfg.h"
#include "../../menu.h"
#include "x86_share.h"
#include "x86_exowin.h"
#include "x86_exodos.h"
#include "x86.h"

#define FDD0_BASE   0xF200
#define FDD1_BASE   0xF300
#define RTC_BASE    0xF400

#define CFG_VER     3

#define SHMEM_ADDR  0x30000000

#define IOWR(base, reg, value) x86_dma_set((base) + (reg), value)

unsigned int hdd_table[128][3] = {
	{  306,  4, 17 },		/* 0 - 7 */
	{  615,  2, 17 },
	{  306,  4, 26 },
	{ 1024,  2, 17 },
	{  697,  3, 17 },
	{  306,  8, 17 },
	{  614,  4, 17 },
	{  615,  4, 17 },

	{  670,  4, 17 },		/* 8 - 15 */
	{  697,  4, 17 },
	{  987,  3, 17 },
	{  820,  4, 17 },
	{  670,  5, 17 },
	{  697,  5, 17 },
	{  733,  5, 17 },
	{  615,  6, 17 },

	{  462,  8, 17 },		/* 016-023 */
	{  306,  8, 26 },
	{  615,  4, 26 },
	{ 1024,  4, 17 },
	{  855,  5, 17 },
	{  925,  5, 17 },
	{  932,  5, 17 },
	{ 1024,  2, 40 },

	{  809,  6, 17 },		/* 024-031 */
	{  976,  5, 17 },
	{  977,  5, 17 },
	{  698,  7, 17 },
	{  699,  7, 17 },
	{  981,  5, 17 },
	{  615,  8, 17 },
	{  989,  5, 17 },

	{  820,  4, 26 },		/* 032-039 */
	{ 1024,  5, 17 },
	{  733,  7, 17 },
	{  754,  7, 17 },
	{  733,  5, 26 },
	{  940,  6, 17 },
	{  615,  6, 26 },
	{  462,  8, 26 },

	{  830,  7, 17 },		/* 040-047 */
	{  855,  7, 17 },
	{  751,  8, 17 },
	{ 1024,  4, 26 },
	{  918,  7, 17 },
	{  925,  7, 17 },
	{  855,  5, 26 },
	{  977,  7, 17 },

	{  987,  7, 17 },		/* 048-055 */
	{ 1024,  7, 17 },
	{  823,  4, 38 },
	{  925,  8, 17 },
	{  809,  6, 26 },
	{  976,  5, 26 },
	{  977,  5, 26 },
	{  698,  7, 26 },

	{  699,  7, 26 },		/* 056-063 */
	{  940,  8, 17 },
	{  615,  8, 26 },
	{ 1024,  5, 26 },
	{  733,  7, 26 },
	{ 1024,  8, 17 },
	{  823, 10, 17 },
	{  754, 11, 17 },

	{  830, 10, 17 },		/* 064-071 */
	{  925,  9, 17 },
	{ 1224,  7, 17 },
	{  940,  6, 26 },
	{  855,  7, 26 },
	{  751,  8, 26 },
	{ 1024,  9, 17 },
	{  965, 10, 17 },

	{  969,  5, 34 },		/* 072-079 */
	{  980, 10, 17 },
	{  960,  5, 35 },
	{  918, 11, 17 },
	{ 1024, 10, 17 },
	{  977,  7, 26 },
	{ 1024,  7, 26 },
	{ 1024, 11, 17 },

	{  940,  8, 26 },		/* 080-087 */
	{  776,  8, 33 },
	{  755, 16, 17 },
	{ 1024, 12, 17 },
	{ 1024,  8, 26 },
	{  823, 10, 26 },
	{  830, 10, 26 },
	{  925,  9, 26 },

	{  960,  9, 26 },		/* 088-095 */
	{ 1024, 13, 17 },
	{ 1224, 11, 17 },
	{  900, 15, 17 },
	{  969,  7, 34 },
	{  917, 15, 17 },
	{  918, 15, 17 },
	{ 1524,  4, 39 },

	{ 1024,  9, 26 },		/* 096-103 */
	{ 1024, 14, 17 },
	{  965, 10, 26 },
	{  980, 10, 26 },
	{ 1020, 15, 17 },
	{ 1023, 15, 17 },
	{ 1024, 15, 17 },
	{ 1024, 16, 17 },

	{ 1224, 15, 17 },		/* 104-111 */
	{  755, 16, 26 },
	{  903,  8, 46 },
	{  984, 10, 34 },
	{  900, 15, 26 },
	{  917, 15, 26 },
	{ 1023, 15, 26 },
	{  684, 16, 38 },

	{ 1930,  4, 62 },		/* 112-119 */
	{  967, 16, 31 },
	{ 1013, 10, 63 },
	{ 1218, 15, 36 },
	{  654, 16, 63 },
	{  659, 16, 63 },
	{  702, 16, 63 },
	{ 1002, 13, 63 },

	{  854, 16, 63 },		/* 119-127 */
	{  987, 16, 63 },
	{  995, 16, 63 },
	{ 1024, 16, 63 },
	{ 1036, 16, 63 },
	{ 1120, 16, 59 },
	{ 1054, 16, 63 },
	{    0,  0,  0 }
};

struct hddInfo {
	unsigned long size;
	unsigned long cylinders;
	unsigned long heads;
	unsigned long sectors;
};

struct hddInfo hddInfos[] = { { 0, 0, 0, 0 } };

typedef struct
{
	uint32_t ver;
	char img_name[6][1024];
} x86_config;

static x86_config config = {};
static char active_exowin_zip[1024] = {};
static char active_exo_cache_dir[1024] = {};
static char active_exo_source_zip[1024] = {};
static char active_exo_cds[EXODOS_MAX_DISCS][1024] = {};
static int  active_exo_cd_count = 0;
static int  active_exo_cd_idx = 0;
static char active_exo_floppies[EXODOS_MAX_DISCS][1024] = {};
static int  active_exo_floppy_count = 0;
static int  active_exo_floppy_idx = 0;

static void fdd_set(int num, char *filename);
static void hdd_set(int num, char *filename);

static void make_mister_rel_path(const char *full_path, char *out, size_t out_sz)
{
	out[0] = 0;
	if (!full_path || !full_path[0]) return;
	const char *root = getRootDir();
	size_t rlen = strlen(root);
	if (rlen > 0 && !strncasecmp(full_path, root, rlen))
	{
		const char *p = full_path + rlen;
		while (*p == '/') p++;
		snprintf(out, out_sz, "%s", p);
	}
	else
	{
		snprintf(out, out_sz, "%s", full_path);
	}
}

static void exowin_osd_progress(const char *title, const char *detail, int cur, int max)
{
	ProgressMessage(title, detail, cur, max);
}

static bool exo_cb_mount_image(void *, int drvnum, const char *host_path)
{
	if (drvnum < 0 || drvnum >= 6) return false;
	char rel[1024] = {};
	if (host_path && host_path[0]) make_mister_rel_path(host_path, rel, sizeof(rel));
	memset(config.img_name[drvnum], 0, sizeof(config.img_name[0]));
	snprintf(config.img_name[drvnum], sizeof(config.img_name[0]), "%s", rel);
	printf("eXoDOS hot-mount drv=%d path=%s\n", drvnum, rel);
	if (drvnum < 2) fdd_set(drvnum, rel);
	else hdd_set(drvnum - 2, rel);
	return true;
}

static void exo_cb_set_disc_queue(void *, bool is_floppy, const char **paths, int count)
{
	if (is_floppy)
	{
		active_exo_floppy_count = 0;
		active_exo_floppy_idx = 0;
		for (int i = 0; i < count && i < EXODOS_MAX_DISCS; i++)
		{
			snprintf(active_exo_floppies[i], sizeof(active_exo_floppies[i]), "%s", paths[i]);
			active_exo_floppy_count++;
		}
	}
	else
	{
		active_exo_cd_count = 0;
		active_exo_cd_idx = 0;
		for (int i = 0; i < count && i < EXODOS_MAX_DISCS; i++)
		{
			snprintf(active_exo_cds[i], sizeof(active_exo_cds[i]), "%s", paths[i]);
			active_exo_cd_count++;
		}
	}
}

static void exo_cb_set_midi_mode(void *, const char *mode)
{
	if (!mode) return;
	if (!strcasecmp(mode, "mt32")) user_io_status_set("[86]", 1);
	else if (!strcasecmp(mode, "fluidsynth")) user_io_status_set("[86]", 0);
}

static void exo_cb_set_cycles(void *, const char *cycles_val)
{
	if (!cycles_val || !cycles_val[0]) return;
	// Also sync OSD CPU Speed status[100:98] (0=Full,1=56,2=30,3=15,4=6,5=5,6=4,7=3)
	uint32_t spd = 0;
	if (strncasecmp(cycles_val, "max", 3) && strncasecmp(cycles_val, "auto", 4))
	{
		const char *p = cycles_val;
		while (*p && !isdigit((unsigned char)*p)) p++;
		if (*p)
		{
			int cyc = atoi(p);
			if (cyc >= 40000) spd = 0;
			else if (cyc >= 20000) spd = 1;
			else if (cyc >= 10000) spd = 2;
			else if (cyc >= 5000)  spd = 3;
			else if (cyc >= 2500)  spd = 4;
			else if (cyc >= 1200)  spd = 5;
			else if (cyc >= 600)   spd = 6;
			else if (cyc > 0)      spd = 7;
		}
	}
	user_io_status_set("[100:98]", spd);
}

static void exo_cb_request_boot(void *, char boot_drive)
{
	user_io_status_set("[33:32]", (boot_drive == 'a' || boot_drive == 'b') ? 1 : 2);
	x86_init();
}

static void exo_cb_request_exit(void *)
{
	sync();
	Info("eXoDOS exited (press F12 for menu)", 2500);
}

int x86_exo_hypercall(const char *pkt)
{
	static const exo_hypercall_ops_t ops = {
		NULL,
		exo_cb_mount_image,
		exo_cb_set_disc_queue,
		exo_cb_set_midi_mode,
		exo_cb_set_cycles,
		exo_cb_request_boot,
		exo_cb_request_exit,
	};
	char err[256] = {};
	bool ok = exodos_handle_hypercall(pkt, active_exo_cache_dir, active_exo_source_zip, &ops, err, sizeof(err));
	if (!ok && err[0]) printf("eXoDOS hypercall error: %s\n", err);
	return ok ? 1 : 0;
}

int x86_exo_next_cd()
{
	if (active_exo_cd_count <= 1) return 0;
	int next_idx = (active_exo_cd_idx + 1) % active_exo_cd_count;
	char err[256] = {};
	if (!exodos_ensure_cd_extracted(active_exo_cds[next_idx], active_exo_cache_dir, active_exo_source_zip,
	                                exowin_osd_progress, err, sizeof(err)))
	{
		ProgressMessage(0, 0, 0, 0);
		InfoMessage(err[0] ? err : "Failed to extract next disc", 4000, "CD Swap Error");
		return 0;
	}
	ProgressMessage(0, 0, 0, 0);
	active_exo_cd_idx = next_idx;
	exo_cb_mount_image(NULL, 4, active_exo_cds[active_exo_cd_idx]);
	char toast[128];
	snprintf(toast, sizeof(toast), "CD Disc %d/%d", active_exo_cd_idx + 1, active_exo_cd_count);
	Info(toast, 2000);
	return 1;
}

int x86_exo_next_floppy()
{
	if (active_exo_floppy_count <= 1) return 0;
	active_exo_floppy_idx = (active_exo_floppy_idx + 1) % active_exo_floppy_count;
	exo_cb_mount_image(NULL, 0, active_exo_floppies[active_exo_floppy_idx]);
	char toast[128];
	snprintf(toast, sizeof(toast), "Floppy Disk %d/%d", active_exo_floppy_idx + 1, active_exo_floppy_count);
	Info(toast, 2000);
	return 1;
}

int x86_load_exowin_zip(const char *filename)
{
	if (!filename || !filename[0]) return 0;

	// Immediately hold the x86 core in reset while extracting/switching ZIPs so the
	// previously running DOS/Win3.1 OS cannot read/write VHDs or stall on unserviced IDE I/O.
	user_io_status_set("[0]", 1);

	char full_zip[1024];
	snprintf(full_zip, sizeof(full_zip), "%s", getFullPath(filename));

	char full_home[1024];
	snprintf(full_home, sizeof(full_home), "%s", getFullPath(HomeDir()));

	// Auto-detect eXoDOS vs eXoWin3x from zip structure & !dos / !win3x configs
	exo_zip_kind_t kind = exo_detect_zip_kind(full_zip, full_home);
	if (kind == EXO_KIND_DOS)
	{
		char full_base[1024] = {};
		char home_dos_base[1024] = {};
		char home_win_base[1024] = {};
		snprintf(home_dos_base, sizeof(home_dos_base), "%s", user_io_make_filepath(HomeDir(), "exodos_base.zip"));
		snprintf(home_win_base, sizeof(home_win_base), "%s", user_io_make_filepath(HomeDir(), "exowin3x_base.zip"));
		const char *base_candidates[6] = {
			cfg.exodos_base_zip[0] ? cfg.exodos_base_zip : NULL,
			home_dos_base,
			"games/eXoDOS/exodos_base.zip",
			"games/Z486/exodos_base.zip",
			"games/AO486/exodos_base.zip",
			home_win_base,
		};
		for (int i = 0; i < 6; i++)
		{
			if (!base_candidates[i] || !base_candidates[i][0]) continue;
			if (FileExists(base_candidates[i], 0))
			{
				snprintf(full_base, sizeof(full_base), "%s", getFullPath(base_candidates[i]));
				break;
			}
		}

		char full_cache[1024];
		const char *cdir = cfg.exodos_cache_dir[0] ? cfg.exodos_cache_dir : "cache/exodos";
		if (cdir[0] == '/') snprintf(full_cache, sizeof(full_cache), "%s", cdir);
		else snprintf(full_cache, sizeof(full_cache), "%s/%s", getRootDir(), cdir);

		exodos_result_t res;
		if (!exodos_prepare_zip(full_zip, full_base, full_cache, full_home, cfg.exodos_cache_gb, exowin_osd_progress, &res))
		{
			ProgressMessage(0, 0, 0, 0);
			InfoMessage(res.error[0] ? res.error : "Failed to prepare eXoDOS ZIP", 5000, "eXoDOS Error");
			printf("eXoDOS ZIP error: %s\n", res.error);
			user_io_status_set("[0]", 0);
			return 0;
		}

		snprintf(active_exowin_zip, sizeof(active_exowin_zip), "%s", filename);
		snprintf(active_exo_cache_dir, sizeof(active_exo_cache_dir), "%s", res.game_cache_dir);
		snprintf(active_exo_source_zip, sizeof(active_exo_source_zip), "%s", res.source_zip_path);

		// Register CD & floppy queues for live multi-disc swapping
		active_exo_cd_count = 0;
		active_exo_cd_idx = 0;
		for (int i = 0; i < res.cd_count && i < EXODOS_MAX_DISCS; i++)
		{
			snprintf(active_exo_cds[i], sizeof(active_exo_cds[i]), "%s", res.cd_paths[i]);
			active_exo_cd_count++;
		}
		active_exo_floppy_count = 0;
		active_exo_floppy_idx = 0;
		for (int i = 0; i < res.floppy_count && i < EXODOS_MAX_DISCS; i++)
		{
			snprintf(active_exo_floppies[i], sizeof(active_exo_floppies[i]), "%s", res.floppy_paths[i]);
			active_exo_floppy_count++;
		}

		// Auto-configure z486 FPGA hardware profile directly from dosbox.conf!
		// 1. Video Card: 0=ET4000AX, 1=S3 Trio64, 2=S3 Vision864, 3=Standard VGA
		uint32_t vcard = 1; // S3 Trio64 default (93% of eXoDOS)
		if (!strcasecmp(res.machine, "svga_et4000") || !strcasecmp(res.machine, "svga_et3000")) vcard = 0;
		else if (!strcasecmp(res.machine, "vgaonly")) vcard = 3;
		user_io_status_set("[116:115]", vcard);

		// 2. Gravis UltraSound: status[117] = 0 (On), 1 (Off)
		user_io_status_set("[117]", res.gus_enabled ? 0 : 1);

		// 3. RAM Size: status[62:61] (0=64MB, 1=128MB, 2=16MB, 3=32MB)
		uint32_t ram_sel = (res.memsize_mb <= 16) ? 2 : (res.memsize_mb <= 32) ? 3 : 0;
		user_io_status_set("[62:61]", ram_sel);

		// 4. CPU Speed from cycles=
		exo_cb_set_cycles(NULL, res.cycles);

		// 5. MT32-Pi synth mode
		exo_cb_set_midi_mode(NULL, res.mididevice);

		// 6. Boot order: Floppy (1) for PC-booters, Hard Disk (2) for standard DOS games
		//    (prevents non-bootable data floppies in A: from intercepting C: boot!)
		user_io_status_set("[33:32]", res.boot_floppy ? 1 : 2);

		// Mount isolated C: VHD on IDE 0-0, Disc 1 on IDE 1-0, Floppy 1 on FDD 0
		memset(config.img_name, 0, sizeof(config.img_name));
		if (res.floppy_count > 0)
			make_mister_rel_path(res.floppy_paths[0], config.img_name[0], sizeof(config.img_name[0]));
		if (res.c_vhd_path[0])
			make_mister_rel_path(res.c_vhd_path, config.img_name[2], sizeof(config.img_name[2]));
		if (res.cd_count > 0)
			make_mister_rel_path(res.cd_paths[0], config.img_name[4], sizeof(config.img_name[4]));

		printf("eXoDOS mounted [%s]: C=%s (%s) CD=%s (%d) FDD=%s (%d) GUS=%d SB=I%d cached=%d\n",
		       res.short_name, config.img_name[2], res.is_fat16 ? "FAT16" : "FAT32",
		       config.img_name[4], res.cd_count, config.img_name[0], res.floppy_count,
		       res.gus_enabled ? 1 : 0, res.sb_irq, res.cached ? 1 : 0);

		x86_init();

		char toast[128];
		snprintf(toast, sizeof(toast), "eXoDOS: %s%s%s", res.short_name,
		         res.is_fat16 ? " [FAT16]" : "", res.cached ? " (cached)" : "");
		Info(toast, 2500);
		return 1;
	}

	// eXoWin3x path
	char full_base[1024] = {};
	const char *base_candidates[5] = {
		cfg.exowin_base_zip[0] ? cfg.exowin_base_zip : NULL,
		user_io_make_filepath(HomeDir(), "exowin3x_base.zip"),
		"games/eXoWin3x/exowin3x_base.zip",
		"games/Z486/exowin3x_base.zip",
		"games/AO486/exowin3x_base.zip",
	};
	for (int i = 0; i < 5; i++)
	{
		if (!base_candidates[i] || !base_candidates[i][0]) continue;
		if (FileExists(base_candidates[i], 0))
		{
			snprintf(full_base, sizeof(full_base), "%s", getFullPath(base_candidates[i]));
			break;
		}
	}

	char full_cache[1024];
	const char *cdir = cfg.exowin_cache_dir[0] ? cfg.exowin_cache_dir : "cache/exowin3x";
	if (cdir[0] == '/') snprintf(full_cache, sizeof(full_cache), "%s", cdir);
	else snprintf(full_cache, sizeof(full_cache), "%s/%s", getRootDir(), cdir);

	exowin_result_t res;
	if (!exowin_prepare_zip(full_zip, full_base, full_cache, full_home, cfg.exowin_cache_gb, exowin_osd_progress, &res))
	{
		ProgressMessage(0, 0, 0, 0);
		InfoMessage(res.error[0] ? res.error : "Failed to prepare eXoWin3x ZIP", 5000, "eXoWin3x Error");
		printf("eXoWin3x ZIP error: %s\n", res.error);
		user_io_status_set("[0]", 0);
		return 0;
	}

	snprintf(active_exowin_zip, sizeof(active_exowin_zip), "%s", filename);
	snprintf(active_exo_cache_dir, sizeof(active_exo_cache_dir), "%s", res.game_cache_dir);
	snprintf(active_exo_source_zip, sizeof(active_exo_source_zip), "%s", full_zip);
	active_exo_cd_count = 0;
	active_exo_cd_idx = 0;
	active_exo_floppy_count = 0;
	active_exo_floppy_idx = 0;
	for (int i = 0; i < res.cd_count && i < EXODOS_MAX_DISCS; i++)
	{
		snprintf(active_exo_cds[i], sizeof(active_exo_cds[i]), "%s", res.cd_paths[i]);
		active_exo_cd_count++;
	}

	// Auto-select S3 Trio64 (1) for s3trio.drv or S3 Vision864 (2) for s3vsnd.drv, RAM size, & Hard Disk boot
	uint32_t win_vcard = (res.video_card == 1) ? 1 : 2;
	user_io_status_set("[116:115]", win_vcard);
	uint32_t win_ram = (res.memsize_mb > 0 && res.memsize_mb <= 16) ? 2 : (res.memsize_mb > 0 && res.memsize_mb <= 32) ? 3 : 0;
	user_io_status_set("[62:61]", win_ram);
	user_io_status_set("[33:32]", 2);

	// Mount isolated C: VHD on IDE 0-0, Disc 1 on IDE 1-0, Floppy (if any) on FDD 0
	memset(config.img_name, 0, sizeof(config.img_name));
	make_mister_rel_path(res.floppy_path, config.img_name[0], sizeof(config.img_name[0]));
	make_mister_rel_path(res.c_vhd_path,  config.img_name[2], sizeof(config.img_name[2]));
	if (res.cd_count > 0)
	{
		make_mister_rel_path(res.cd_paths[0], config.img_name[4], sizeof(config.img_name[4]));
	}

	printf("eXoWin3x mounted [%s]: C=%s CD=%s (%d discs, vcard=%u, cached=%d)\n",
	       res.short_name, config.img_name[2], config.img_name[4], res.cd_count, win_vcard, res.cached ? 1 : 0);

	x86_init();

	char toast[128];
	if (res.cd_count > 1)
		snprintf(toast, sizeof(toast), "eXoWin3x: %s (%d CDs%s)", res.short_name, res.cd_count, res.cached ? ", cached" : "");
	else
		snprintf(toast, sizeof(toast), "eXoWin3x: %s%s", res.short_name, res.cached ? " (cached)" : "");
	Info(toast, 2500);
	return 1;
}

struct hddInfo* FindHDDInfoBySize(uint64_t size)
{
	struct hddInfo* fi;
	uint64_t size_chs;
	bool is_chs = false;


	for (int i = 0; i < 127; i++)
	{
		size_chs = hdd_table[i][0] * hdd_table[i][1] * hdd_table[i][2] * 512;
		if (size == size_chs)
		{
			fi = hddInfos;
			fi->size = size;
			fi->cylinders = hdd_table[i][0];
			fi->heads = hdd_table[i][1];
			fi->sectors = hdd_table[i][2];
			is_chs = true;
			break;
		}
	}

	if (!is_chs) fi = NULL;
	return(fi);
}

/*
static uint32_t dma_get(uint32_t address)
{
	EnableIO();
	spi8(UIO_DMA_READ);
	spi32w(address);
	uint32_t res = spi32w(0);
	DisableIO();
	return res;
}
*/

static void x86_dma_set(uint32_t address, uint32_t data)
{
	EnableIO();
	spi8(UIO_DMA_WRITE);
	spi32_w(address);
	spi_w((uint16_t)data);
	DisableIO();
}

static void x86_dma_sendbuf(uint32_t address, uint32_t length, uint32_t *data)
{
	EnableIO();
	fpga_spi_fast(UIO_DMA_WRITE);
	fpga_spi_fast(address);
	fpga_spi_fast(0);

	if(address < FDD0_BASE) fpga_spi_fast_block_write((uint16_t*)data, length * 2);
	else
	{
		uint8_t *buf = (uint8_t*)data;
		length *= 4;
		while (length--) spi_w(*buf++);
	}
	DisableIO();
}

static void x86_dma_recvbuf(uint32_t address, uint32_t length, uint32_t *data)
{
	EnableIO();
	fpga_spi_fast(UIO_DMA_READ);
	fpga_spi_fast(address);
	fpga_spi_fast(0);

	if (address < FDD0_BASE) fpga_spi_fast_block_read((uint16_t*)data, length * 2);
	else if (address == FDD0_BASE)
	{
		while (length--) *data++ = spi_w(0);
	}
	else
	{
		uint8_t *buf = (uint8_t*)data;
		length *= 4;
		while (length--) *buf++ = spi_w(0);
	}
	DisableIO();
}

static int mem_set(uint32_t offset, uint8_t fill_byte, uint32_t size)
{
	void *buf = shmem_map(SHMEM_ADDR + offset, size);
	if (!buf) return 0;

	memset(buf, fill_byte, size);
	shmem_unmap(buf, size);

	return 1;
}

static int load_rom(const char* name, uint32_t mem_offset)
{
	printf("BIOS: %s\n", name);

	fileTYPE f;
	if (!FileOpen(&f, name)) return 0;

	uint32_t size = f.size;

	void *buf = shmem_map(SHMEM_ADDR + mem_offset, size);
	if (!buf)
	{
		FileClose(&f);
		return 0;
	}

	memset(buf, 0, size);
	FileReadAdv(&f, buf, size);
	shmem_unmap(buf, size);

	FileClose(&f);
	return 1;
}

#define FDD_TYPE_NONE 0
#define FDD_TYPE_160  1
#define FDD_TYPE_180  2
#define FDD_TYPE_320  3
#define FDD_TYPE_360  4
#define FDD_TYPE_720  5
#define FDD_TYPE_1200 6
#define FDD_TYPE_1440 7
#define FDD_TYPE_1680 8
#define FDD_TYPE_2880 9

static char floppy_type[2] = { FDD_TYPE_NONE, FDD_TYPE_NONE };

static uint8_t get_fdd_bios_type(char type)
{
	switch (type)
	{
	case FDD_TYPE_2880:
		return 0x5;

	case FDD_TYPE_1440:
	case FDD_TYPE_1680:
		return 0x4;

	case FDD_TYPE_720:
		return 0x3;

	case FDD_TYPE_1200:
		return 0x2;
	}

	return 0x1;
}

static fileTYPE fdd0_image = {};
static fileTYPE fdd1_image = {};
static fileTYPE ide_image[4] = {};
static bool boot_from_floppy = 1;

static int img_read(fileTYPE *f, uint32_t lba, void *buf, uint32_t cnt)
{
	if (!FileSeekLBA(f, lba)) return 0;
	return FileReadAdv(f, buf, cnt * 512);
}

static uint32_t img_write(fileTYPE *f, uint32_t lba, void *buf, uint32_t cnt)
{
	if (!FileSeekLBA(f, lba)) return 0;
	return FileWriteAdv(f, buf, cnt * 512);
}

static void fdd_set(int num, char* filename)
{
	floppy_type[num] = FDD_TYPE_1440;

	fileTYPE *fdd_image = num ? &fdd1_image : &fdd0_image;

	int floppy = ide_img_mount(fdd_image, filename, 1);
	uint32_t size = fdd_image->size/512;
	printf("floppy size: %d blks\n", size);
	if (floppy && size)
	{
		if (size >= 8000)
		{
			floppy = 0;
			FileClose(fdd_image);
			printf("Image size is too large for floppy. Closing...\n");
		}
		else if (size >= 5760) floppy_type[num] = FDD_TYPE_2880;
		else if (size >= 3360) floppy_type[num] = FDD_TYPE_1680;
		else if (size >= 2880) floppy_type[num] = FDD_TYPE_1440;
		else if (size >= 2400) floppy_type[num] = FDD_TYPE_1200;
		else if (size >= 1440) floppy_type[num] = FDD_TYPE_720;
		else if (size >= 720) floppy_type[num] = FDD_TYPE_360;
		else if (size >= 640) floppy_type[num] = FDD_TYPE_320;
		else if (size >= 360) floppy_type[num] = FDD_TYPE_180;
		else floppy_type[num] = FDD_TYPE_160;
	}
	else
	{
		floppy = 0;
	}

	/*
	0x00.[0]:      media present
	0x01.[0]:      media writeprotect
	0x02.[7:0]:    media cylinders
	0x03.[7:0]:    media sectors per track
	0x04.[31:0]:   media total sector count
	0x05.[1:0]:    media heads
	0x06.[31:0]:   media sd base
	0x07.[15:0]:   media wait cycles: 200000 us / spt
	0x08.[15:0]:   media wait rate 0: 1000 us
	0x09.[15:0]:   media wait rate 1: 1666 us
	0x0A.[15:0]:   media wait rate 2: 2000 us
	0x0B.[15:0]:   media wait rate 3: 500 us
	0x0C.[7:0]:    media type: 8'h20 none; 8'h00 old; 8'hC0 720k; 8'h80 1_44M; 8'h40 2_88M
	*/

	int floppy_spt = 0;
	int floppy_cylinders = 0;
	int floppy_heads = 0;

	switch (floppy_type[num])
	{
	case FDD_TYPE_160:  floppy_spt = 8;  floppy_cylinders = 40; floppy_heads = 1; break;
	case FDD_TYPE_180:  floppy_spt = 9;  floppy_cylinders = 40; floppy_heads = 1; break;
	case FDD_TYPE_320:  floppy_spt = 8;  floppy_cylinders = 40; floppy_heads = 2; break;
	case FDD_TYPE_360:  floppy_spt = 9;  floppy_cylinders = 40; floppy_heads = 2; break;
	case FDD_TYPE_720:  floppy_spt = 9;  floppy_cylinders = 80; floppy_heads = 2; break;
	case FDD_TYPE_1200: floppy_spt = 15; floppy_cylinders = 80; floppy_heads = 2; break;
	case FDD_TYPE_1440: floppy_spt = 18; floppy_cylinders = 80; floppy_heads = 2; break;
	case FDD_TYPE_1680: floppy_spt = 21; floppy_cylinders = 80; floppy_heads = 2; break;
	case FDD_TYPE_2880: floppy_spt = 36; floppy_cylinders = 80; floppy_heads = 2; break;
	}

	int floppy_total_sectors = floppy_spt * floppy_heads * floppy_cylinders;

	printf("floppy:\n");
	printf("  cylinders:     %d\n", floppy_cylinders);
	printf("  heads:         %d\n", floppy_heads);
	printf("  spt:           %d\n", floppy_spt);
	printf("  total_sectors: %d\n\n", floppy_total_sectors);

	uint32_t subaddr = num << 7;

	IOWR(FDD0_BASE + subaddr, 0x0, 0); // Always eject floppy before insertion
	usleep(100000);

	IOWR(FDD0_BASE + subaddr, 0x0, floppy ? 1 : 0);
	IOWR(FDD0_BASE + subaddr, 0x1, (floppy && (fdd_image->mode & O_RDWR)) ? 0 : 1);
	IOWR(FDD0_BASE + subaddr, 0x2, floppy_cylinders);
	IOWR(FDD0_BASE + subaddr, 0x3, floppy_spt);
	IOWR(FDD0_BASE + subaddr, 0x4, floppy_total_sectors);
	IOWR(FDD0_BASE + subaddr, 0x5, floppy_heads);
	IOWR(FDD0_BASE + subaddr, 0x6, 0); // base LBA
	IOWR(FDD0_BASE + subaddr, 0xC, 0);
}

static void hdd_set(int num, char* filename)
{
	int present = 0;
	int cd = 0;

	int len = strlen(filename);
	int vhd = (len > 4 && !strcasecmp(filename + len - 4, ".vhd"));

	if (num > 1 && !vhd)
	{
		const char *img_name = cdrom_parse(num, filename);
		if (img_name) present = ide_img_mount(&ide_image[num], img_name, 0);
		if (present) cd = 1;
	}

	if(!present && vhd) present = ide_img_mount(&ide_image[num], filename, 1);
	if (!cd && (is_pcxt() || is_pcat286()))
	{
		FILE* fd;
		uint64_t size;
		struct hddInfo* hdd_fi;

		const char* path = getFullPath(filename);
		fd = fopen(path, "r");
		if (fd)
		{
			fseek(fd, 0L, SEEK_END);
			size = ftello64(fd);
			if ((hdd_fi = FindHDDInfoBySize(size)))
			{
				ide_img_set(num, present ? &ide_image[num] : 0, cd, hdd_fi->sectors, hdd_fi->heads);
			}
			else
			{
				if (size > 8455200768ULL) // 16383 cylinders * 16 heads * 63 sectors * 512 bytes per sector (Max. CHS)
				{
					ide_img_set(num, present ? &ide_image[num] : 0, cd);
				}
				else
				{
					ide_img_set(num, present ? &ide_image[num] : 0, cd, 63, 16);
				}
			}
		}
	}
	else
	{
		ide_img_set(num, present ? &ide_image[num] : 0, cd);
	}
}

static uint8_t bin2bcd(unsigned val)
{
	return ((val / 10) << 4) + (val % 10);
}

#define CMOS_SIZE 128

static uint8_t cmos_nvram_saved[CMOS_SIZE];
static bool cmos_nvram_saved_valid = false;

static bool x86_cmos_nvram_supported()
{
	return is_pcat286();
}

static char* x86_cmos_nvram_name()
{
	return user_io_make_filepath(HomeDir(), "cmos.dat");
}

static void x86_cmos_normalize(uint8_t *cmos)
{
	// Clock registers are set by the host, don't keep them in the file
	memset(cmos, 0, 0x10);
}

static bool x86_cmos_load_nvram(uint8_t *cmos)
{
	uint8_t saved[CMOS_SIZE];
	if (FileLoad(x86_cmos_nvram_name(), saved, sizeof(saved)) != (int)sizeof(saved))
	{
		cmos_nvram_saved_valid = false;
		return false;
	}

	// Only the config area is restored, not the clock
	memcpy(cmos + 0x10, saved + 0x10, CMOS_SIZE - 0x10);

	x86_cmos_normalize(saved);
	memcpy(cmos_nvram_saved, saved, sizeof(saved));
	cmos_nvram_saved_valid = true;
	return true;
}

static bool x86_cmos_read(uint8_t *cmos)
{
	uint8_t readback[CMOS_SIZE];
	// length is in dwords
	x86_dma_recvbuf(RTC_BASE, CMOS_SIZE / 4, (uint32_t*)readback);
	memcpy(cmos, readback, sizeof(readback));

	// Sanity check, so an older core without readback can't overwrite the file with zeros
	const uint16_t extended_kib = cmos[0x17] | (cmos[0x18] << 8);
	const uint16_t extended_kib_duplicate = cmos[0x30] | (cmos[0x31] << 8);
	if (cmos[0x15] != 0x80 || cmos[0x16] != 0x02 ||
	    extended_kib != extended_kib_duplicate)
		return false;

	switch (extended_kib)
	{
		case 384:   // 1 MiB installed RAM
		case 1408:  // 2 MiB installed RAM
		case 3456:  // 4 MiB installed RAM
		case 7552:  // 8 MiB installed RAM
		case 15232: // 16 MiB installed RAM
		case 15356: // 16 MiB, first RAM map
			return true;
		default:
			return false;
	}
}

static void x86_cmos_capture()
{
	uint8_t cmos[CMOS_SIZE];
	if (!x86_cmos_read(cmos)) return;

	x86_cmos_normalize(cmos);
	if (cmos_nvram_saved_valid && !memcmp(cmos_nvram_saved, cmos, sizeof(cmos))) return;

	if (FileSave(x86_cmos_nvram_name(), cmos, sizeof(cmos)) == (int)sizeof(cmos))
	{
		memcpy(cmos_nvram_saved, cmos, sizeof(cmos));
		cmos_nvram_saved_valid = true;
	}
}

void x86_ide_set()
{
	for (int i = 0; i < 4; i++) hdd_set(i, config.img_name[i + 2]);
}

void x86_init(int core_start)
{
	const bool persist_cmos = x86_cmos_nvram_supported();
	// save BIOS changes before the reset wipes the RTC (nothing to save on core start)
	if (persist_cmos && !core_start) x86_cmos_capture();

	user_io_status_set("[0]", 1);

	const char *home = HomeDir();

	if (is_x86())
	{
		// PC-DOS/MS-DOS/Win3.x/Win9x recognize 0xFF as free memory (UMA),
		// otherwise it can be incorrectly interpreted as used by Option RAM (non-free).
		mem_set(0xA0000, 0xFF, 0x60000); // Fill UMA (640 kb - 1 Mb) with 0xFF
		mem_set(0xA0000, 0x00, 0x20000); // Clear Video RAM
		mem_set(0xCE000, 0x00, 0x2000);  // Clear shr_rgn
		// Automatically select matching VGA BIOS ROM for Video Card OSD setting (status[116:115])
		// Prefer eXoWin3x / eXoDOS directories on SD before HomeDir() so a stale /media/usb0/games/Z486
		// folder (with only old boot0.rom/boot1.rom) never shadows the S3 VBIOS or updated BIOS ROMs.
		auto find_x86_rom = [&](const char *fname) -> const char* {
			static char rom_path[256];
			const char *dirs[4] = {
				active_exowin_zip[0] ? "games/eXoWin3x" : NULL,
				active_exowin_zip[0] ? "games/eXoDOS"   : NULL,
				home,
				"games/Z486",
			};
			for (int i = 0; i < 4; i++) {
				if (!dirs[i] || !dirs[i][0]) continue;
				snprintf(rom_path, sizeof(rom_path), "%s/%s", dirs[i], fname);
				if (FileExists(rom_path, 0)) return rom_path;
			}
			// Fallback: also check eXoWin3x / eXoDOS even before a ZIP is selected
			const char *extra[2] = { "games/eXoWin3x", "games/eXoDOS" };
			for (int i = 0; i < 2; i++) {
				snprintf(rom_path, sizeof(rom_path), "%s/%s", extra[i], fname);
				if (FileExists(rom_path, 0)) return rom_path;
			}
			return user_io_make_filepath(home, fname);
		};
		uint32_t vcard = user_io_status_get("[116:115]");
		const char *vbios_name = "boot1.rom";
		if (vcard == 1)      vbios_name = "s3-trio64.rom";
		else if (vcard == 2) vbios_name = "s3-vision864.rom";
		const char *vbios_path = find_x86_rom(vbios_name);
		if (!FileExists(vbios_path, 0)) vbios_path = find_x86_rom("boot1.rom");
		load_rom(vbios_path, 0xC0000);                // Video BIOS ROM
		// z486_MiSTer's OSD "Load Video BIOS" (FC5 / Z486.f5) latches vbios_custom_loaded
		// and reads the Video BIOS from DDR3 0x30100000 instead of 0x300C0000 across resets.
		// Mirror the auto-selected VBIOS to 0x30100000 as well so a previously saved Z486.f5
		// never forces the wrong VBIOS onto ET4000AX, Standard VGA, or S3 Trio64/Vision864 games.
		if (strcasecmp(user_io_get_core_name(1), "AO486") != 0)
		{
			mem_set(0x100000, 0xFF, 0xC000);
			load_rom(vbios_path, 0x100000);
		}
		load_rom(find_x86_rom("boot0.rom"), 0xF0000); // BIOS ROM
	}

	uint16_t cfg = ide_check();
	uint8_t hotswap[4] = {
		0,
		0,
		(uint8_t)(((cfg >> 8) & 1) ^ 1),
		(uint8_t)((cfg >> 9) & 1),
	};
	ide_reset(hotswap);

	fdd_set(0, config.img_name[0]);
	fdd_set(1, config.img_name[1]);
	for (int i = 0; i < 4; i++) hdd_set(i, config.img_name[i + 2]);

	//-------------------------------------------------------------------------- rtc

	// memcfg 0: 256MB
	// memcfg 1:  16MB
	uint8_t memcfg = is_x86() ? user_io_status_get("[11]") : 1;

	unsigned char translate_mode = 1; //LBA
	translate_mode = (translate_mode << 6) | (translate_mode << 4) | (translate_mode << 2) | translate_mode;

	time_t t = time(NULL);
	struct tm tm = *localtime(&t);

	//rtc contents 0-127
	uint8_t cmos[128] =
	{
		bin2bcd(tm.tm_sec), //0x00: SEC BCD
		0x00, //0x01: ALARM SEC BCD
		bin2bcd(tm.tm_min), //0x02: MIN BCD
		0x00, //0x03: ALARM MIN BCD
		bin2bcd(tm.tm_hour), //0x04: HOUR BCD 24h
		0x12, //0x05: ALARM HOUR BCD 24h
		(uint8_t)(tm.tm_wday + 1), //0x06: DAY OF WEEK Sunday=1
		bin2bcd(tm.tm_mday), //0x07: DAY OF MONTH BCD from 1
		bin2bcd(tm.tm_mon + 1), //0x08: MONTH BCD from 1
		bin2bcd((tm.tm_year < 117) ? 17 : tm.tm_year - 100), //0x09: YEAR BCD
		0x26, //0x0A: REG A
		0x02, //0x0B: REG B
		0x00, //0x0C: REG C
		0x80, //0x0D: REG D
		0x00, //0x0E: REG E - POST status
		0x00, //0x0F: REG F - shutdown status

		(uint8_t)((get_fdd_bios_type(floppy_type[0])<<4) | get_fdd_bios_type(floppy_type[1])), //0x10: floppy disk drive types; Bits 7-4 = fdd 0 type, Bits 3-0 = fdd 1 type
		0x00, //0x11: configuration bits; not used
		// Note: The Windows 9x IDE driver ESDI_506.PDR checks CMOS location 0x12.
		//       For 32-bit protected-mode it is required that the hard disk drive type is non-zero.
		//       If CMOS location 0x12 is zero then MS-DOS compatibility mode will be used.
		(uint8_t)(((strlen(config.img_name[2]) ? 0xF : 0x0) << 4) | (strlen(config.img_name[3]) ? 0xF : 0x0)), //0x12: hard disk drive types; 0-none, 1:E-type, F-type 16+ (unused)
		                                                                                                       //      bits 7-4 = hard disk drive 0 type (primary master)
		                                                                                                       //      bits 3-0 = hard disk drive 1 type (primary slave)
		0x00, //0x13: advanced configuration bits; not used
		0x4D, //0x14: equipment bits
		0x80, //0x15: base memory in 1k LSB
		0x02, //0x16: base memory in 1k MSB
		0x00, //0x17: memory size above 1m in 1k LSB
		(uint8_t)(memcfg ? 0x3C : 0xFC), //0x18: memory size above 1m in 1k MSB
		(uint8_t)(strlen(config.img_name[2]) ? 0x2F : 0x00), //0x19: extended hd 0 type; type 47d (unused)
		(uint8_t)(strlen(config.img_name[3]) ? 0x2F : 0x00), //0x1A: extended hd 1 type; type 47d (unused)

		//these hd parameters aren't used anymore
		0x00, //0x1B: hd 0 configuration 1/9; cylinders low
		0x00, //0x1C: hd 0 configuration 2/9; cylinders high
		0x00, //0x1D: hd 0 configuration 3/9; heads
		0x00, //0x1E: hd 0 configuration 4/9; write pre-comp low
		0x00, //0x1F: hd 0 configuration 5/9; write pre-comp high
		0x00, //0x20: hd 0 configuration 6/9; retries/bad map/heads>8
		0x00, //0x21: hd 0 configuration 7/9; landing zone low
		0x00, //0x22: hd 0 configuration 8/9; landing zone high
		0x00, //0x23: hd 0 configuration 9/9; sectors/track
		0x00, //0x24: hd 1 configuration 1/9; cylinders low
		0x00, //0x25: hd 1 configuration 2/9; cylinders high
		0x00, //0x26: hd 1 configuration 3/9; heads
		0x00, //0x27: hd 1 configuration 4/9; write pre-comp low
		0x00, //0x28: hd 1 configuration 5/9; write pre-comp high
		0x00, //0x29: hd 1 configuration 6/9; retries/bad map/heads>8
		0x00, //0x2A: hd 1 configuration 7/9; landing zone low
		0x00, //0x2B: hd 1 configuration 8/9; landing zone high
		0x00, //0x2C: hd 1 configuration 9/9; sectors/track

		(uint8_t)((fdd0_image.size && boot_from_floppy) ? 0x20 : 0x00), //0x2D: boot sequence

		0x00, //0x2E: checksum MSB
		0x00, //0x2F: checksum LSB

		0x00, //0x30: memory size above 1m in 1k LSB
		(uint8_t)(memcfg ? 0x3C : 0xFC), //0x31: memory size above 1m in 1k MSB

		0x20, //0x32: IBM century
		0x00, //0x33: ?

		(uint8_t)(memcfg ? 0x00 : 0x80), //0x34: memory size above 16m in 64k LSB
		(uint8_t)(memcfg ? 0x00 : 0x0E), //0x35: memory size above 16m in 64k MSB; 256-8 MB

		0x00, //0x36: ?
		0x20, //0x37: IBM PS/2 century

		0x00, 		    //0x38: eltorito boot sequence; not used
		translate_mode, //0x39: ata translation policy 1-4
		0x00,           //0x3A: ata translation policy 5-8

		0x00, //0x3B: ?
		0x00, //0x3C: ?

		(uint8_t)((fdd0_image.size && boot_from_floppy) ? 0x21 : 0x02), //0x3D: eltorito boot sequence

		0x00, //0x3E: ?
		0x00, //0x3F: ?

		0, 0, 0, 0, 0, 0, 0, 0,	0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0,	0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0,	0, 0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0,	0, 0, 0, 0, 0, 0, 0, 0
	};

	if (persist_cmos) x86_cmos_load_nvram(cmos);

	//count checksum
	unsigned short sum = 0;
	for (int i = 0x10; i <= 0x2D; i++) sum += cmos[i];

	cmos[0x2E] = sum >> 8;
	cmos[0x2F] = sum & 0xFF;
	for (unsigned int i = 0; i < sizeof(cmos) / sizeof(cmos[0]); i++) IOWR(RTC_BASE, i, cmos[i]);
	if (persist_cmos) x86_cmos_capture();

	x86_share_reset();
	user_io_reset_ps2_ctl();
	user_io_status_set("[0]", 0);
}

static void fdd_io(uint8_t read)
{
	fileTYPE *img = &fdd0_image;

	struct sd_param_t
	{
		uint32_t lba;
		uint32_t cnt;
	};

	static struct sd_param_t sd_params = {};
	static uint32_t secbuf[128 * 16];

	x86_dma_recvbuf(FDD0_BASE, sizeof(sd_params) >> 2, (uint32_t*)&sd_params);

	if (sd_params.lba >> 15)
	{
		// Floppy B:
		sd_params.lba &= 0x7FFF;
		img = &fdd1_image;
	}

	int res = 0;
	if (read)
	{
		//printf("Read: 0x%08x, %d, %d\n", basereg, sd_params.lba, sd_params.cnt);

		if (img->size)
		{
			if (img_read(img, sd_params.lba, &secbuf, 1))
			{
				x86_dma_sendbuf(FDD0_BASE + 255, 128, secbuf);
				res = 1;
			}
		}
		else
		{
			printf("Error: image is not ready.\n");
		}

		if (!res)
		{
			memset(secbuf, 0, 512);
			x86_dma_sendbuf(FDD0_BASE + 255, 128, secbuf);
		}
	}
	else
	{
		//printf("Write: 0x%08x, 0x%08x, %d\n", basereg, sd_params.lba, sd_params.cnt);

		x86_dma_recvbuf(FDD0_BASE + 255, sd_params.cnt * 128, secbuf);
		if (img->size)
		{
			if (sd_params.cnt > 0 && sd_params.cnt <= 16)
			{
				if (img->mode & O_RDWR)
				{
					if (img_write(img, sd_params.lba, secbuf, sd_params.cnt))
					{
						res = 1;
					}
				}
				else
				{
					printf("Error: image is read-only.\n");
				}
			}
			else
			{
				printf("Error: Block count %d is out of range 1..16.\n", sd_params.cnt);
			}
		}
		else
		{
			printf("Error: image is not ready.\n");
		}
	}
}

uint16_t x86_ide_poll()
{
	uint16_t sd_req = ide_check();
	if (sd_req)
	{
		if (sd_req & 0x400) ide_cdda_send_sector();

		ide_io(0, sd_req & 7);
		sd_req >>= 3;
		ide_io(1, sd_req & 7);

		sd_req >>= 3;
	}

	ide_poll();
	return sd_req;
}

static void x86_poll()
{
	x86_share_poll();

	if (x86_cmos_nvram_supported())
	{
		static time_t cmos_poll_time = 0;
		time_t now = time(NULL);
		if (now != cmos_poll_time)
		{
			cmos_poll_time = now;
			x86_cmos_capture();
		}
	}

	uint16_t sd_req = x86_ide_poll();
	if (sd_req & 3) fdd_io(sd_req & 1);
}

void x86_set_image(int num, char *filename)
{
	if (num == 2) active_exowin_zip[0] = 0;
	memset(config.img_name[num], 0, sizeof(config.img_name[0]));
	strcpy(config.img_name[num], filename);
	if (num < 2) fdd_set(num, filename);
	else if (ide_is_placeholder(num - 2)) hdd_set(num - 2, filename);
}

static char* get_config_name()
{
	static char str[256];
	snprintf(str, sizeof(str), "%ssys.cfg", user_io_get_core_name());
	return str;
}


void x86_config_save()
{
	config.ver = CFG_VER;
	FileSaveConfig(get_config_name(), &config, sizeof(config));
}

void x86_config_load()
{
	static x86_config tmp;
	memset(&config, 0, sizeof(config));
	if (FileLoadConfig(get_config_name(), &tmp, sizeof(tmp)) && (tmp.ver == CFG_VER))
	{
		memcpy(&config, &tmp, sizeof(config));
	}
}

void x86_set_fdd_boot(uint32_t boot)
{
	boot_from_floppy = (boot != 0);
}

const char* x86_get_image_name(int num)
{
	static char res[32];

	char *name = (num == 2 && active_exowin_zip[0]) ? active_exowin_zip : config.img_name[num];
	if (!name[0]) return NULL;

	char *p = strrchr(name, '/');
	if (!p) p = name;
	else p++;

	if (strlen(p) < 19) strcpy(res, p);
	else
	{
		strncpy(res, p, 19);
		res[19] = 0;
	}

	return res;
}

const char* x86_get_image_path(int num)
{
	if (num == 2 && active_exowin_zip[0]) return active_exowin_zip;
	return config.img_name[num];
}

char is_x86()
{
	static int is_x86_type = 0;
	if (!is_x86_type && user_io_get_core_name(1)[0])
	{
		if (!strcasecmp(user_io_get_core_name(1), "AO486") ||
		    !strcasecmp(user_io_get_core_name(1), "PC110") ||
		    !strcasecmp(user_io_get_core_name(1), "Z486") ||
		    !strcasecmp(user_io_get_core_name(1), "Z386") ||
		    !strcasecmp(user_io_get_core_name(1), "EXOWIN3X") ||
		    !strcasecmp(user_io_get_core_name(1), "EXODOS")
		   )
			is_x86_type = 1;
		else
			is_x86_type = 2;
	}

	if (is_x86_type == 1) core_poll = x86_poll;
	return (is_x86_type == 1);
}

char is_pcxt()
{
	static int is_pcxt_type = 0;
	if (!is_pcxt_type && user_io_get_core_name(1)[0])
	{
		if (!strcasecmp(user_io_get_core_name(1), "PCXT") ||
		    !strcasecmp(user_io_get_core_name(1), "Tandy1000") ||
			!strcasecmp(user_io_get_core_name(1), "PCjr") ||
			!strcasecmp(user_io_get_core_name(1), "PCXT-EGA")
		   )
			is_pcxt_type = 1;
		else
			is_pcxt_type = 2;
	}

	if (is_pcxt_type == 1) core_poll = x86_poll;
	return (is_pcxt_type == 1);
}

char is_pcat286()
{
	static int is_pcat286_type = 0;
	if (!is_pcat286_type && user_io_get_core_name(1)[0])
	{
		if (!strcasecmp(user_io_get_core_name(1), "PCAT-286"))
			is_pcat286_type = 1;
		else
			is_pcat286_type = 2;
	}

	if (is_pcat286_type == 1) core_poll = x86_poll;
	return (is_pcat286_type == 1);
}
