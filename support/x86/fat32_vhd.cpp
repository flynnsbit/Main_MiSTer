#include "fat32_vhd.h"

#include <string.h>
#include <ctype.h>
#include <time.h>
#include <algorithm>

#ifndef _WIN32
#include <sys/stat.h>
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
	: fp_(NULL), finalized_(false), raw_size_(0), part_lba_(2048), part_sectors_(0),
	  reserved_sectors_(32), num_fats_(2), spc_(8), cluster_bytes_(4096),
	  fat_sectors_(0), total_clusters_(0), data_start_lba_(0), next_free_cluster_(3),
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

static const size_t VHD_WR_BUF_CAP = 1024 * 1024; // 1 MiB sequential write buffer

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
	for (uint32_t c = 3; c < total_clusters_ + 2; c++) {
		if (fat_[c] == 0) {
			fat_[c] = 0x0FFFFFFF;
			next_free_cluster_ = c + 1;
			return c;
		}
	}
	err_ = "FAT32 VHD out of free clusters";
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
	node.parent_cluster = (parent->first_cluster == 2) ? 0 : parent->first_cluster;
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
	uint64_t part_off = (uint64_t)part_lba_ * 512ULL;
	if (!write_at(part_off + 1 * 512ULL, fsi, 512)) return false;
	if (!write_at(part_off + 7 * 512ULL, fsi, 512)) return false;

	// 4. Write FAT1 and FAT2
	size_t fat_bytes = (size_t)fat_sectors_ * 512;
	std::vector<uint8_t> fat_raw(fat_bytes, 0);
	for (size_t c = 0; c < fat_.size() && (c * 4 + 4) <= fat_bytes; c++) {
		put_le32(fat_raw.data() + c * 4, fat_[c]);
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
