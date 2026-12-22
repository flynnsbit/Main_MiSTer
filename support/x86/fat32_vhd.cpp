#include "fat32_vhd.h"

#include <string.h>
#include <ctype.h>
#include <time.h>
#include <algorithm>

#ifndef _WIN32
#include <sys/stat.h>
#include <dirent.h>
#endif

static inline void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static inline void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static inline void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xFF);
	p[1] = (uint8_t)(v & 0xFF);
}

static inline void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xFF);
	p[1] = (uint8_t)((v >> 16) & 0xFF);
	p[2] = (uint8_t)((v >> 8) & 0xFF);
	p[3] = (uint8_t)(v & 0xFF);
}

static inline void put_be64(uint8_t *p, uint64_t v)
{
	put_be32(p, (uint32_t)(v >> 32));
	put_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFULL));
}

static void build_vhd_footer(uint8_t footer[512], uint64_t raw_size)
{
	memset(footer, 0, 512);
	memcpy(footer + 0, "conectix", 8);
	put_be32(footer + 8, 0x00000002);     // features
	put_be32(footer + 12, 0x00010000);    // file format version 1.0
	put_be64(footer + 16, 0xFFFFFFFFFFFFFFFFULL); // fixed disk data offset

	// Seconds since 2000-01-01 00:00:00 UTC
	time_t now = time(NULL);
	uint32_t ts = (now > 946684800) ? (uint32_t)(now - 946684800) : 0;
	put_be32(footer + 24, ts);
	memcpy(footer + 28, "mstr", 4);
	put_be32(footer + 32, 0x00010000);
	memcpy(footer + 36, "Wi2k", 4);
	put_be64(footer + 40, raw_size);
	put_be64(footer + 48, raw_size);

	// Standard Microsoft VHD CHS geometry calculation
	uint64_t total_sectors = raw_size / 512;
	if (total_sectors > 65535ULL * 16ULL * 255ULL) total_sectors = 65535ULL * 16ULL * 255ULL;
	uint32_t cylinders, heads, spt;
	if (total_sectors >= 65535ULL * 16ULL * 63ULL) {
		spt = 255;
		heads = 16;
		cylinders = (uint32_t)(total_sectors / (heads * spt));
	} else {
		spt = 17;
		uint64_t cth = total_sectors / spt;
		heads = (uint32_t)((cth + 1023) / 1024);
		if (heads < 4) heads = 4;
		if (cth >= (uint64_t)heads * 1024ULL || heads > 16) {
			spt = 31;
			heads = 16;
			cth = total_sectors / spt;
		}
		if (cth >= (uint64_t)heads * 1024ULL) {
			spt = 63;
			heads = 16;
			cth = total_sectors / spt;
		}
		cylinders = (uint32_t)(cth / heads);
	}
	if (cylinders > 65535) cylinders = 65535;
	put_be16(footer + 56, (uint16_t)cylinders);
	footer[58] = (uint8_t)heads;
	footer[59] = (uint8_t)spt;
	put_be32(footer + 60, 2); // Fixed hard disk

	// Deterministic pseudo-UUID based on raw_size & timestamp
	put_be64(footer + 68, raw_size ^ 0x45584F57494E3358ULL);
	put_be64(footer + 76, ((uint64_t)ts << 32) | 0x34383653ULL);

	uint32_t sum = 0;
	for (int i = 0; i < 512; i++) sum += footer[i];
	put_be32(footer + 64, ~sum);
}

bool vhd_append_footer(const char *path, uint64_t *out_raw_size)
{
	FILE *f = fopen(path, "r+b");
	if (!f) return false;
	if (fseeko(f, 0, SEEK_END) != 0) { fclose(f); return false; }
	off_t sz = ftello(f);
	if (sz < 512) { fclose(f); return false; }

	// Check if already has a VHD footer
	uint8_t tail[8];
	if (fseeko(f, sz - 512, SEEK_SET) == 0 && fread(tail, 1, 8, f) == 8) {
		if (memcmp(tail, "conectix", 8) == 0) {
			if (out_raw_size) *out_raw_size = (uint64_t)(sz - 512);
			fclose(f);
			return true;
		}
	}

	// Pad to 512-byte boundary if needed
	uint64_t raw_size = (uint64_t)sz;
	if (raw_size & 511ULL) {
		uint64_t pad = 512ULL - (raw_size & 511ULL);
		uint8_t zeros[512] = {};
		fseeko(f, 0, SEEK_END);
		fwrite(zeros, 1, (size_t)pad, f);
		raw_size += pad;
	}

	uint8_t footer[512];
	build_vhd_footer(footer, raw_size);
	fseeko(f, 0, SEEK_END);
	bool ok = (fwrite(footer, 1, 512, f) == 512);
	fclose(f);
	if (ok && out_raw_size) *out_raw_size = raw_size;
	return ok;
}

Fat32VhdWriter::Fat32VhdWriter()
	: fp_(NULL), finalized_(false), is_fat16_(false), raw_size_(0), part_lba_(2048), part_sectors_(0),
	  reserved_sectors_(32), num_fats_(2), spc_(8), cluster_bytes_(4096),
	  fat_sectors_(0), root_ent_cnt_(0), root_dir_lba_(0), root_dir_sectors_(0),
	  total_clusters_(0), data_start_lba_(0), next_free_cluster_(3),
	  streaming_(false), stream_remaining_(0), stream_cur_cluster_(0),
	  stream_off_in_cluster_(0), stream_first_cluster_(0), stream_total_size_(0),
	  stream_attr_(0), stream_date_(0), stream_time_(0),
	  wr_buf_base_(0), wr_buf_len_(0), file_written_end_(0)
{
}

Fat32VhdWriter::~Fat32VhdWriter()
{
	if (fp_) {
		fclose(fp_);
		fp_ = NULL;
	}
}

void Fat32VhdWriter::close_abort()
{
	if (fp_) {
		fclose(fp_);
		fp_ = NULL;
	}
	streaming_ = false;
	finalized_ = false;
}

uint64_t Fat32VhdWriter::cluster_offset(uint32_t clus) const
{
	return ((uint64_t)data_start_lba_ + (uint64_t)(clus - 2) * (uint64_t)spc_) * 512ULL;
}

static const size_t VHD_WR_BUF_CAP = 4 * 1024 * 1024; // 4 MiB sequential write buffer (saturates sync exFAT on MiSTer)

bool Fat32VhdWriter::flush_wr_buf()
{
	if (!fp_ || wr_buf_len_ == 0) return true;
	if (fseeko(fp_, (off_t)wr_buf_base_, SEEK_SET) != 0) {
		err_ = "fseeko failed";
		return false;
	}
	if (fwrite(wr_buf_.data(), 1, wr_buf_len_, fp_) != wr_buf_len_) {
		err_ = "fwrite failed";
		return false;
	}
	uint64_t end = wr_buf_base_ + wr_buf_len_;
	if (end > file_written_end_) file_written_end_ = end;
	wr_buf_len_ = 0;
	return true;
}

bool Fat32VhdWriter::write_at(uint64_t offset, const void *buf, size_t len)
{
	if (!fp_) return false;
	if (len == 0) return true;
	const uint8_t *p = (const uint8_t *)buf;

	// Fast path: contiguous append into our 1 MiB write buffer (eliminates 40,000+ SD random writes!)
	while (len > 0) {
		if (wr_buf_len_ > 0 && offset != wr_buf_base_ + wr_buf_len_) {
			if (!flush_wr_buf()) return false;
		}
		if (wr_buf_len_ == 0) {
			wr_buf_base_ = offset;
		}
		size_t space = wr_buf_.size() - wr_buf_len_;
		size_t take = (len < space) ? len : space;
		memcpy(wr_buf_.data() + wr_buf_len_, p, take);
		wr_buf_len_ += take;
		offset += take;
		p += take;
		len -= take;
		if (wr_buf_len_ >= wr_buf_.size()) {
			if (!flush_wr_buf()) return false;
		}
	}
	return true;
}

bool Fat32VhdWriter::write_zero_cluster(uint32_t clus)
{
	static uint8_t zeros[16384] = {};
	uint64_t off = cluster_offset(clus);
	uint32_t rem = cluster_bytes_;
	while (rem > 0) {
		uint32_t chunk = rem > sizeof(zeros) ? (uint32_t)sizeof(zeros) : rem;
		if (!write_at(off, zeros, chunk)) return false;
		off += chunk;
		rem -= chunk;
	}
	return true;
}

uint32_t Fat32VhdWriter::alloc_cluster()
{
	while (next_free_cluster_ < total_clusters_ + 2) {
		uint32_t c = next_free_cluster_++;
		if (fat_[c] == 0) {
			fat_[c] = 0x0FFFFFFF;
			return c;
		}
	}
	// Wrap-around scan (in case clusters were freed on overwrite)
	uint32_t min_c = is_fat16_ ? 2 : 3;
	for (uint32_t c = min_c; c < total_clusters_ + 2; c++) {
		if (fat_[c] == 0) {
			fat_[c] = 0x0FFFFFFF;
			next_free_cluster_ = c + 1;
			return c;
		}
	}
	err_ = is_fat16_ ? "FAT16 VHD out of free clusters" : "FAT32 VHD out of free clusters";
	return 0;
}

void Fat32VhdWriter::free_chain(uint32_t first_cluster)
{
	uint32_t c = first_cluster;
	while (c >= 2 && c < total_clusters_ + 2) {
		uint32_t nxt = fat_[c] & 0x0FFFFFFF;
		fat_[c] = 0;
		if (c < next_free_cluster_) next_free_cluster_ = c;
		if (nxt >= 0x0FFFFFF8 || nxt == 0) break;
		c = nxt;
	}
}

bool Fat32VhdWriter::init(const char *vhd_path,
                          uint32_t size_mb,
                          const uint8_t mbr_512[512],
                          const uint8_t vbr0_512[512],
                          const uint8_t vbr2_512[512],
                          const char *volume_label)
{
	close_abort();
	is_fat16_ = false;
	root_ent_cnt_ = 0;
	root_dir_lba_ = 0;
	root_dir_sectors_ = 0;
	path_ = vhd_path;
	if (size_mb < 96) size_mb = 96;
	if (size_mb > 3800) size_mb = 3800;

	raw_size_ = (uint64_t)size_mb * 1024ULL * 1024ULL;
	part_lba_ = 2048; // 1 MiB alignment
	part_sectors_ = (uint32_t)((raw_size_ / 512ULL) - part_lba_);
	reserved_sectors_ = 32;
	num_fats_ = 2;

	// Choose spc so total_clusters >= 65536 (strict FAT32 requirement)
	if (size_mb <= 128)       spc_ = 2;  // 1 KB clusters (~96k..128k clusters)
	else if (size_mb <= 256)  spc_ = 4;  // 2 KB clusters
	else if (size_mb <= 512)  spc_ = 8;  // 4 KB clusters
	else if (size_mb <= 1024) spc_ = 16; // 8 KB clusters
	else                      spc_ = 32; // 16 KB clusters
	cluster_bytes_ = spc_ * 512;

	// Compute fat_sectors_ iteratively
	uint32_t data_sec = part_sectors_ - reserved_sectors_;
	fat_sectors_ = 1;
	for (int iter = 0; iter < 8; iter++) {
		uint32_t avail = data_sec - num_fats_ * fat_sectors_;
		uint32_t clus = avail / spc_;
		uint32_t needed = ((clus + 2) * 4 + 511) / 512;
		if (needed == fat_sectors_) break;
		fat_sectors_ = needed;
	}
	total_clusters_ = (part_sectors_ - reserved_sectors_ - num_fats_ * fat_sectors_) / spc_;
	if (total_clusters_ < 65525) {
		// Fallback to smaller spc if needed
		spc_ = 1;
		cluster_bytes_ = 512;
		fat_sectors_ = 1;
		for (int iter = 0; iter < 8; iter++) {
			uint32_t avail = data_sec - num_fats_ * fat_sectors_;
			uint32_t clus = avail / spc_;
			uint32_t needed = ((clus + 2) * 4 + 511) / 512;
			if (needed == fat_sectors_) break;
			fat_sectors_ = needed;
		}
		total_clusters_ = (part_sectors_ - reserved_sectors_ - num_fats_ * fat_sectors_) / spc_;
	}
	data_start_lba_ = part_lba_ + reserved_sectors_ + num_fats_ * fat_sectors_;

	fp_ = fopen(vhd_path, "w+b");
	if (!fp_) {
		err_ = std::string("Cannot create VHD: ") + vhd_path;
		return false;
	}
	wr_buf_.resize(VHD_WR_BUF_CAP);
	wr_buf_base_ = 0;
	wr_buf_len_ = 0;
	file_written_end_ = 0;

	// Do NOT seek-and-write at raw_size_ - 1 here! On exFAT SD cards, seeking to 128MB
	// synchronously zero-fills the entire file inside one blocking syscall (hanging the OSD).
	// Instead, write metadata + clusters sequentially and pad only the unused tail in finalize()!

	// 1. Write MBR at LBA 0
	uint8_t mbr[512];
	memcpy(mbr, mbr_512, 512);
	memset(mbr + 446, 0, 64);
	mbr[446 + 0] = 0x80; // Active
	mbr[446 + 1] = 0x20; // CHS start head
	mbr[446 + 2] = 0x21; // CHS start sec
	mbr[446 + 3] = 0x00; // CHS start cyl
	mbr[446 + 4] = 0x0C; // FAT32 LBA
	mbr[446 + 5] = 0xFE; // CHS end
	mbr[446 + 6] = 0xFF;
	mbr[446 + 7] = 0xFF;
	put_le32(mbr + 446 + 8, part_lba_);
	put_le32(mbr + 446 + 12, part_sectors_);
	mbr[510] = 0x55;
	mbr[511] = 0xAA;
	if (!write_at(0, mbr, 512)) return false;

	// 2. Build FAT32 VBR0 with MS-DOS 7.1 boot code
	uint8_t vbr0[512];
	memset(vbr0, 0, 512);
	memcpy(vbr0, vbr0_512, 3);             // jmp boot
	memcpy(vbr0 + 3, "MSWIN4.1", 8);       // OEM
	put_le16(vbr0 + 11, 512);              // bytes/sector
	vbr0[13] = (uint8_t)spc_;              // sectors/cluster
	put_le16(vbr0 + 14, (uint16_t)reserved_sectors_);
	vbr0[16] = (uint8_t)num_fats_;
	put_le16(vbr0 + 17, 0);                // root entries (0 for FAT32)
	put_le16(vbr0 + 19, 0);                // total sectors 16
	vbr0[21] = 0xF8;                       // media descriptor
	put_le16(vbr0 + 22, 0);                // fat size 16
	put_le16(vbr0 + 24, 63);               // sectors/track
	put_le16(vbr0 + 26, 255);              // heads
	put_le32(vbr0 + 28, part_lba_);        // hidden sectors
	put_le32(vbr0 + 32, part_sectors_);    // total sectors 32
	put_le32(vbr0 + 36, fat_sectors_);     // fat size 32
	put_le16(vbr0 + 40, 0);                // ext flags
	put_le16(vbr0 + 42, 0);                // fs version 0.0
	put_le32(vbr0 + 44, 2);                // root cluster = 2
	put_le16(vbr0 + 48, 1);                // FSInfo sector = 1
	put_le16(vbr0 + 50, 6);                // backup boot sector = 6
	// bytes 52..63 reserved = 0
	vbr0[64] = 0x80;                       // BIOS drive number
	vbr0[65] = 0x00;
	vbr0[66] = 0x29;                       // extended boot signature
	put_le32(vbr0 + 67, 0x45584F33);       // volume serial
	char lbl[11];
	memset(lbl, ' ', 11);
	if (volume_label) {
		for (int i = 0; i < 11 && volume_label[i]; i++)
			lbl[i] = (char)toupper((unsigned char)volume_label[i]);
	}
	memcpy(vbr0 + 71, lbl, 11);
	memcpy(vbr0 + 82, "FAT32   ", 8);
	memcpy(vbr0 + 90, vbr0_512 + 90, 512 - 90);
	vbr0[510] = 0x55;
	vbr0[511] = 0xAA;

	uint64_t part_off = (uint64_t)part_lba_ * 512ULL;
	if (!write_at(part_off + 0 * 512ULL, vbr0, 512)) return false;
	if (!write_at(part_off + 2 * 512ULL, vbr2_512, 512)) return false;
	// Mirror backup boot sectors (6 and 8)
	if (!write_at(part_off + 6 * 512ULL, vbr0, 512)) return false;
	if (!write_at(part_off + 8 * 512ULL, vbr2_512, 512)) return false;

	// 3. Initialize FAT in memory
	fat_.assign(total_clusters_ + 2, 0);
	fat_[0] = 0x0FFFFFF8;
	fat_[1] = 0x0FFFFFFF;
	fat_[2] = 0x0FFFFFFF; // root directory cluster 2
	next_free_cluster_ = 3;

	// 4. Initialize root directory node (with Volume Label entry first)
	dirs_.clear();
	DirNode root;
	root.first_cluster = 2;
	root.parent_cluster = 0;
	root.dirty = true;
	uint8_t vol_ent[32];
	memset(vol_ent, 0, 32);
	memcpy(vol_ent, lbl, 11);
	vol_ent[11] = FAT_ATTR_VOLID;
	root.raw_entries.insert(root.raw_entries.end(), vol_ent, vol_ent + 32);
	dirs_[""] = root;

	return true;
}

bool Fat32VhdWriter::init_fat16(const char *vhd_path,
                                uint32_t size_mb,
                                const uint8_t mbr_512[512],
                                const uint8_t vbr16_512[512],
                                const char *volume_label)
{
	close_abort();
	is_fat16_ = true;
	path_ = vhd_path;
	if (size_mb < 32) size_mb = 32;
	if (size_mb > 1984) size_mb = 1984;

	raw_size_ = (uint64_t)size_mb * 1024ULL * 1024ULL;
	part_lba_ = 63; // Classic DOS track-aligned start
	part_sectors_ = (uint32_t)((raw_size_ / 512ULL) - part_lba_);
	reserved_sectors_ = 1;
	num_fats_ = 2;
	root_ent_cnt_ = 512;
	root_dir_sectors_ = (root_ent_cnt_ * 32 + 511) / 512; // 32 sectors

	// Pick spc so total_clusters lies strictly inside FAT16 bounds [4085..65520]
	if (size_mb <= 128)       spc_ = 4;  // 2 KB clusters
	else if (size_mb <= 256)  spc_ = 8;  // 4 KB clusters
	else if (size_mb <= 512)  spc_ = 16; // 8 KB clusters
	else if (size_mb <= 1024) spc_ = 32; // 16 KB clusters
	else                      spc_ = 64; // 32 KB clusters
	cluster_bytes_ = spc_ * 512;

	uint32_t data_sec = part_sectors_ - reserved_sectors_ - root_dir_sectors_;
	fat_sectors_ = 1;
	for (int iter = 0; iter < 8; iter++) {
		uint32_t avail = data_sec - num_fats_ * fat_sectors_;
		uint32_t clus = avail / spc_;
		uint32_t needed = ((clus + 2) * 2 + 511) / 512;
		if (needed == fat_sectors_) break;
		fat_sectors_ = needed;
	}
	total_clusters_ = (data_sec - num_fats_ * fat_sectors_) / spc_;
	if (total_clusters_ > 65520) total_clusters_ = 65520;
	root_dir_lba_ = part_lba_ + reserved_sectors_ + num_fats_ * fat_sectors_;
	data_start_lba_ = root_dir_lba_ + root_dir_sectors_;

	fp_ = fopen(vhd_path, "w+b");
	if (!fp_) {
		err_ = std::string("Cannot create FAT16 VHD: ") + vhd_path;
		return false;
	}
	wr_buf_.resize(VHD_WR_BUF_CAP);
	wr_buf_base_ = 0;
	wr_buf_len_ = 0;
	file_written_end_ = 0;

	// 1. Write MBR at LBA 0 (partition type 0x06 = FAT16 > 32MB)
	uint8_t mbr[512];
	memcpy(mbr, mbr_512, 512);
	memset(mbr + 446, 0, 64);
	mbr[446 + 0] = 0x80; // Active
	mbr[446 + 1] = 0x01; // CHS start head 1
	mbr[446 + 2] = 0x01; // CHS start sec 1
	mbr[446 + 3] = 0x00; // CHS start cyl 0
	mbr[446 + 4] = 0x06; // FAT16B
	mbr[446 + 5] = 0xFE; // CHS end
	mbr[446 + 6] = 0xFF;
	mbr[446 + 7] = 0xFF;
	put_le32(mbr + 446 + 8, part_lba_);
	put_le32(mbr + 446 + 12, part_sectors_);
	mbr[510] = 0x55;
	mbr[511] = 0xAA;
	if (!write_at(0, mbr, 512)) return false;

	// 2. Patch FAT16 BPB into vbr16_512 and write at part_lba_
	uint8_t vbr[512];
	memcpy(vbr, vbr16_512, 512);
	memcpy(vbr + 3, "MSWIN4.1", 8);
	put_le16(vbr + 11, 512);
	vbr[13] = (uint8_t)spc_;
	put_le16(vbr + 14, (uint16_t)reserved_sectors_);
	vbr[16] = (uint8_t)num_fats_;
	put_le16(vbr + 17, (uint16_t)root_ent_cnt_);
	put_le16(vbr + 19, (part_sectors_ < 65536) ? (uint16_t)part_sectors_ : 0);
	vbr[21] = 0xF8;
	put_le16(vbr + 22, (uint16_t)fat_sectors_);
	put_le16(vbr + 24, 63);
	put_le16(vbr + 26, 16);
	put_le32(vbr + 28, part_lba_);
	put_le32(vbr + 32, (part_sectors_ >= 65536) ? part_sectors_ : 0);
	vbr[36] = 0x80; // BIOS drive num
	vbr[37] = 0x00;
	vbr[38] = 0x29; // Extended boot signature
	put_le32(vbr + 39, 0x45584F16);
	char lbl[11];
	memset(lbl, ' ', 11);
	if (volume_label) {
		for (int i = 0; i < 11 && volume_label[i]; i++)
			lbl[i] = (char)toupper((unsigned char)volume_label[i]);
	}
	memcpy(vbr + 43, lbl, 11);
	memcpy(vbr + 54, "FAT16   ", 8);
	vbr[510] = 0x55;
	vbr[511] = 0xAA;

	uint64_t part_off = (uint64_t)part_lba_ * 512ULL;
	if (!write_at(part_off, vbr, 512)) return false;

	// 3. Initialize FAT in memory (cluster 2 is first data cluster -> IO.SYS!)
	fat_.assign(total_clusters_ + 2, 0);
	fat_[0] = 0xFFF8;
	fat_[1] = 0xFFFF;
	next_free_cluster_ = 2;

	// 4. Initialize fixed root directory node (first_cluster = 0 marks fixed FAT16 root)
	dirs_.clear();
	DirNode root;
	root.first_cluster = 0;
	root.parent_cluster = 0;
	root.dirty = true;
	uint8_t vol_ent[32];
	memset(vol_ent, 0, 32);
	memcpy(vol_ent, lbl, 11);
	vol_ent[11] = FAT_ATTR_VOLID;
	root.raw_entries.insert(root.raw_entries.end(), vol_ent, vol_ent + 32);
	dirs_[""] = root;

	return true;
}

std::string Fat32VhdWriter::norm_upper(const std::string &s)
{
	std::string r;
	r.reserve(s.size());
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == '\\') c = '/';
		if (c == '/' && (r.empty() || r.back() == '/')) continue;
		r.push_back((char)toupper((unsigned char)c));
	}
	while (!r.empty() && r.back() == '/') r.pop_back();
	return r;
}

void Fat32VhdWriter::split_path(const std::string &rel_path, std::string &dir_out, std::string &file_out)
{
	std::string p = rel_path;
	for (size_t i = 0; i < p.size(); i++) if (p[i] == '\\') p[i] = '/';
	while (!p.empty() && p.front() == '/') p.erase(p.begin());
	while (!p.empty() && p.back() == '/') p.pop_back();
	size_t slash = p.rfind('/');
	if (slash == std::string::npos) {
		dir_out.clear();
		file_out = p;
	} else {
		dir_out = p.substr(0, slash);
		file_out = p.substr(slash + 1);
	}
}

static bool is_valid_83_char(unsigned char c)
{
	if (c >= 'A' && c <= 'Z') return true;
	if (c >= '0' && c <= '9') return true;
	switch (c) {
		case '$': case '%': case '\'': case '-': case '_': case '@':
		case '~': case '`': case '!': case '(': case ')': case '{':
		case '}': case '^': case '#': case '&':
			return true;
		default:
			return false;
	}
}

bool Fat32VhdWriter::needs_lfn(const std::string &name, char out_short[11])
{
	memset(out_short, ' ', 11);
	if (name.empty() || name == "." || name == "..") return true;

	size_t dot = name.rfind('.');
	std::string base = (dot == std::string::npos) ? name : name.substr(0, dot);
	std::string ext  = (dot == std::string::npos) ? "" : name.substr(dot + 1);

	// Check if there are multiple dots, leading dot, trailing space/dot, or >8/>3
	bool lfn = false;
	if (base.empty() || base.size() > 8 || ext.size() > 3) lfn = true;
	if (dot != std::string::npos && base.find('.') != std::string::npos) lfn = true;
	if (name.back() == '.' || name.back() == ' ') lfn = true;

	if (!lfn) {
		for (size_t i = 0; i < base.size(); i++) {
			unsigned char c = (unsigned char)base[i];
			unsigned char u = (unsigned char)toupper(c);
			if (!is_valid_83_char(u)) { lfn = true; break; }
			out_short[i] = (char)u;
		}
	}
	if (!lfn) {
		for (size_t i = 0; i < ext.size(); i++) {
			unsigned char c = (unsigned char)ext[i];
			unsigned char u = (unsigned char)toupper(c);
			if (!is_valid_83_char(u)) { lfn = true; break; }
			out_short[8 + i] = (char)u;
		}
	}
	// Note: for pure DOS/Win3.1 compatibility, uppercase-only valid 8.3 names
	// (even if original zip has mixed case like "Comix.exe") do NOT need LFN!
	return lfn;
}

void Fat32VhdWriter::make_unique_short(DirNode &dir, const std::string &name, char out_short[11])
{
	bool lfn = needs_lfn(name, out_short);
	if (!lfn) {
		std::string key(out_short, 11);
		if (dir.used_short.find(key) == dir.used_short.end()) {
			dir.used_short[key] = true;
			return;
		}
	}

	// Build sanitized base + ext for ~N generation
	std::string clean_base, clean_ext;
	size_t dot = name.rfind('.');
	std::string raw_base = (dot == std::string::npos) ? name : name.substr(0, dot);
	std::string raw_ext  = (dot == std::string::npos) ? "" : name.substr(dot + 1);
	for (size_t i = 0; i < raw_base.size(); i++) {
		unsigned char u = (unsigned char)toupper((unsigned char)raw_base[i]);
		if (u == ' ' || u == '.') continue;
		clean_base.push_back(is_valid_83_char(u) ? (char)u : '_');
	}
	if (clean_base.empty()) clean_base = "FILE";
	for (size_t i = 0; i < raw_ext.size() && clean_ext.size() < 3; i++) {
		unsigned char u = (unsigned char)toupper((unsigned char)raw_ext[i]);
		if (u == ' ' || u == '.') continue;
		clean_ext.push_back(is_valid_83_char(u) ? (char)u : '_');
	}

	for (int n = 1; n <= 999999; n++) {
		char suffix[16];
		snprintf(suffix, sizeof(suffix), "~%d", n);
		size_t slen = strlen(suffix);
		size_t blen = (slen < 8) ? (8 - slen) : 0;
		memset(out_short, ' ', 11);
		for (size_t i = 0; i < blen && i < clean_base.size(); i++) out_short[i] = clean_base[i];
		size_t pos = std::min(blen, clean_base.size());
		memcpy(out_short + pos, suffix, slen);
		for (size_t i = 0; i < clean_ext.size(); i++) out_short[8 + i] = clean_ext[i];
		std::string key(out_short, 11);
		if (dir.used_short.find(key) == dir.used_short.end()) {
			dir.used_short[key] = true;
			return;
		}
	}
}

uint8_t Fat32VhdWriter::lfn_checksum(const char short_name[11])
{
	uint8_t sum = 0;
	for (int i = 0; i < 11; i++) {
		sum = (uint8_t)(((sum & 1) ? 0x80 : 0) + (sum >> 1) + (uint8_t)short_name[i]);
	}
	return sum;
}

static void append_lfn_entries(std::vector<uint8_t> &raw, const std::string &name, const char short_name[11])
{
	uint8_t cksum = 0;
	for (int i = 0; i < 11; i++)
		cksum = (uint8_t)(((cksum & 1) ? 0x80 : 0) + (cksum >> 1) + (uint8_t)short_name[i]);

	size_t len = name.size();
	size_t num_entries = (len + 12) / 13;
	for (size_t idx = num_entries; idx >= 1; idx--) {
		uint8_t ent[32];
		memset(ent, 0xFF, 32);
		ent[0] = (uint8_t)(idx | (idx == num_entries ? 0x40 : 0x00));
		ent[11] = 0x0F; // LFN attr
		ent[12] = 0x00;
		ent[13] = cksum;
		ent[26] = 0x00;
		ent[27] = 0x00;

		static const int offsets[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
		size_t base = (idx - 1) * 13;
		for (size_t j = 0; j < 13; j++) {
			size_t ci = base + j;
			uint16_t ch = 0xFFFF;
			if (ci < len) ch = (uint8_t)name[ci];
			else if (ci == len) ch = 0x0000;
			put_le16(ent + offsets[j], ch);
		}
		raw.insert(raw.end(), ent, ent + 32);
	}
}

Fat32VhdWriter::DirNode *Fat32VhdWriter::get_or_create_dir(const std::string &dir_path)
{
	std::string key = norm_upper(dir_path);
	auto it = dirs_.find(key);
	if (it != dirs_.end()) return &it->second;

	std::string parent_str, leaf;
	split_path(dir_path, parent_str, leaf);
	DirNode *parent = get_or_create_dir(parent_str);
	if (!parent) return NULL;

	std::string leaf_upper = norm_upper(leaf);
	auto pit = parent->by_name.find(leaf_upper);
	if (pit != parent->by_name.end() && pit->second.is_dir) {
		return &dirs_[key];
	}

	uint32_t clus = alloc_cluster();
	if (!clus) return NULL;

	// Create directory entry in parent
	char short_name[11];
	bool lfn = needs_lfn(leaf, short_name);
	if (lfn || parent->used_short.count(std::string(short_name, 11))) {
		make_unique_short(*parent, leaf, short_name);
		lfn = true;
	} else {
		parent->used_short[std::string(short_name, 11)] = true;
	}

	if (lfn) append_lfn_entries(parent->raw_entries, leaf, short_name);

	size_t ent_idx = parent->raw_entries.size();
	uint8_t ent[32];
	memset(ent, 0, 32);
	memcpy(ent, short_name, 11);
	ent[11] = FAT_ATTR_DIR;
	put_le16(ent + 16, 0x5D92);
	put_le16(ent + 18, 0x5D92);
	put_le16(ent + 20, (uint16_t)(clus >> 16));
	put_le16(ent + 22, 0x0000);
	put_le16(ent + 24, 0x5D92);
	put_le16(ent + 26, (uint16_t)(clus & 0xFFFF));
	put_le32(ent + 28, 0);
	parent->raw_entries.insert(parent->raw_entries.end(), ent, ent + 32);
	parent->dirty = true;

	DirEntryRef ref;
	ref.upper_name = leaf_upper;
	memcpy(ref.short_name, short_name, 11);
	ref.entry_index = ent_idx;
	ref.is_dir = true;
	ref.first_cluster = clus;
	parent->by_name[leaf_upper] = ref;

	// Create child DirNode with "." and ".." entries
	DirNode node;
	node.first_cluster = clus;
	node.parent_cluster = is_fat16_
		? ((parent->first_cluster == 0) ? 0 : parent->first_cluster)
		: ((parent->first_cluster == 2) ? 0 : parent->first_cluster);
	node.dirty = true;

	uint8_t dot[32], dotdot[32];
	memset(dot, 0, 32);
	memset(dotdot, 0, 32);
	memcpy(dot, ".          ", 11);
	dot[11] = FAT_ATTR_DIR;
	put_le16(dot + 20, (uint16_t)(clus >> 16));
	put_le16(dot + 26, (uint16_t)(clus & 0xFFFF));
	put_le16(dot + 24, 0x5D92);

	memcpy(dotdot, "..         ", 11);
	dotdot[11] = FAT_ATTR_DIR;
	put_le16(dotdot + 20, (uint16_t)(node.parent_cluster >> 16));
	put_le16(dotdot + 26, (uint16_t)(node.parent_cluster & 0xFFFF));
	put_le16(dotdot + 24, 0x5D92);

	node.raw_entries.insert(node.raw_entries.end(), dot, dot + 32);
	node.raw_entries.insert(node.raw_entries.end(), dotdot, dotdot + 32);
	dirs_[key] = node;
	return &dirs_[key];
}

bool Fat32VhdWriter::ensure_dir(const std::string &rel_path)
{
	return get_or_create_dir(rel_path) != NULL;
}

bool Fat32VhdWriter::has_file(const std::string &rel_path) const
{
	std::string dir_str, file_str;
	split_path(rel_path, dir_str, file_str);
	std::string dkey = norm_upper(dir_str);
	auto dit = dirs_.find(dkey);
	if (dit == dirs_.end()) return false;
	std::string fkey = norm_upper(file_str);
	auto fit = dit->second.by_name.find(fkey);
	return fit != dit->second.by_name.end() && !fit->second.is_dir;
}

bool Fat32VhdWriter::upsert_file_entry(DirNode &dir,
                                       const std::string &filename,
                                       uint32_t first_cluster,
                                       uint32_t file_size,
                                       uint8_t attr,
                                       uint16_t dos_date,
                                       uint16_t dos_time)
{
	std::string fkey = norm_upper(filename);
	auto it = dir.by_name.find(fkey);
	if (it != dir.by_name.end()) {
		if (it->second.is_dir) {
			err_ = "Path collision between file and dir: " + filename;
			return false;
		}
		// Free old cluster chain and update entry in place
		if (it->second.first_cluster >= 2) free_chain(it->second.first_cluster);
		it->second.first_cluster = first_cluster;
		uint8_t *ent = &dir.raw_entries[it->second.entry_index];
		ent[11] = attr;
		put_le16(ent + 14, dos_time);
		put_le16(ent + 16, dos_date);
		put_le16(ent + 18, dos_date);
		put_le16(ent + 20, (uint16_t)(first_cluster >> 16));
		put_le16(ent + 22, dos_time);
		put_le16(ent + 24, dos_date);
		put_le16(ent + 26, (uint16_t)(first_cluster & 0xFFFF));
		put_le32(ent + 28, file_size);
		dir.dirty = true;
		return true;
	}

	char short_name[11];
	bool lfn = needs_lfn(filename, short_name);
	if (lfn || dir.used_short.count(std::string(short_name, 11))) {
		make_unique_short(dir, filename, short_name);
		lfn = true;
	} else {
		dir.used_short[std::string(short_name, 11)] = true;
	}

	if (lfn) append_lfn_entries(dir.raw_entries, filename, short_name);

	size_t ent_idx = dir.raw_entries.size();
	uint8_t ent[32];
	memset(ent, 0, 32);
	memcpy(ent, short_name, 11);
	ent[11] = attr;
	put_le16(ent + 14, dos_time);
	put_le16(ent + 16, dos_date);
	put_le16(ent + 18, dos_date);
	put_le16(ent + 20, (uint16_t)(first_cluster >> 16));
	put_le16(ent + 22, dos_time);
	put_le16(ent + 24, dos_date);
	put_le16(ent + 26, (uint16_t)(first_cluster & 0xFFFF));
	put_le32(ent + 28, file_size);
	dir.raw_entries.insert(dir.raw_entries.end(), ent, ent + 32);
	dir.dirty = true;

	DirEntryRef ref;
	ref.upper_name = fkey;
	memcpy(ref.short_name, short_name, 11);
	ref.entry_index = ent_idx;
	ref.is_dir = false;
	ref.first_cluster = first_cluster;
	dir.by_name[fkey] = ref;
	return true;
}

bool Fat32VhdWriter::begin_stream_file(const std::string &rel_path,
                                       uint32_t total_size,
                                       uint8_t attr,
                                       uint16_t dos_date,
                                       uint16_t dos_time)
{
	if (streaming_) {
		err_ = "Already streaming a file";
		return false;
	}
	std::string dir_str, file_str;
	split_path(rel_path, dir_str, file_str);
	if (file_str.empty()) return true;

	DirNode *dir = get_or_create_dir(dir_str);
	if (!dir) return false;

	streaming_ = true;
	stream_dir_key_ = norm_upper(dir_str);
	stream_filename_ = file_str;
	stream_total_size_ = total_size;
	stream_remaining_ = total_size;
	stream_attr_ = attr;
	stream_date_ = dos_date;
	stream_time_ = dos_time;
	stream_first_cluster_ = 0;
	stream_cur_cluster_ = 0;
	stream_off_in_cluster_ = 0;
	return true;
}

bool Fat32VhdWriter::write_stream_chunk(const void *data, uint32_t len)
{
	if (!streaming_) return false;
	const uint8_t *p = (const uint8_t *)data;
	while (len > 0) {
		if (stream_cur_cluster_ == 0 || stream_off_in_cluster_ >= cluster_bytes_) {
			uint32_t next_c = alloc_cluster();
			if (!next_c) return false;
			if (stream_first_cluster_ == 0) {
				stream_first_cluster_ = next_c;
			} else {
				fat_[stream_cur_cluster_] = next_c;
			}
			stream_cur_cluster_ = next_c;
			stream_off_in_cluster_ = 0;
		}
		uint32_t space = cluster_bytes_ - stream_off_in_cluster_;
		uint32_t take = (len < space) ? len : space;
		if (!write_at(cluster_offset(stream_cur_cluster_) + stream_off_in_cluster_, p, take))
			return false;
		p += take;
		len -= take;
		stream_off_in_cluster_ += take;
		if (stream_remaining_ >= take) stream_remaining_ -= take;
		else stream_remaining_ = 0;
	}
	return true;
}

bool Fat32VhdWriter::finish_stream_file()
{
	if (!streaming_) return true;
	// Zero-pad tail of final cluster for cleanliness
	if (stream_cur_cluster_ != 0 && stream_off_in_cluster_ < cluster_bytes_) {
		static uint8_t zeros[16384] = {};
		uint32_t rem = cluster_bytes_ - stream_off_in_cluster_;
		uint64_t off = cluster_offset(stream_cur_cluster_) + stream_off_in_cluster_;
		while (rem > 0) {
			uint32_t chunk = rem > sizeof(zeros) ? (uint32_t)sizeof(zeros) : rem;
			if (!write_at(off, zeros, chunk)) return false;
			off += chunk;
			rem -= chunk;
		}
	}
	auto it = dirs_.find(stream_dir_key_);
	if (it == dirs_.end()) {
		err_ = "Missing directory node on stream finish";
		streaming_ = false;
		return false;
	}
	bool ok = upsert_file_entry(it->second, stream_filename_, stream_first_cluster_,
	                            stream_total_size_, stream_attr_, stream_date_, stream_time_);
	streaming_ = false;
	return ok;
}

bool Fat32VhdWriter::add_file(const std::string &rel_path,
                              const void *data,
                              uint32_t size,
                              uint8_t attr,
                              uint16_t dos_date,
                              uint16_t dos_time)
{
	if (!begin_stream_file(rel_path, size, attr, dos_date, dos_time)) return false;
	if (size > 0 && !write_stream_chunk(data, size)) return false;
	return finish_stream_file();
}

bool Fat32VhdWriter::flush_dir(DirNode &dir)
{
	if (is_fat16_ && dir.first_cluster == 0) {
		// Fixed FAT16 root directory area
		size_t root_bytes = (size_t)root_dir_sectors_ * 512;
		if (dir.raw_entries.size() > root_bytes) {
			err_ = "FAT16 root directory exceeded 512 entries";
			return false;
		}
		std::vector<uint8_t> rbuf(root_bytes, 0);
		if (!dir.raw_entries.empty())
			memcpy(rbuf.data(), dir.raw_entries.data(), dir.raw_entries.size());
		if (!write_at((uint64_t)root_dir_lba_ * 512ULL, rbuf.data(), root_bytes)) return false;
		dir.dirty = false;
		return true;
	}

	// Ensure trailing 32-byte zero terminator exists
	size_t total_bytes = dir.raw_entries.size() + 32;
	uint32_t needed_clusters = (uint32_t)((total_bytes + cluster_bytes_ - 1) / cluster_bytes_);
	if (needed_clusters == 0) needed_clusters = 1;

	std::vector<uint32_t> chain;
	uint32_t c = dir.first_cluster;
	chain.push_back(c);
	while (chain.size() < needed_clusters) {
		uint32_t nxt = fat_[c] & 0x0FFFFFFF;
		if (nxt >= 2 && nxt < total_clusters_ + 2 && nxt < 0x0FFFFFF8) {
			c = nxt;
		} else {
			uint32_t nc = alloc_cluster();
			if (!nc) return false;
			fat_[c] = nc;
			c = nc;
		}
		chain.push_back(c);
	}
	fat_[chain.back()] = 0x0FFFFFFF;

	std::vector<uint8_t> clus_buf(cluster_bytes_, 0);
	size_t src_off = 0;
	for (size_t i = 0; i < chain.size(); i++) {
		memset(clus_buf.data(), 0, cluster_bytes_);
		if (src_off < dir.raw_entries.size()) {
			size_t take = std::min((size_t)cluster_bytes_, dir.raw_entries.size() - src_off);
			memcpy(clus_buf.data(), dir.raw_entries.data() + src_off, take);
			src_off += take;
		}
		if (!write_at(cluster_offset(chain[i]), clus_buf.data(), cluster_bytes_)) return false;
	}
	dir.dirty = false;
	return true;
}

bool Fat32VhdWriter::finalize(fat32_progress_fn progress_cb, void *progress_opaque)
{
	if (finalized_) return true;
	if (!fp_) return false;

	// 1. Flush all directory clusters (may allocate extra clusters for big dirs!)
	for (auto it = dirs_.begin(); it != dirs_.end(); ++it) {
		if (!flush_dir(it->second)) return false;
	}

	uint64_t part_off = (uint64_t)part_lba_ * 512ULL;
	if (!is_fat16_) {
		// 2. Compute exact free cluster count & next free cluster for FSInfo
		uint32_t free_count = 0;
		uint32_t first_free = 0xFFFFFFFF;
		for (uint32_t c = 2; c < total_clusters_ + 2; c++) {
			if ((fat_[c] & 0x0FFFFFFF) == 0) {
				free_count++;
				if (first_free == 0xFFFFFFFF) first_free = c;
			}
		}

		// 3. Write FSInfo at sector 1 and backup at sector 7
		uint8_t fsi[512];
		memset(fsi, 0, 512);
		put_le32(fsi + 0, 0x41615252);   // LeadSig "RRaA"
		put_le32(fsi + 484, 0x61417272); // StrucSig "rrAa"
		put_le32(fsi + 488, free_count);
		put_le32(fsi + 492, first_free);
		put_le32(fsi + 508, 0xAA550000); // TrailSig
		if (!write_at(part_off + 1 * 512ULL, fsi, 512)) return false;
		if (!write_at(part_off + 7 * 512ULL, fsi, 512)) return false;
	}

	// 4. Write FAT1 and FAT2
	size_t fat_bytes = (size_t)fat_sectors_ * 512;
	std::vector<uint8_t> fat_raw(fat_bytes, 0);
	if (is_fat16_) {
		for (size_t c = 0; c < fat_.size() && (c * 2 + 2) <= fat_bytes; c++) {
			uint16_t v = (fat_[c] >= 0x0FFFFFF8) ? 0xFFFF : (uint16_t)(fat_[c] & 0xFFFF);
			put_le16(fat_raw.data() + c * 2, v);
		}
	} else {
		for (size_t c = 0; c < fat_.size() && (c * 4 + 4) <= fat_bytes; c++) {
			put_le32(fat_raw.data() + c * 4, fat_[c]);
		}
	}
	uint64_t fat1_off = part_off + (uint64_t)reserved_sectors_ * 512ULL;
	uint64_t fat2_off = fat1_off + (uint64_t)fat_sectors_ * 512ULL;
	if (!write_at(fat1_off, fat_raw.data(), fat_bytes)) return false;
	if (!write_at(fat2_off, fat_raw.data(), fat_bytes)) return false;
	if (!flush_wr_buf()) return false;

	// 5. Sequentially zero-pad unused tail to raw_size_ in 1 MiB chunks with live progress
	if (file_written_end_ < raw_size_) {
		std::vector<uint8_t> zbuf(VHD_WR_BUF_CAP, 0);
		if (fseeko(fp_, (off_t)file_written_end_, SEEK_SET) != 0) {
			err_ = "fseeko tail pad failed";
			return false;
		}
		uint64_t pos = file_written_end_;
		uint64_t tail_total = raw_size_ - file_written_end_;
		uint64_t tail_done = 0;
		while (pos < raw_size_) {
			size_t chunk = (raw_size_ - pos > zbuf.size()) ? zbuf.size() : (size_t)(raw_size_ - pos);
			if (fwrite(zbuf.data(), 1, chunk, fp_) != chunk) {
				err_ = "fwrite tail pad failed";
				return false;
			}
			pos += chunk;
			tail_done += chunk;
			if (progress_cb && ((tail_done % (2 * 1024 * 1024)) == 0 || pos >= raw_size_)) {
				progress_cb(progress_opaque, tail_done, tail_total);
			}
		}
		file_written_end_ = raw_size_;
	}

	// 6. Append 512-byte Fixed VHD footer at raw_size_
	uint8_t footer[512];
	build_vhd_footer(footer, raw_size_);
	if (!write_at(raw_size_, footer, 512) || !flush_wr_buf()) return false;

	fflush(fp_);
	fclose(fp_);
	fp_ = NULL;
	finalized_ = true;
	return true;
}

// =============================================================================
// On-the-fly FAT12 Floppy Image Builder (for `mount a <dir> -t floppy`)
// =============================================================================

static void fat12_set(uint8_t *fat, uint16_t clus, uint16_t val)
{
	uint32_t off = (uint32_t)clus + ((uint32_t)clus >> 1);
	if (clus & 1) {
		fat[off]     = (uint8_t)((fat[off] & 0x0F) | ((val & 0x0F) << 4));
		fat[off + 1] = (uint8_t)((val >> 4) & 0xFF);
	} else {
		fat[off]     = (uint8_t)(val & 0xFF);
		fat[off + 1] = (uint8_t)((fat[off + 1] & 0xF0) | ((val >> 8) & 0x0F));
	}
}

static void make_simple_83(const std::string &name, char out[11])
{
	memset(out, ' ', 11);
	size_t dot = name.rfind('.');
	std::string base = (dot == std::string::npos) ? name : name.substr(0, dot);
	std::string ext  = (dot == std::string::npos) ? ""   : name.substr(dot + 1);
	int bi = 0;
	for (size_t i = 0; i < base.size() && bi < 8; i++) {
		unsigned char c = (unsigned char)toupper((unsigned char)base[i]);
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~' || c == '!')
			out[bi++] = (char)c;
	}
	if (bi == 0) out[0] = '_';
	int ei = 0;
	for (size_t i = 0; i < ext.size() && ei < 3; i++) {
		unsigned char c = (unsigned char)toupper((unsigned char)ext[i]);
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~')
			out[8 + ei++] = (char)c;
	}
}

struct HostTreeItem {
	std::string host_path;
	std::string name;
	bool is_dir;
	uint32_t size;
	std::vector<HostTreeItem> children;
};

static bool scan_host_tree(const std::string &dir_path, HostTreeItem &node, uint64_t &total_bytes)
{
#ifndef _WIN32
	DIR *d = opendir(dir_path.c_str());
	if (!d) return false;
	std::vector<std::string> names;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		names.push_back(de->d_name);
	}
	closedir(d);
	std::sort(names.begin(), names.end(), [](const std::string &a, const std::string &b) {
		for (size_t i = 0; i < a.size() && i < b.size(); i++) {
			int ca = toupper((unsigned char)a[i]);
			int cb = toupper((unsigned char)b[i]);
			if (ca != cb) return ca < cb;
		}
		return a.size() < b.size();
	});
	for (size_t i = 0; i < names.size(); i++) {
		std::string full = dir_path + "/" + names[i];
		struct stat st;
		if (stat(full.c_str(), &st) != 0) continue;
		HostTreeItem child;
		child.host_path = full;
		child.name = names[i];
		child.is_dir = S_ISDIR(st.st_mode);
		child.size = child.is_dir ? 0 : (uint32_t)st.st_size;
		if (child.is_dir) {
			scan_host_tree(full, child, total_bytes);
		} else {
			total_bytes += child.size;
		}
		node.children.push_back(child);
	}
	return true;
#else
	(void)dir_path; (void)node; (void)total_bytes;
	return false;
#endif
}

bool build_fat12_floppy_from_dir(const char *src_dir,
                                 const char *out_img_path,
                                 const char *volume_label,
                                 std::string *err_out)
{
	HostTreeItem root;
	root.host_path = src_dir;
	root.is_dir = true;
	root.size = 0;
	uint64_t total_bytes = 0;
	if (!scan_host_tree(src_dir, root, total_bytes)) {
		if (err_out) *err_out = std::string("Cannot scan floppy dir: ") + src_dir;
		return false;
	}

	// Standard 1.44 MB (2880 sectors) or 2.88 MB (5760 sectors) floppy geometry
	bool use_288 = (total_bytes > 1380000ULL);
	uint32_t tot_sec   = use_288 ? 5760 : 2880;
	uint32_t spc       = use_288 ? 2 : 1;
	uint32_t fat_secs  = 9;
	uint32_t root_ents = use_288 ? 240 : 224;
	uint32_t spt       = use_288 ? 36 : 18;
	uint32_t root_secs = (root_ents * 32 + 511) / 512;
	uint32_t data_lba  = 1 + 2 * fat_secs + root_secs;
	uint32_t max_clus  = (tot_sec - data_lba) / spc;
	uint32_t clus_sz   = spc * 512;

	std::vector<uint8_t> img((size_t)tot_sec * 512, 0);

	// Boot sector BPB
	uint8_t *bs = img.data();
	bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90;
	memcpy(bs + 3, "MSDOS5.0", 8);
	put_le16(bs + 11, 512);
	bs[13] = (uint8_t)spc;
	put_le16(bs + 14, 1);
	bs[16] = 2;
	put_le16(bs + 17, (uint16_t)root_ents);
	put_le16(bs + 19, (uint16_t)tot_sec);
	bs[21] = 0xF0;
	put_le16(bs + 22, (uint16_t)fat_secs);
	put_le16(bs + 24, (uint16_t)spt);
	put_le16(bs + 26, 2);
	put_le32(bs + 28, 0);
	put_le32(bs + 32, 0);
	bs[36] = 0x00;
	bs[38] = 0x29;
	put_le32(bs + 39, 0x45584F12);
	char lbl[11];
	memset(lbl, ' ', 11);
	if (volume_label) {
		for (int i = 0; i < 11 && volume_label[i]; i++)
			lbl[i] = (char)toupper((unsigned char)volume_label[i]);
	}
	memcpy(bs + 43, lbl, 11);
	memcpy(bs + 54, "FAT12   ", 8);
	bs[510] = 0x55; bs[511] = 0xAA;

	std::vector<uint8_t> fat(fat_secs * 512, 0);
	fat[0] = 0xF0; fat[1] = 0xFF; fat[2] = 0xFF;
	uint16_t next_clus = 2;

	auto alloc_c = [&]() -> uint16_t {
		if (next_clus >= max_clus + 2) return 0;
		uint16_t c = next_clus++;
		fat12_set(fat.data(), c, 0xFFF);
		return c;
	};

	auto write_dir_rec = [&](std::vector<uint8_t> &entries, const char name83[11],
	                         uint8_t attr, uint16_t clus, uint32_t sz) {
		uint8_t e[32];
		memset(e, 0, 32);
		memcpy(e, name83, 11);
		e[11] = attr;
		put_le16(e + 22, 0x0000);
		put_le16(e + 24, 0x5D92);
		put_le16(e + 26, clus);
		put_le32(e + 28, sz);
		entries.insert(entries.end(), e, e + 32);
	};

	struct Builder {
		static bool populate(const HostTreeItem &dir, uint16_t my_clus, uint16_t parent_clus,
		                     std::vector<uint8_t> &img, std::vector<uint8_t> &fat,
		                     uint32_t data_lba, uint32_t clus_sz, uint32_t max_clus,
		                     uint16_t &next_clus, std::vector<uint8_t> *root_out,
		                     const char *vol_lbl, std::string *err_out)
		{
			auto alloc = [&]() -> uint16_t {
				if (next_clus >= max_clus + 2) return 0;
				uint16_t c = next_clus++;
				fat12_set(fat.data(), c, 0xFFF);
				return c;
			};
			auto push_ent = [](std::vector<uint8_t> &dst, const char n83[11], uint8_t attr, uint16_t c, uint32_t sz) {
				uint8_t e[32];
				memset(e, 0, 32);
				memcpy(e, n83, 11);
				e[11] = attr;
				put_le16(e + 24, 0x5D92);
				put_le16(e + 26, c);
				put_le32(e + 28, sz);
				dst.insert(dst.end(), e, e + 32);
			};

			std::vector<uint8_t> entries;
			if (root_out) {
				push_ent(entries, vol_lbl, FAT_ATTR_VOLID, 0, 0);
			} else {
				push_ent(entries, ".          ", FAT_ATTR_DIR, my_clus, 0);
				push_ent(entries, "..         ", FAT_ATTR_DIR, parent_clus, 0);
			}

			for (size_t i = 0; i < dir.children.size(); i++) {
				const HostTreeItem &ch = dir.children[i];
				char n83[11];
				make_simple_83(ch.name, n83);
				if (ch.is_dir) {
					uint16_t dc = alloc();
					if (!dc) { if (err_out) *err_out = "Floppy full (dir)"; return false; }
					push_ent(entries, n83, FAT_ATTR_DIR, dc, 0);
					if (!populate(ch, dc, root_out ? 0 : my_clus, img, fat,
					              data_lba, clus_sz, max_clus, next_clus, NULL, vol_lbl, err_out))
						return false;
				} else {
					FILE *f = fopen(ch.host_path.c_str(), "rb");
					if (!f) continue;
					std::vector<uint8_t> fbuf(ch.size);
					if (ch.size > 0) (void)fread(fbuf.data(), 1, ch.size, f);
					fclose(f);

					uint16_t first_c = 0, prev_c = 0;
					size_t off = 0;
					while (off < fbuf.size()) {
						uint16_t c = alloc();
						if (!c) { if (err_out) *err_out = "Floppy full (file)"; return false; }
						if (!first_c) first_c = c;
						if (prev_c) fat12_set(fat.data(), prev_c, c);
						prev_c = c;
						size_t take = std::min((size_t)clus_sz, fbuf.size() - off);
						uint32_t img_off = (data_lba + (uint32_t)(c - 2) * (clus_sz / 512)) * 512;
						memcpy(img.data() + img_off, fbuf.data() + off, take);
						off += take;
					}
					push_ent(entries, n83, FAT_ATTR_ARCHIVE, first_c, (uint32_t)fbuf.size());
				}
			}

			if (root_out) {
				*root_out = entries;
				return true;
			}
			// Write subdir clusters starting at my_clus
			size_t off = 0;
			uint16_t cur_c = my_clus;
			while (off < entries.size() || off == 0) {
				uint32_t img_off = (data_lba + (uint32_t)(cur_c - 2) * (clus_sz / 512)) * 512;
				size_t take = std::min((size_t)clus_sz, entries.size() - off);
				if (take > 0) memcpy(img.data() + img_off, entries.data() + off, take);
				off += take;
				if (off < entries.size()) {
					uint16_t nc = alloc();
					if (!nc) { if (err_out) *err_out = "Floppy full (subdir ext)"; return false; }
					fat12_set(fat.data(), cur_c, nc);
					cur_c = nc;
				} else {
					break;
				}
			}
			return true;
		}
	};

	(void)alloc_c;
	(void)write_dir_rec;
	std::vector<uint8_t> root_entries;
	if (!Builder::populate(root, 0, 0, img, fat, data_lba, clus_sz, max_clus, next_clus,
	                       &root_entries, lbl, err_out))
		return false;

	if (root_entries.size() > root_secs * 512) {
		if (err_out) *err_out = "Floppy root directory full";
		return false;
	}
	memcpy(img.data() + 1 * 512, fat.data(), fat.size());
	memcpy(img.data() + (1 + fat_secs) * 512, fat.data(), fat.size());
	memcpy(img.data() + (1 + 2 * fat_secs) * 512, root_entries.data(), root_entries.size());

	FILE *out = fopen(out_img_path, "wb");
	if (!out) {
		if (err_out) *err_out = std::string("Cannot write floppy image: ") + out_img_path;
		return false;
	}
	bool ok = (fwrite(img.data(), 1, img.size(), out) == img.size());
	fclose(out);
	return ok;
}

// =============================================================================
// On-the-fly ISO9660 CD-ROM Image Builder (for `mount d <dir> -t cdrom -label`)
// =============================================================================

static inline void put_both16(uint8_t *p, uint16_t v)
{
	put_le16(p, v);
	put_be16(p + 2, v);
}

static inline void put_both32(uint8_t *p, uint32_t v)
{
	put_le32(p, v);
	put_be32(p + 4, v);
}

static std::string iso_clean_name(const std::string &name, bool is_dir)
{
	std::string out;
	for (size_t i = 0; i < name.size(); i++) {
		unsigned char c = (unsigned char)toupper((unsigned char)name[i]);
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.')
			out.push_back((char)c);
		else
			out.push_back('_');
	}
	if (out.empty()) out = "_";
	if (!is_dir) {
		if (out.find('.') == std::string::npos) out += ".";
		out += ";1";
	}
	return out;
}

static void iso_append_dir_rec(std::vector<uint8_t> &buf,
                               const std::string &ident,
                               uint32_t lba,
                               uint32_t size,
                               bool is_dir)
{
	uint8_t ilen = (uint8_t)ident.size();
	uint8_t rlen = (uint8_t)(33 + ilen + ((ilen & 1) ? 0 : 1));
	// ISO9660 rule: a directory record must never straddle a 2048-byte sector boundary!
	size_t off_in_sec = buf.size() & 2047;
	if (off_in_sec + rlen > 2048) {
		buf.resize(buf.size() + (2048 - off_in_sec), 0);
	}
	size_t pos = buf.size();
	buf.resize(pos + rlen, 0);
	uint8_t *r = buf.data() + pos;
	r[0] = rlen;
	r[1] = 0; // ext attr len
	put_both32(r + 2, lba);
	put_both32(r + 10, size);
	// Recording date/time: 1996-01-01 00:00:00 UTC
	r[18] = 96; r[19] = 1; r[20] = 1; r[21] = 0; r[22] = 0; r[23] = 0; r[24] = 0;
	r[25] = is_dir ? 0x02 : 0x00;
	r[26] = 0; r[27] = 0;
	put_both16(r + 28, 1); // volume sequence number
	r[32] = ilen;
	memcpy(r + 33, ident.data(), ilen);
}

bool build_iso9660_from_dir(const char *src_dir,
                            const char *out_iso_path,
                            const char *volume_label,
                            std::string *err_out)
{
	HostTreeItem root;
	root.host_path = src_dir;
	root.name = "";
	root.is_dir = true;
	root.size = 0;
	uint64_t total_bytes = 0;
	if (!scan_host_tree(src_dir, root, total_bytes)) {
		if (err_out) *err_out = std::string("Cannot scan CD dir: ") + src_dir;
		return false;
	}

	struct IsoDir {
		const HostTreeItem *src;
		int parent_idx; // 1-based in ISO path table
		std::string iso_name;
		uint32_t lba;
		uint32_t size;
		std::vector<int> child_dirs;  // indices into all_dirs
		std::vector<int> child_files; // indices into all_files
	};
	struct IsoFile {
		std::string host_path;
		std::string iso_name;
		uint32_t lba;
		uint32_t size;
	};

	std::vector<IsoDir> all_dirs;
	std::vector<IsoFile> all_files;

	// BFS flatten so Path Table order is strictly ISO9660 compliant
	IsoDir r0;
	r0.src = &root;
	r0.parent_idx = 1;
	r0.iso_name = std::string(1, '\0');
	r0.lba = 0; r0.size = 0;
	all_dirs.push_back(r0);

	for (size_t di = 0; di < all_dirs.size(); di++) {
		const HostTreeItem *src = all_dirs[di].src;
		for (size_t ci = 0; ci < src->children.size(); ci++) {
			const HostTreeItem &ch = src->children[ci];
			if (ch.is_dir) {
				IsoDir nd;
				nd.src = &ch;
				nd.parent_idx = (int)(di + 1);
				nd.iso_name = iso_clean_name(ch.name, true);
				nd.lba = 0; nd.size = 0;
				int idx = (int)all_dirs.size();
				all_dirs.push_back(nd);
				all_dirs[di].child_dirs.push_back(idx);
			} else {
				IsoFile nf;
				nf.host_path = ch.host_path;
				nf.iso_name = iso_clean_name(ch.name, false);
				nf.lba = 0;
				nf.size = ch.size;
				int idx = (int)all_files.size();
				all_files.push_back(nf);
				all_dirs[di].child_files.push_back(idx);
			}
		}
	}

	// Build placeholder path tables to compute their exact byte/sector sizes
	auto build_path_table = [&](bool big_endian) -> std::vector<uint8_t> {
		std::vector<uint8_t> pt;
		for (size_t i = 0; i < all_dirs.size(); i++) {
			const IsoDir &d = all_dirs[i];
			uint8_t ilen = (uint8_t)d.iso_name.size();
			size_t pos = pt.size();
			pt.resize(pos + 8 + ilen + (ilen & 1), 0);
			pt[pos + 0] = ilen;
			pt[pos + 1] = 0;
			if (big_endian) {
				put_be32(pt.data() + pos + 2, d.lba);
				put_be16(pt.data() + pos + 6, (uint16_t)d.parent_idx);
			} else {
				put_le32(pt.data() + pos + 2, d.lba);
				put_le16(pt.data() + pos + 6, (uint16_t)d.parent_idx);
			}
			memcpy(pt.data() + pos + 8, d.iso_name.data(), ilen);
		}
		return pt;
	};

	std::vector<uint8_t> pt_tmp = build_path_table(false);
	uint32_t pt_bytes = (uint32_t)pt_tmp.size();
	uint32_t pt_secs  = (pt_bytes + 2047) / 2048;
	if (pt_secs == 0) pt_secs = 1;

	uint32_t l_pt_lba = 18;
	uint32_t m_pt_lba = l_pt_lba + pt_secs;
	uint32_t cur_lba  = m_pt_lba + pt_secs;

	// Pass 1: measure directory extent sizes (sector count) and assign directory LBAs
	for (size_t di = 0; di < all_dirs.size(); di++) {
		std::vector<uint8_t> tmp;
		iso_append_dir_rec(tmp, std::string(1, '\0'), 0, 2048, true);
		iso_append_dir_rec(tmp, std::string(1, '\1'), 0, 2048, true);
		for (int cdi : all_dirs[di].child_dirs)
			iso_append_dir_rec(tmp, all_dirs[cdi].iso_name, 0, 2048, true);
		for (int cfi : all_dirs[di].child_files)
			iso_append_dir_rec(tmp, all_files[cfi].iso_name, 0, all_files[cfi].size, false);
		uint32_t secs = (uint32_t)((tmp.size() + 2047) / 2048);
		if (secs == 0) secs = 1;
		all_dirs[di].lba = cur_lba;
		all_dirs[di].size = secs * 2048;
		cur_lba += secs;
	}

	// Pass 2: assign file LBAs
	for (size_t fi = 0; fi < all_files.size(); fi++) {
		all_files[fi].lba = cur_lba;
		uint32_t secs = (all_files[fi].size + 2047) / 2048;
		if (secs == 0 && all_files[fi].size > 0) secs = 1;
		cur_lba += secs;
	}
	uint32_t total_lbas = cur_lba;

	// Build final Path Tables with real directory LBAs
	std::vector<uint8_t> l_pt = build_path_table(false);
	l_pt.resize(pt_secs * 2048, 0);
	std::vector<uint8_t> m_pt = build_path_table(true);
	m_pt.resize(pt_secs * 2048, 0);

	FILE *out = fopen(out_iso_path, "wb");
	if (!out) {
		if (err_out) *err_out = std::string("Cannot write ISO: ") + out_iso_path;
		return false;
	}

	// LBA 0..15: 16 zero system sectors
	uint8_t zsec[2048];
	memset(zsec, 0, sizeof(zsec));
	for (int i = 0; i < 16; i++) fwrite(zsec, 1, 2048, out);

	// LBA 16: Primary Volume Descriptor
	uint8_t pvd[2048];
	memset(pvd, 0, sizeof(pvd));
	pvd[0] = 1;
	memcpy(pvd + 1, "CD001", 5);
	pvd[6] = 1;
	memset(pvd + 8, ' ', 32);
	memcpy(pvd + 8, "MISTER EXODOS", 13);
	memset(pvd + 40, ' ', 32);
	if (volume_label && volume_label[0]) {
		for (int i = 0; i < 32 && volume_label[i]; i++)
			pvd[40 + i] = (uint8_t)toupper((unsigned char)volume_label[i]);
	} else {
		memcpy(pvd + 40, "EXOCD", 5);
	}
	put_both32(pvd + 80, total_lbas);
	put_both16(pvd + 120, 1);    // volume set size
	put_both16(pvd + 124, 1);    // volume sequence number
	put_both16(pvd + 128, 2048); // logical block size
	put_both32(pvd + 132, pt_bytes);
	put_le32(pvd + 140, l_pt_lba);
	put_be32(pvd + 148, m_pt_lba);

	// Root directory record at PVD+156 (34 bytes)
	std::vector<uint8_t> root_rec;
	iso_append_dir_rec(root_rec, std::string(1, '\0'), all_dirs[0].lba, all_dirs[0].size, true);
	memcpy(pvd + 156, root_rec.data(), 34);

	memset(pvd + 190, ' ', 128 * 4);
	memcpy(pvd + 813, "1996010100000000", 16);
	memcpy(pvd + 830, "1996010100000000", 16);
	memcpy(pvd + 847, "0000000000000000", 16);
	memcpy(pvd + 864, "0000000000000000", 16);
	pvd[881] = 1;
	fwrite(pvd, 1, 2048, out);

	// LBA 17: Volume Descriptor Set Terminator
	uint8_t term[2048];
	memset(term, 0, sizeof(term));
	term[0] = 0xFF;
	memcpy(term + 1, "CD001", 5);
	term[6] = 1;
	fwrite(term, 1, 2048, out);

	// LBA 18..: Path tables
	fwrite(l_pt.data(), 1, l_pt.size(), out);
	fwrite(m_pt.data(), 1, m_pt.size(), out);

	// Directory extents
	for (size_t di = 0; di < all_dirs.size(); di++) {
		const IsoDir &d = all_dirs[di];
		const IsoDir &pd = all_dirs[d.parent_idx - 1];
		std::vector<uint8_t> dbuf;
		iso_append_dir_rec(dbuf, std::string(1, '\0'), d.lba, d.size, true);
		iso_append_dir_rec(dbuf, std::string(1, '\1'), pd.lba, pd.size, true);
		for (int cdi : d.child_dirs)
			iso_append_dir_rec(dbuf, all_dirs[cdi].iso_name, all_dirs[cdi].lba, all_dirs[cdi].size, true);
		for (int cfi : d.child_files)
			iso_append_dir_rec(dbuf, all_files[cfi].iso_name, all_files[cfi].lba, all_files[cfi].size, false);
		dbuf.resize(d.size, 0);
		fwrite(dbuf.data(), 1, dbuf.size(), out);
	}

	// File extents (streamed in 64 KB chunks)
	std::vector<uint8_t> io_buf(65536);
	for (size_t fi = 0; fi < all_files.size(); fi++) {
		uint32_t rem = all_files[fi].size;
		if (rem == 0) continue;
		FILE *in = fopen(all_files[fi].host_path.c_str(), "rb");
		uint32_t written = 0;
		if (in) {
			while (rem > 0) {
				size_t take = (rem > io_buf.size()) ? io_buf.size() : rem;
				size_t got = fread(io_buf.data(), 1, take, in);
				if (got == 0) break;
				fwrite(io_buf.data(), 1, got, out);
				written += (uint32_t)got;
				rem -= (uint32_t)got;
			}
			fclose(in);
		}
		// Pad remainder + align to 2048 bytes
		uint32_t target = ((all_files[fi].size + 2047) / 2048) * 2048;
		while (written < target) {
			size_t pad = std::min((size_t)(target - written), sizeof(zsec));
			fwrite(zsec, 1, pad, out);
			written += (uint32_t)pad;
		}
	}

	fflush(out);
	bool ok = !ferror(out);
	fclose(out);
	return ok;
}
