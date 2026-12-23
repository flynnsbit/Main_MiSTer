#ifndef __X86_EXOWIN_H__
#define __X86_EXOWIN_H__

#include <stdint.h>
#include <stdbool.h>

#define EXOWIN_MAX_CDS 8
#define EXOWIN_ENGINE_VER 5

typedef struct {
	bool ok;
	char error[256];
	char short_name[64];
	char game_cache_dir[1024];
	char c_vhd_path[1024];
	char cd_paths[EXOWIN_MAX_CDS][1024];
	int  cd_count;
	char floppy_path[1024];
	int  memsize_mb;
	int  video_card; // 1 = S3 Trio64 (s3trio.drv), 2 = S3 Vision864 (s3vsnd.drv)
	bool cached;
	bool boot_hdd_img;
} exowin_result_t;

typedef void (*exowin_progress_fn)(const char *title, const char *detail, int cur, int max);

// Prepare (or reuse cached) isolated FAT32 C: VHD + CD/floppy images for an untouched eXoWin3x .zip.
// Pure C++14 + miniz — identical implementation runs in Main_MiSTer (ARMv7) and ao486-sandbox.
bool exowin_prepare_zip(const char *zip_path,
                        const char *base_zip_path,
                        const char *cache_root,
                        const char *conf_search_dir,
                        uint32_t cache_max_gb,
                        exowin_progress_fn progress_cb,
                        exowin_result_t *out);

#endif // __X86_EXOWIN_H__
