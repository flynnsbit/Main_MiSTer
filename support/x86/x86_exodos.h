#ifndef __X86_EXODOS_H__
#define __X86_EXODOS_H__

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define EXODOS_MAX_DISCS 8
#define EXODOS_ENGINE_VER 9

typedef enum {
	EXO_KIND_UNKNOWN = 0,
	EXO_KIND_DOS     = 1,
	EXO_KIND_WIN3X   = 2
} exo_zip_kind_t;

typedef struct {
	bool ok;
	char error[256];
	char short_name[64];
	char game_cache_dir[1024];
	char source_zip_path[1024];
	char c_vhd_path[1024];
	char cd_paths[EXODOS_MAX_DISCS][1024];
	int  cd_count;
	char floppy_paths[EXODOS_MAX_DISCS][1024];
	int  floppy_count;

	// Parsed dosbox.conf hardware profile (used to auto-configure FPGA & QEMU!)
	char machine[32];        // svga_s3, vesa_nolfb, svga_et4000, vgaonly, cga, tandy, ega
	int  memsize_mb;         // 8, 16, 24, 32, 63, 64
	char cycles[32];         // auto, max, fixed 3000, 12000, etc.
	char sbtype[16];         // sb16, sbpro2, sbpro1, sb2, sb1, gb, none
	int  sb_irq;             // 5, 7, 10
	int  sb_dma;             // 1
	int  sb_hdma;            // 5 (0 if 8-bit only)
	bool gus_enabled;        // true/false
	int  gus_irq;            // 5 (or 11 if sb_irq == 5)
	char mididevice[24];     // auto, default, mt32, fluidsynth
	bool ems_enabled;
	bool xms_enabled;
	bool umb_enabled;
	char dos_ver[16];        // e.g. "5.0", "6.22", or ""

	bool is_fat16;
	bool boot_hdd_img;
	bool boot_floppy;        // true for PC booter floppy games (boot disk.img -l a)
	bool cached;
} exodos_result_t;

typedef void (*exodos_progress_fn)(const char *title, const char *detail, int cur, int max);

// Auto-detect whether a .zip archive is eXoDOS or eXoWin3x.
exo_zip_kind_t exo_detect_zip_kind(const char *zip_path, const char *conf_search_dir);

// Prepare (or reuse cached) isolated FAT16/FAT32 C: VHD + CD/floppy images for an
// untouched eXoDOS v6 .zip (+ optional !dos/<ShortDir>/dosbox.conf).
// Pure C++14 + miniz — identical code runs in Main_MiSTer (ARMv7) and ao486-sandbox.
bool exodos_prepare_zip(const char *zip_path,
                        const char *base_zip_path,
                        const char *cache_root,
                        const char *conf_search_dir,
                        uint32_t cache_max_gb,
                        exodos_progress_fn progress_cb,
                        exodos_result_t *out);

// Host-side callbacks for live ATA 0xFA "@EXO:" hypercalls (implemented in both
// Main_MiSTer/support/x86/x86.cpp and ao486-sandbox/qemu-src/hw/ide/mister_imgset.c).
typedef struct {
	void *opaque;
	// drvnum: 0=fdd0, 1=fdd1, 2=ide00, 3=ide01, 4=ide10(CD0), 5=ide11(CD1)
	bool (*mount_image)(void *opaque, int drvnum, const char *host_path);
	void (*set_disc_queue)(void *opaque, bool is_floppy, const char **paths, int count);
	void (*set_midi_mode)(void *opaque, const char *mode); // "mt32", "fluidsynth", "default"
	void (*set_cycles)(void *opaque, const char *cycles_val);
	void (*request_boot)(void *opaque, char boot_drive);   // 'a' or 'c'
	void (*request_exit)(void *opaque);
} exo_hypercall_ops_t;

// Ensure a cached CD image (and for .cue, all referenced .bin/.img/.wav tracks)
// has been extracted from source_zip_path. Used for lazy Disc 2+ swapping via
// Ctrl+F4 or guest Z:\IMGMOUNT on both eXoDOS and eXoWin3x.
bool exodos_ensure_cd_extracted(const char *cd_path,
                                const char *game_cache_dir,
                                const char *source_zip_path,
                                exodos_progress_fn progress_cb,
                                char *err_buf,
                                size_t err_buf_sz);

// Execute a live "@EXO:<CMD> <args>" hypercall from DOS guest.
// Returns true on success (ATA ERR=0), false on failure (ATA ERR=1).
bool exodos_handle_hypercall(const char *pkt,
                             const char *game_cache_dir,
                             const char *source_zip_path,
                             const exo_hypercall_ops_t *ops,
                             char *err_buf,
                             size_t err_buf_sz);

#endif // __X86_EXODOS_H__
