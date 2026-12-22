#ifndef __FAT32_VHD_H__
#define __FAT32_VHD_H__

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <map>

// FAT file attribute flags
#define FAT_ATTR_RO      0x01
#define FAT_ATTR_HIDDEN  0x02
#define FAT_ATTR_SYSTEM  0x04
#define FAT_ATTR_VOLID   0x08
#define FAT_ATTR_DIR     0x10
#define FAT_ATTR_ARCHIVE 0x20

// Pack DOS date/time helpers
inline uint16_t fat_pack_date(int year, int month, int day)
{
	if (year < 1980) year = 1980;
	if (year > 2107) year = 2107;
	if (month < 1) month = 1;
	if (month > 12) month = 12;
	if (day < 1) day = 1;
	if (day > 31) day = 31;
	return (uint16_t)(((year - 1980) << 9) | (month << 5) | day);
}

inline uint16_t fat_pack_time(int hour, int min, int sec)
{
	if (hour < 0) hour = 0;
	if (hour > 23) hour = 23;
	if (min < 0) min = 0;
	if (min > 59) min = 59;
	if (sec < 0) sec = 0;
	if (sec > 59) sec = 59;
	return (uint16_t)((hour << 11) | (min << 5) | (sec / 2));
}

// Appends a standard 512-byte Microsoft Fixed VHD footer to a raw disk image
// if it does not already end with a "conectix" VHD footer.
bool vhd_append_footer(const char *path, uint64_t *out_raw_size = NULL);

// Build a genuine 1.44 MB (or 2.88 MB if > 1.38 MB) FAT12 floppy image from a host directory.
// Used for DOSBox `mount a <dir> -t floppy` (e.g. Lemmings 2, Wonderland) and @EXO:MOUNT.
bool build_fat12_floppy_from_dir(const char *src_dir,
                                 const char *out_img_path,
                                 const char *volume_label = "EXOFLOPPY",
                                 std::string *err_out = NULL);

// Build a genuine ISO9660 CD-ROM image from a host directory with exact volume label.
// Used for DOSBox `mount d <dir> -t cdrom -label <VOL>` and @EXO:MOUNT.
bool build_iso9660_from_dir(const char *src_dir,
                            const char *out_iso_path,
                            const char *volume_label = "EXOCD",
                            std::string *err_out = NULL);

typedef void (*fat32_progress_fn)(void *opaque, uint64_t cur, uint64_t max);

// Pure C++14 FAT32 Fixed-VHD image builder.
// Streams files sequentially through a 1 MiB aligned write buffer (critical for
// fast SD/exFAT performance on MiSTer) and flushes FAT/FSInfo/VHD footer on finalize().
class Fat32VhdWriter {
public:
	Fat32VhdWriter();
	~Fat32VhdWriter();

	// Initialize a new FAT32 VHD image of size_mb MiB using MS-DOS 7.1 MBR/VBR0/VBR2.
	bool init(const char *vhd_path,
	          uint32_t size_mb,
	          const uint8_t mbr_512[512],
	          const uint8_t vbr0_512[512],
	          const uint8_t vbr2_512[512],
	          const char *volume_label = "EXOWIN3X");

	// Initialize a new FAT16 VHD image (32..1984 MiB) using MS-DOS 7.1 MBR + FAT16 VBR.
	// Matches DOSBox/MS-DOS 6.22 FAT16 semantics (preserving INT 25h compatibility).
	bool init_fat16(const char *vhd_path,
	                uint32_t size_mb,
	                const uint8_t mbr_512[512],
	                const uint8_t vbr16_512[512],
	                const char *volume_label = "EXODOS");

	bool is_fat16() const { return is_fat16_; }

	// Flush all directories, FAT1/FAT2, FSInfo, pad to raw_size_, and append 512-byte VHD footer.
	bool finalize(fat32_progress_fn progress_cb = NULL, void *progress_opaque = NULL);

	// Ensure a directory path exists (e.g. "WINDOWS/SYSTEM").
	bool ensure_dir(const std::string &rel_path);

	// Write a file from memory buffer. Replaces existing file of same case-insensitive path.
	bool add_file(const std::string &rel_path,
	              const void *data,
	              uint32_t size,
	              uint8_t attr = FAT_ATTR_ARCHIVE,
	              uint16_t dos_date = 0x5D92,
	              uint16_t dos_time = 0x0000);

	// Begin streaming a file of known size directly to clusters.
	// Call write_stream_chunk() until total_size bytes are written, then finish_stream_file().
	bool begin_stream_file(const std::string &rel_path,
	                       uint32_t total_size,
	                       uint8_t attr = FAT_ATTR_ARCHIVE,
	                       uint16_t dos_date = 0x5D92,
	                       uint16_t dos_time = 0x0000);
	bool write_stream_chunk(const void *data, uint32_t len);
	bool finish_stream_file();

	// Check if a file path (case-insensitive) has already been written.
	bool has_file(const std::string &rel_path) const;

	void close_abort();

	const std::string &last_error() const { return err_; }

private:
	struct DirEntryRef {
		std::string upper_name; // uppercase long name for collision lookup
		char short_name[11];    // 8.3 padded space name
		size_t entry_index;     // index of the 32-byte primary dirent in DirNode::raw_entries
		bool is_dir;
		uint32_t first_cluster;
	};

	struct DirNode {
		uint32_t first_cluster;
		uint32_t parent_cluster;
		std::vector<uint8_t> raw_entries; // multiple of 32 bytes
		std::map<std::string, DirEntryRef> by_name;
		std::map<std::string, bool> used_short;
		bool dirty;
	};

	FILE *fp_;
	std::string path_;
	std::string err_;
	bool finalized_;
	bool is_fat16_;

	uint64_t raw_size_;
	uint32_t part_lba_;        // 2048 (FAT32) or 63 (FAT16)
	uint32_t part_sectors_;
	uint32_t reserved_sectors_; // 32 (FAT32) or 1 (FAT16)
	uint32_t num_fats_;         // 2
	uint32_t spc_;              // sectors per cluster
	uint32_t cluster_bytes_;    // spc_ * 512
	uint32_t fat_sectors_;
	uint32_t root_ent_cnt_;     // 0 (FAT32) or 512 (FAT16)
	uint32_t root_dir_lba_;     // FAT16 fixed root directory LBA
	uint32_t root_dir_sectors_; // FAT16 fixed root directory sectors (32)
	uint32_t total_clusters_;
	uint32_t data_start_lba_;   // part_lba_ + reserved_sectors_ + num_fats_ * fat_sectors_ + root_dir_sectors_
	uint32_t next_free_cluster_;

	std::vector<uint32_t> fat_;
	std::map<std::string, DirNode> dirs_; // key: uppercase normalized path ("" for root)

	// Streaming state
	bool streaming_;
	uint32_t stream_remaining_;
	uint32_t stream_cur_cluster_;
	uint32_t stream_off_in_cluster_;
	uint32_t stream_first_cluster_;
	uint32_t stream_total_size_;
	uint8_t  stream_attr_;
	uint16_t stream_date_;
	uint16_t stream_time_;
	std::string stream_dir_key_;
	std::string stream_filename_;

	// 1 MiB aligned write buffer to avoid thousands of small fseeko/fwrite syscalls on exFAT SD cards
	std::vector<uint8_t> wr_buf_;
	uint64_t wr_buf_base_;
	size_t   wr_buf_len_;
	uint64_t file_written_end_;

	uint64_t cluster_offset(uint32_t clus) const;
	uint32_t alloc_cluster();
	void free_chain(uint32_t first_cluster);
	bool write_zero_cluster(uint32_t clus);
	bool flush_wr_buf();
	bool write_at(uint64_t offset, const void *buf, size_t len);

	static std::string norm_upper(const std::string &s);
	static void split_path(const std::string &rel_path, std::string &dir_out, std::string &file_out);
	static bool needs_lfn(const std::string &name, char out_short[11]);
	static void make_unique_short(DirNode &dir, const std::string &name, char out_short[11]);
	static uint8_t lfn_checksum(const char short_name[11]);

	DirNode *get_or_create_dir(const std::string &dir_path);
	bool upsert_file_entry(DirNode &dir,
	                       const std::string &filename,
	                       uint32_t first_cluster,
	                       uint32_t file_size,
	                       uint8_t attr,
	                       uint16_t dos_date,
	                       uint16_t dos_time);
	bool flush_dir(DirNode &dir);
};

#endif // __FAT32_VHD_H__
