#include "x86_exodos.h"
#include "fat32_vhd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"
#include "exo_fast_io.h"

// -----------------------------------------------------------------------------
// String & filesystem helpers
// -----------------------------------------------------------------------------

static std::string d_lower(const std::string &s)
{
	std::string r = s;
	for (size_t i = 0; i < r.size(); i++) r[i] = (char)tolower((unsigned char)r[i]);
	return r;
}

static std::string d_upper(const std::string &s)
{
	std::string r = s;
	for (size_t i = 0; i < r.size(); i++) r[i] = (char)toupper((unsigned char)r[i]);
	return r;
}

static std::string d_trim(const std::string &s)
{
	size_t a = 0;
	while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
	size_t b = s.size();
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
	return s.substr(a, b - a);
}

static bool d_ends_with_ci(const std::string &s, const char *suffix)
{
	size_t sl = strlen(suffix);
	if (s.size() < sl) return false;
	return strcasecmp(s.c_str() + s.size() - sl, suffix) == 0;
}

static bool d_starts_with_ci(const std::string &s, const char *prefix)
{
	size_t pl = strlen(prefix);
	if (s.size() < pl) return false;
	return strncasecmp(s.c_str(), prefix, pl) == 0;
}

static std::string d_basename(const std::string &p)
{
	size_t s = p.find_last_of("/\\");
	return (s == std::string::npos) ? p : p.substr(s + 1);
}

static std::string d_dirname(const std::string &p)
{
	size_t s = p.find_last_of("/\\");
	return (s == std::string::npos) ? "." : p.substr(0, s);
}

static bool d_mkdir_p(const std::string &path)
{
	if (path.empty()) return false;
	std::string cur;
	for (size_t i = 0; i < path.size(); i++) {
		cur.push_back(path[i]);
		if (path[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0755);
	}
	if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) {
		struct stat st;
		if (stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
	}
	return true;
}

static bool d_file_exists(const std::string &p, uint64_t *size_out = NULL, int64_t *mtime_out = NULL)
{
	struct stat st;
	if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
	if (size_out) *size_out = (uint64_t)st.st_size;
	if (mtime_out) *mtime_out = (int64_t)st.st_mtime;
	return true;
}

static bool d_dir_exists(const std::string &p)
{
	struct stat st;
	return (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
}

static bool d_rm_rf(const std::string &dir)
{
	DIR *d = opendir(dir.c_str());
	if (!d) return false;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		std::string child = dir + "/" + de->d_name;
		struct stat st;
		if (lstat(child.c_str(), &st) == 0) {
			if (S_ISDIR(st.st_mode)) d_rm_rf(child);
			else unlink(child.c_str());
		}
	}
	closedir(d);
	return rmdir(dir.c_str()) == 0;
}

static uint64_t d_dir_size(const std::string &dir)
{
	uint64_t total = 0;
	DIR *d = opendir(dir.c_str());
	if (!d) return 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		std::string child = dir + "/" + de->d_name;
		struct stat st;
		if (lstat(child.c_str(), &st) == 0) {
			if (S_ISDIR(st.st_mode)) total += d_dir_size(child);
			else total += (uint64_t)st.st_size;
		}
	}
	closedir(d);
	return total;
}

static std::string d_find_child_ci(const std::string &dir, const std::string &target)
{
	DIR *d = opendir(dir.c_str());
	if (!d) return "";
	struct dirent *de;
	std::string res;
	while ((de = readdir(d)) != NULL) {
		if (strcasecmp(de->d_name, target.c_str()) == 0) {
			res = dir + "/" + de->d_name;
			break;
		}
	}
	closedir(d);
	return res;
}

static std::vector<std::string> d_split_args_quoted(const std::string &line)
{
	std::vector<std::string> out;
	std::string cur;
	bool in_q = false;
	for (size_t i = 0; i < line.size(); i++) {
		char c = line[i];
		if (c == '"') {
			in_q = !in_q;
		} else if (!in_q && (c == ' ' || c == '\t')) {
			if (!cur.empty()) { out.push_back(cur); cur.clear(); }
		} else {
			cur.push_back(c);
		}
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}

static bool d_extract_entry_vec(mz_zip_archive *zip, mz_uint idx, std::vector<uint8_t> &out)
{
	size_t sz = 0;
	void *ptr = mz_zip_reader_extract_to_heap(zip, idx, &sz, 0);
	if (!ptr) return false;
	out.assign((const uint8_t *)ptr, (const uint8_t *)ptr + sz);
	mz_free(ptr);
	return true;
}

// -----------------------------------------------------------------------------
// Auto-detection: eXoDOS vs eXoWin3x
// -----------------------------------------------------------------------------

static std::string find_conf_in_roots(const std::string &zip_path,
                                      const std::string &short_name,
                                      const char *conf_search_dir,
                                      const char *sub_dir_name) // "!dos" or "!win3x"
{
	std::vector<std::string> roots;
	std::string zdir = d_dirname(zip_path);
	roots.push_back(zdir);
	roots.push_back(d_dirname(zdir));
	if (conf_search_dir && conf_search_dir[0]) {
		roots.push_back(conf_search_dir);
		roots.push_back(std::string(conf_search_dir) + "/eXoDOS");
		roots.push_back(std::string(conf_search_dir) + "/eXoWin3x");
	}
	for (size_t i = 0; i < roots.size(); i++) {
		std::string sub = d_find_child_ci(roots[i], sub_dir_name);
		if (sub.empty()) continue;
		std::string gdir = d_find_child_ci(sub, short_name);
		if (gdir.empty()) continue;
		std::string conf = d_find_child_ci(gdir, "dosbox.conf");
		if (!conf.empty() && d_file_exists(conf)) return conf;
	}
	return "";
}

static std::string detect_zip_short_name(mz_zip_archive *zip, const char *zip_path, bool *has_common_out)
{
	mz_uint num_files = mz_zip_reader_get_num_files(zip);
	std::string short_name;
	bool has_common = true;
	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(zip, i, &st)) continue;
		std::string fn = st.m_filename;
		for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';
		size_t sl = fn.find('/');
		if (sl == std::string::npos || sl == 0) { has_common = false; break; }
		std::string top = fn.substr(0, sl);
		if (short_name.empty()) short_name = top;
		else if (strcasecmp(short_name.c_str(), top.c_str()) != 0) { has_common = false; break; }
	}
	if (!has_common || short_name.empty()) {
		std::string b = d_basename(zip_path);
		size_t dot = b.rfind('.');
		if (dot != std::string::npos) b = b.substr(0, dot);
		short_name.clear();
		for (size_t i = 0; i < b.size() && short_name.size() < 24; i++) {
			if (isalnum((unsigned char)b[i])) short_name.push_back(b[i]);
		}
		if (short_name.empty()) short_name = "EXOGAME";
	}
	if (has_common_out) *has_common_out = has_common;
	return short_name;
}

exo_zip_kind_t exo_detect_zip_kind(const char *zip_path, const char *conf_search_dir)
{
	if (!zip_path || !zip_path[0]) return EXO_KIND_UNKNOWN;
	mz_zip_archive z;
	memset(&z, 0, sizeof(z));
	if (!mz_zip_reader_init_file(&z, zip_path, 0)) return EXO_KIND_UNKNOWN;

	bool has_common = false;
	std::string short_name = detect_zip_short_name(&z, zip_path, &has_common);

	// 1. Explicit !dos vs !win3x companion config wins
	if (!find_conf_in_roots(zip_path, short_name, conf_search_dir, "!dos").empty()) {
		mz_zip_reader_end(&z);
		return EXO_KIND_DOS;
	}
	if (!find_conf_in_roots(zip_path, short_name, conf_search_dir, "!win3x").empty()) {
		mz_zip_reader_end(&z);
		return EXO_KIND_WIN3X;
	}

	// 2. Inspect zip contents for WINDOWS/SYSTEM.INI (eXoWin3x signature)
	mz_uint n = mz_zip_reader_get_num_files(&z);
	for (mz_uint i = 0; i < n; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&z, i, &st)) continue;
		std::string fn = d_lower(st.m_filename);
		for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';
		if (fn == "windows/system.ini" || d_ends_with_ci(fn, "/windows/system.ini")) {
			mz_zip_reader_end(&z);
			return EXO_KIND_WIN3X;
		}
	}
	mz_zip_reader_end(&z);
	return EXO_KIND_DOS;
}

// -----------------------------------------------------------------------------
// eXoDOS dosbox.conf full parser
// -----------------------------------------------------------------------------

struct ExoDosPlan {
	bool found_conf;
	std::string machine;
	int memsize_mb;
	std::string cycles;
	std::string sbtype;
	int sb_irq;
	int sb_dma;
	int sb_hdma;
	bool gus_explicit;
	bool gus_enabled;
	std::string mididevice;
	bool ems_enabled;
	bool xms_enabled;
	bool umb_enabled;
	std::string dos_ver;

	// Root stripping derived from `mount c <path>`:
	//   "mount c .\eXoDOS\DOOM"       -> strip_prefix = "DOOM/"
	//   "mount c .\eXoDOS\"           -> strip_prefix = "" (keep <ShortDir>/)
	//   "mount c .\eXoDOS\dott\DOTT\" -> strip_prefix = "dott/DOTT/"
	bool mount_c_keep_shortdir;
	std::string mount_c_extra_sub; // e.g. "DOTT" for dott/DOTT/

	bool boot_hdd_mode;
	std::string boot_hdd_img;
	bool boot_floppy_mode;
	std::vector<std::string> boot_floppy_refs;

	std::vector<std::string> cd_refs;
	std::vector<std::string> floppy_refs;
	std::string mount_a_subdir;   // zip-relative subdir for `mount a <dir> -t floppy`
	std::string mount_b_subdir;   // zip-relative subdir for `mount b <dir>` -> SUBST B:
	std::vector<std::pair<char, std::string>> mount_subst_drives; // extra `mount <d> <dir>` -> SUBST
	std::string mount_d_subdir;   // zip-relative subdir for `mount d <dir> -t cdrom`
	std::string mount_d_label;    // -label for `mount d -t cdrom`
	char cd_drive_letter;         // default 'D', or letter from `imgmount/mount <drv> ... -t cdrom`
	std::vector<std::string> autoexec;

	ExoDosPlan()
		: found_conf(false), machine("svga_s3"), memsize_mb(16), cycles("auto"),
		  sbtype("sb16"), sb_irq(7), sb_dma(1), sb_hdma(5),
		  gus_explicit(false), gus_enabled(false), mididevice("auto"),
		  ems_enabled(true), xms_enabled(true), umb_enabled(true),
		  mount_c_keep_shortdir(false), boot_hdd_mode(false), boot_floppy_mode(false),
		  cd_drive_letter('D')
	{}
};

static std::string extract_zip_rel_from_dosbox_path(const std::string &raw, const std::string &short_name)
{
	std::string s = raw;
	for (size_t i = 0; i < s.size(); i++) if (s[i] == '\\') s[i] = '/';
	while (!s.empty() && s.back() == '/') s.pop_back();
	std::string low = d_lower(s);
	// Match ".../exodos/<short_name>/<rel>" or ".../<short_name>/<rel>"
	std::string needle = "/" + d_lower(short_name) + "/";
	size_t pos = low.find(needle);
	if (pos != std::string::npos) {
		return s.substr(pos + needle.size());
	}
	// Match "<short_name>/<rel>"
	std::string pfx = d_lower(short_name) + "/";
	if (d_starts_with_ci(s, pfx.c_str())) {
		return s.substr(pfx.size());
	}
	return "";
}

static void parse_exodos_conf(const std::string &conf_path, const std::string &short_name, ExoDosPlan &plan)
{
	std::ifstream in(conf_path.c_str());
	if (!in.is_open()) return;
	plan.found_conf = true;

	std::string section;
	std::string line;
	while (std::getline(in, line)) {
		std::string s = d_trim(line);
		if (s.empty() || s[0] == '#') continue;
		if (s.front() == '[' && s.back() == ']') {
			section = d_lower(s.substr(1, s.size() - 2));
			continue;
		}
		if (section != "autoexec") {
			size_t eq = s.find('=');
			if (eq == std::string::npos) continue;
			std::string k = d_lower(d_trim(s.substr(0, eq)));
			std::string v = d_trim(s.substr(eq + 1));
			std::string vl = d_lower(v);
			if (section == "dosbox") {
				if (k == "machine") plan.machine = vl;
				else if (k == "memsize") plan.memsize_mb = atoi(v.c_str());
			} else if (section == "cpu") {
				if (k == "cycles") plan.cycles = vl;
			} else if (section == "sblaster") {
				if (k == "sbtype") plan.sbtype = vl;
				else if (k == "irq") plan.sb_irq = atoi(v.c_str());
				else if (k == "dma") plan.sb_dma = atoi(v.c_str());
				else if (k == "hdma") plan.sb_hdma = atoi(v.c_str());
			} else if (section == "gus") {
				if (k == "gus") {
					plan.gus_explicit = true;
					plan.gus_enabled = (vl == "true" || vl == "1" || vl == "on");
				}
			} else if (section == "midi") {
				if (k == "mididevice") plan.mididevice = vl;
			} else if (section == "dos") {
				if (k == "ems") plan.ems_enabled = (vl != "false" && vl != "0" && vl != "off");
				else if (k == "xms") plan.xms_enabled = (vl != "false" && vl != "0" && vl != "off");
				else if (k == "umb") plan.umb_enabled = (vl != "false" && vl != "0" && vl != "off");
				else if (k == "ver") plan.dos_ver = v;
			}
			continue;
		}

		// [autoexec] section
		std::string raw_cmd = s;
		std::string cmd = s;
		bool silent = false;
		if (!cmd.empty() && cmd[0] == '@') { silent = true; cmd = d_trim(cmd.substr(1)); }
		if (cmd.empty()) continue;

		std::vector<std::string> args = d_split_args_quoted(cmd);
		if (args.empty()) continue;
		std::string kw = d_lower(args[0]);

		// Skip host-path cd .. commands that precede `mount c .\eXoDOS\...`
		if (kw == "cd" && args.size() == 2 && args[1] == ".." && plan.autoexec.empty()) {
			continue;
		}
		if (kw == "mount" && args.size() >= 3) {
			std::string drv = d_lower(args[1]);
			std::string mtype = "dir";
			std::string mlabel;
			for (size_t i = 3; i < args.size(); i++) {
				std::string fl = d_lower(args[i]);
				if (fl == "-t" && i + 1 < args.size()) mtype = d_lower(args[++i]);
				else if (fl == "-label" && i + 1 < args.size()) mlabel = args[++i];
			}
			if (drv == "c" && mtype == "dir") {
				std::string p = args[2];
				for (size_t i = 0; i < p.size(); i++) if (p[i] == '\\') p[i] = '/';
				while (!p.empty() && p.back() == '/') p.pop_back();
				std::string pl = d_lower(p);
				if (d_ends_with_ci(pl, "/exodos") || pl == "exodos" || pl == ".") {
					// e.g. `mount c .\eXoDOS\` -> keep <ShortName>/ under C:\!
					plan.mount_c_keep_shortdir = true;
				} else {
					std::string sub = extract_zip_rel_from_dosbox_path(p, short_name);
					if (!sub.empty()) {
						// e.g. `mount c .\eXoDOS\dott\DOTT\` -> strip dott/DOTT/!
						plan.mount_c_extra_sub = sub;
					}
				}
				continue;
			}
			if (drv == "a" && (mtype == "floppy" || mtype == "dir")) {
				std::string sub = extract_zip_rel_from_dosbox_path(args[2], short_name);
				plan.mount_a_subdir = sub.empty() ? "." : sub;
				continue;
			}
			if (mtype == "cdrom" && drv.size() == 1 && isalpha((unsigned char)drv[0])) {
				plan.cd_drive_letter = (char)toupper((unsigned char)drv[0]);
				std::string sub = extract_zip_rel_from_dosbox_path(args[2], short_name);
				plan.mount_d_subdir = sub.empty() ? "." : sub;
				plan.mount_d_label = mlabel.empty() ? d_upper(short_name) : mlabel;
				continue;
			}
			if ((mtype == "dir" || mtype == "floppy") && drv.size() == 1 && isalpha((unsigned char)drv[0]) && drv != "c" && drv != "a") {
				char dl = (char)toupper((unsigned char)drv[0]);
				std::string sub = extract_zip_rel_from_dosbox_path(args[2], short_name);
				std::string rel = sub.empty() ? "." : sub;
				if (dl == 'B') plan.mount_b_subdir = rel;
				else plan.mount_subst_drives.push_back(std::make_pair(dl, rel));
				continue;
			}
			continue;
		}

		if (kw == "imgmount" && args.size() >= 3) {
			std::string drv = d_lower(args[1]);
			std::string imtype, imfs, imide;
			std::vector<std::string> files;
			for (size_t i = 2; i < args.size(); i++) {
				if (!args[i].empty() && args[i][0] == '-') {
					std::string fl = d_lower(args[i]);
					if (fl == "-t" && i + 1 < args.size()) { imtype = d_lower(args[++i]); }
					else if (fl == "-fs" && i + 1 < args.size()) { imfs = d_lower(args[++i]); }
					else if (fl == "-ide" && i + 1 < args.size()) { imide = d_lower(args[++i]); }
					else if (fl == "-size" && i + 1 < args.size()) { i++; }
					continue;
				}
				files.push_back(args[i]);
			}
			bool is_cd_type = (imtype == "cdrom" || imtype == "iso" || imfs == "iso" || imide == "2m");
			if ((drv == "c" || drv == "2") && !is_cd_type) {
				if (!files.empty()) {
					plan.boot_hdd_mode = true;
					plan.boot_hdd_img = d_basename(files[0]);
				}
			} else if (drv == "d" || is_cd_type) {
				// Preserve the primary (first) CD drive letter when a game mounts a secondary bonus/demo CD (e.g. stunity D:+E:)
				if (plan.cd_refs.empty() && drv.size() == 1 && isalpha((unsigned char)drv[0])) {
					plan.cd_drive_letter = (char)toupper((unsigned char)drv[0]);
				}
				for (size_t i = 0; i < files.size(); i++) plan.cd_refs.push_back(d_basename(files[i]));
			} else if (drv == "a" || drv == "0") {
				for (size_t i = 0; i < files.size(); i++) plan.floppy_refs.push_back(d_basename(files[i]));
			}
			continue;
		}

		if (kw == "boot") {
			std::string boot_drv = "a";
			for (size_t i = 1; i < args.size(); i++) {
				if (d_lower(args[i]) == "-l" && i + 1 < args.size()) {
					boot_drv = d_lower(args[++i]);
				} else if (!args[i].empty() && args[i][0] != '-') {
					plan.boot_floppy_refs.push_back(d_basename(args[i]));
				}
			}
			if (boot_drv == "c") {
				plan.boot_hdd_mode = true;
			} else {
				plan.boot_floppy_mode = true;
			}
			continue;
		}

		// Skip trailing exit / echo off (we emit our own clean @ECHO OFF)
		if (kw == "exit") continue;
		if (kw == "echo" && args.size() == 2 && d_lower(args[1]) == "off") continue;
		if (kw == "c:" && plan.autoexec.empty()) continue;

		// Hardware adaptation for dosbox.conf machine=tandy on VGA/S3 hardware:
		// Maniac Mansion Enhanced (`@maniac p`) and Zak McKracken Enhanced (`@zak prefs`)
		// explicitly pass Tandy/PCjr Mode 09h (`p`), which standard VGA BIOSes ignore;
		// switch the dosbox.conf flag to EGA (`e`) while keeping the ZIP untouched.
		if (plan.machine == "tandy" && kw == "maniac" && args.size() == 2 && d_lower(args[1]) == "p") {
			cmd = "maniac e";
			raw_cmd = silent ? "@maniac e" : "maniac e";
		} else if (plan.machine == "tandy" && kw == "zak" && args.size() >= 2 &&
		           d_lower(args[1]).find('p') != std::string::npos) {
			cmd = "zak e";
			raw_cmd = silent ? "@zak e" : "zak e";
		}

		// Normalize DOSBox forward slashes in `cd` / `chdir` (e.g. Sleepwal: `@cd ocean.cd/sleep`)
		if ((kw == "cd" || kw == "chdir") && cmd.find('/') != std::string::npos) {
			for (size_t k = 0; k < cmd.size(); k++) if (cmd[k] == '/') cmd[k] = '\\';
			raw_cmd = silent ? ("@" + cmd) : cmd;
		}
		// Preserve %PATH% when dosbox.conf overwrites `path=c:\;z:\` (e.g. Discworld I)
		if (kw == "path" || d_starts_with_ci(cmd, "path=")) {
			if (d_lower(cmd).find("%path%") == std::string::npos) {
				cmd += ";%PATH%";
				raw_cmd = silent ? ("@" + cmd) : cmd;
			}
		}

		// Preserve all other real DOS / DOSBox commands verbatim (call run, cd, loadfix, mixer, config, ver, echo, etc.)
		plan.autoexec.push_back(silent ? ("@" + cmd) : raw_cmd);
	}

	// Derive SB16 vs SBPro HDMA default if sbtype is 8-bit
	if (plan.sbtype == "sbpro1" || plan.sbtype == "sbpro2" || plan.sbtype == "sb1" || plan.sbtype == "sb2") {
		plan.sb_hdma = 0;
	}
}

// -----------------------------------------------------------------------------
// .cue FILE "..." normalizer & Mac hybrid ISO9660 FLAGS&4 detector
// -----------------------------------------------------------------------------

static void d_normalize_cue(const std::string &cue_path, const std::string &cd_dir)
{
	std::ifstream in(cue_path.c_str());
	if (!in.is_open()) return;
	std::vector<std::string> lines;
	std::string line;
	bool changed = false;

	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string tr = d_trim(line);
		if (d_starts_with_ci(tr, "FILE ")) {
			size_t q1 = line.find('"');
			size_t q2 = (q1 != std::string::npos) ? line.find('"', q1 + 1) : std::string::npos;
			if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
				std::string ref = d_basename(line.substr(q1 + 1, q2 - q1 - 1));
				std::string match = d_find_child_ci(cd_dir, ref);
				if (!match.empty()) {
					std::string actual = d_basename(match);
					if (actual != line.substr(q1 + 1, q2 - q1 - 1)) {
						line = line.substr(0, q1 + 1) + actual + line.substr(q2);
						changed = true;
					}
				}
			}
		}
		lines.push_back(line);
	}
	in.close();

	if (changed) {
		std::ofstream out(cue_path.c_str(), std::ios::binary | std::ios::trunc);
		for (size_t i = 0; i < lines.size(); i++) out << lines[i] << "\r\n";
	}
}

// If a standalone .img/.bin/.iso CD image is actually a raw 2352-byte/sector Mode-1 or Mode-2
// image (CD001 at 16*2352+17 or 16*2352+25) without a .cue sheet, synthesize a 3-line .cue
// wrapper so both MiSTer ide.cpp and QEMU mount it cleanly as 2352-byte sectors!
static std::string d_wrap_raw2352_cue(const std::string &img_path, const std::string &cd_dir)
{
	if (d_ends_with_ci(img_path, ".cue") || d_ends_with_ci(img_path, ".ccd")) return img_path;
	FILE *f = fopen(img_path.c_str(), "rb");
	if (!f) return img_path;
	uint8_t buf[6];
	const char *mode = NULL;
	// Check standard 2048-byte ISO first (16*2048 + 1 = 0x8001)
	if (fseeko(f, 0x8000, SEEK_SET) == 0 && fread(buf, 1, 6, f) == 6 && buf[0] == 1 && memcmp(buf + 1, "CD001", 5) == 0) {
		fclose(f);
		return img_path;
	}
	// Check raw 2352-byte Mode 1 (16*2352 + 16 = 0x9310)
	if (fseeko(f, 0x9310, SEEK_SET) == 0 && fread(buf, 1, 6, f) == 6 && buf[0] == 1 && memcmp(buf + 1, "CD001", 5) == 0) {
		mode = "MODE1/2352";
	} else if (fseeko(f, 0x9318, SEEK_SET) == 0 && fread(buf, 1, 6, f) == 6 && buf[0] == 1 && memcmp(buf + 1, "CD001", 5) == 0) {
		mode = "MODE2/2352";
	}
	fclose(f);
	if (!mode) return img_path;

	std::string base = d_basename(img_path);
	std::string stem = base;
	size_t dot = stem.rfind('.');
	if (dot != std::string::npos) stem = stem.substr(0, dot);
	std::string cue_path = cd_dir + "/" + stem + ".cue";
	if (!d_file_exists(cue_path)) {
		std::ofstream out(cue_path.c_str(), std::ios::binary | std::ios::trunc);
		if (!out.is_open()) return img_path;
		out << "FILE \"" << base << "\" BINARY\r\n"
		    << "  TRACK 01 " << mode << "\r\n"
		    << "    INDEX 01 00:00:00\r\n";
	}
	return cue_path;
}

static bool d_iso_has_mac_collision(const std::string &cd_path)
{
	std::string img_path = cd_path;
	if (d_ends_with_ci(cd_path, ".cue")) {
		std::ifstream in(cd_path.c_str());
		std::string ln;
		while (std::getline(in, ln)) {
			std::string tr = d_trim(ln);
			if (d_starts_with_ci(tr, "FILE ")) {
				size_t q1 = tr.find('"');
				size_t q2 = (q1 != std::string::npos) ? tr.find('"', q1 + 1) : std::string::npos;
				if (q1 != std::string::npos && q2 != std::string::npos) {
					std::string cand = d_dirname(cd_path) + "/" + d_basename(tr.substr(q1 + 1, q2 - q1 - 1));
					if (d_file_exists(cand)) { img_path = cand; break; }
				}
			}
		}
	}
	FILE *f = fopen(img_path.c_str(), "rb");
	if (!f) return false;
	struct Layout { uint32_t ss; uint32_t off; };
	static const Layout layouts[3] = { {2048, 0}, {2352, 16}, {2352, 24} };
	uint8_t pvd[2048];
	int found = -1;
	for (int i = 0; i < 3; i++) {
		if (fseeko(f, (off_t)(16ULL * layouts[i].ss + layouts[i].off), SEEK_SET) == 0 &&
		    fread(pvd, 1, 2048, f) == 2048 && pvd[0] == 1 && memcmp(pvd + 1, "CD001", 5) == 0) {
			found = i;
			break;
		}
	}
	if (found < 0) { fclose(f); return false; }
	uint32_t root_lba  = pvd[158] | (pvd[159] << 8) | (pvd[160] << 16) | (pvd[161] << 24);
	uint32_t root_size = pvd[166] | (pvd[167] << 8) | (pvd[168] << 16) | (pvd[169] << 24);
	uint32_t secs = (root_size + 2047) / 2048;
	if (secs > 16) secs = 16;
	std::set<std::string> assoc, normal;
	uint8_t sec[2048];
	for (uint32_t s = 0; s < secs; s++) {
		if (fseeko(f, (off_t)((uint64_t)(root_lba + s) * layouts[found].ss + layouts[found].off), SEEK_SET) != 0) break;
		if (fread(sec, 1, 2048, f) != 2048) break;
		size_t pos = 0;
		while (pos < 2048 && sec[pos] != 0) {
			uint8_t rlen = sec[pos];
			if (pos + rlen > 2048) break;
			uint8_t flags = sec[pos + 25];
			uint8_t ilen = sec[pos + 32];
			if (pos + 33 + ilen <= 2048 && ilen > 0 && !(ilen == 1 && (sec[pos + 33] == 0 || sec[pos + 33] == 1))) {
				std::string id((const char *)(sec + pos + 33), ilen);
				size_t sc = id.find(';');
				if (sc != std::string::npos) id = id.substr(0, sc);
				id = d_upper(id);
				if (flags & 0x04) assoc.insert(id);
				else normal.insert(id);
			}
			pos += rlen;
		}
	}
	fclose(f);
	for (auto it = assoc.begin(); it != assoc.end(); ++it) {
		if (normal.count(*it)) return true;
	}
	return false;
}

// -----------------------------------------------------------------------------
// Cache state persistence & LRU eviction
// -----------------------------------------------------------------------------

static bool d_load_cache_state(const std::string &state_file, uint64_t zip_size, int64_t zip_mtime, exodos_result_t *out)
{
	std::ifstream in(state_file.c_str());
	if (!in.is_open()) return false;

	int ver = 0;
	uint64_t sz = 0;
	int64_t mt = 0;
	std::map<std::string, std::string> kv;
	std::string line;
	while (std::getline(in, line)) {
		size_t eq = line.find('=');
		if (eq == std::string::npos) continue;
		kv[d_trim(line.substr(0, eq))] = d_trim(line.substr(eq + 1));
	}
	ver = atoi(kv["ver"].c_str());
	sz  = strtoull(kv["zip_size"].c_str(), NULL, 10);
	mt  = strtoll(kv["zip_mtime"].c_str(), NULL, 10);
	if (ver != EXODOS_ENGINE_VER || sz != zip_size || mt != zip_mtime) return false;

	bool boot_floppy = (kv["boot_floppy"] == "1");
	if (!boot_floppy && !d_file_exists(kv["c_vhd"])) return false;

	out->cd_count = 0;
	int cds = atoi(kv["cd_count"].c_str());
	for (int i = 0; i < cds && i < EXODOS_MAX_DISCS; i++) {
		char k[16]; snprintf(k, sizeof(k), "cd_%d", i);
		if (kv[k].empty()) return false;
		// Only Disc 1 (cd_0) is required on disk; Disc 2+ may be lazily extracted on demand!
		if (i == 0 && !d_file_exists(kv[k])) return false;
		snprintf(out->cd_paths[i], sizeof(out->cd_paths[i]), "%s", kv[k].c_str());
		out->cd_count++;
	}
	out->floppy_count = 0;
	int fdds = atoi(kv["floppy_count"].c_str());
	for (int i = 0; i < fdds && i < EXODOS_MAX_DISCS; i++) {
		char k[16]; snprintf(k, sizeof(k), "floppy_%d", i);
		if (!d_file_exists(kv[k])) return false;
		snprintf(out->floppy_paths[i], sizeof(out->floppy_paths[i]), "%s", kv[k].c_str());
		out->floppy_count++;
	}

	snprintf(out->short_name, sizeof(out->short_name), "%s", kv["short_name"].c_str());
	snprintf(out->game_cache_dir, sizeof(out->game_cache_dir), "%s", kv["game_cache_dir"].c_str());
	snprintf(out->source_zip_path, sizeof(out->source_zip_path), "%s", kv["source_zip"].c_str());
	snprintf(out->c_vhd_path, sizeof(out->c_vhd_path), "%s", kv["c_vhd"].c_str());
	snprintf(out->machine, sizeof(out->machine), "%s", kv["machine"].c_str());
	out->memsize_mb = atoi(kv["memsize"].c_str());
	snprintf(out->cycles, sizeof(out->cycles), "%s", kv["cycles"].c_str());
	snprintf(out->sbtype, sizeof(out->sbtype), "%s", kv["sbtype"].c_str());
	out->sb_irq = atoi(kv["sb_irq"].c_str());
	out->sb_dma = atoi(kv["sb_dma"].c_str());
	out->sb_hdma = atoi(kv["sb_hdma"].c_str());
	out->gus_enabled = (kv["gus"] == "1");
	out->gus_irq = atoi(kv["gus_irq"].c_str());
	snprintf(out->mididevice, sizeof(out->mididevice), "%s", kv["mididevice"].c_str());
	out->ems_enabled = (kv["ems"] == "1");
	out->xms_enabled = (kv["xms"] == "1");
	out->umb_enabled = (kv["umb"] == "1");
	snprintf(out->dos_ver, sizeof(out->dos_ver), "%s", kv["dos_ver"].c_str());
	out->is_fat16 = (kv["is_fat16"] == "1");
	out->boot_hdd_img = (kv["boot_hdd"] == "1");
	out->boot_floppy = boot_floppy;
	out->cached = true;
	out->ok = true;
	return true;
}

static void d_save_cache_state(const std::string &state_file, uint64_t zip_size, int64_t zip_mtime, const exodos_result_t &res)
{
	std::ofstream out(state_file.c_str(), std::ios::trunc);
	if (!out.is_open()) return;
	out << "ver=" << EXODOS_ENGINE_VER << "\n";
	out << "zip_size=" << zip_size << "\n";
	out << "zip_mtime=" << zip_mtime << "\n";
	out << "last_used=" << (long long)time(NULL) << "\n";
	out << "short_name=" << res.short_name << "\n";
	out << "game_cache_dir=" << res.game_cache_dir << "\n";
	out << "source_zip=" << res.source_zip_path << "\n";
	out << "c_vhd=" << res.c_vhd_path << "\n";
	out << "cd_count=" << res.cd_count << "\n";
	for (int i = 0; i < res.cd_count; i++) out << "cd_" << i << "=" << res.cd_paths[i] << "\n";
	out << "floppy_count=" << res.floppy_count << "\n";
	for (int i = 0; i < res.floppy_count; i++) out << "floppy_" << i << "=" << res.floppy_paths[i] << "\n";
	out << "machine=" << res.machine << "\n";
	out << "memsize=" << res.memsize_mb << "\n";
	out << "cycles=" << res.cycles << "\n";
	out << "sbtype=" << res.sbtype << "\n";
	out << "sb_irq=" << res.sb_irq << "\n";
	out << "sb_dma=" << res.sb_dma << "\n";
	out << "sb_hdma=" << res.sb_hdma << "\n";
	out << "gus=" << (res.gus_enabled ? 1 : 0) << "\n";
	out << "gus_irq=" << res.gus_irq << "\n";
	out << "mididevice=" << res.mididevice << "\n";
	out << "ems=" << (res.ems_enabled ? 1 : 0) << "\n";
	out << "xms=" << (res.xms_enabled ? 1 : 0) << "\n";
	out << "umb=" << (res.umb_enabled ? 1 : 0) << "\n";
	out << "dos_ver=" << res.dos_ver << "\n";
	out << "is_fat16=" << (res.is_fat16 ? 1 : 0) << "\n";
	out << "boot_hdd=" << (res.boot_hdd_img ? 1 : 0) << "\n";
	out << "boot_floppy=" << (res.boot_floppy ? 1 : 0) << "\n";
}

static void d_enforce_lru(const std::string &cache_root, const std::string &keep_name, uint32_t max_gb)
{
	if (max_gb == 0) max_gb = 32;
	uint64_t cap = (uint64_t)max_gb * 1024ULL * 1024ULL * 1024ULL;
	DIR *d = opendir(cache_root.c_str());
	if (!d) return;
	struct Item { std::string path; std::string name; int64_t used; uint64_t bytes; };
	std::vector<Item> items;
	uint64_t total = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') continue;
		std::string p = cache_root + "/" + de->d_name;
		if (!d_dir_exists(p)) continue;
		Item it;
		it.path = p; it.name = de->d_name; it.used = 0; it.bytes = d_dir_size(p);
		std::ifstream sf((p + "/state.txt").c_str());
		std::string ln;
		while (std::getline(sf, ln)) {
			if (d_starts_with_ci(ln, "last_used=")) it.used = strtoll(ln.c_str() + 10, NULL, 10);
		}
		total += it.bytes;
		items.push_back(it);
	}
	closedir(d);
	if (total <= cap) return;
	std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.used < b.used; });
	for (size_t i = 0; i < items.size() && total > cap; i++) {
		if (strcasecmp(items[i].name.c_str(), keep_name.c_str()) == 0) continue;
		d_rm_rf(items[i].path);
		total = (total > items[i].bytes) ? (total - items[i].bytes) : 0;
	}
}

// -----------------------------------------------------------------------------
// miniz streaming callbacks (VHD stream & finalize)
// -----------------------------------------------------------------------------

struct DVhdStreamCtx {
	Fat32VhdWriter *vhd;
	uint64_t *done_bytes;
	uint64_t total_bytes;
	exodos_progress_fn cb;
	const char *label;
	uint64_t last_rep;
};

static size_t d_vhd_write_cb(void *opaque, mz_uint64, const void *buf, size_t n)
{
	DVhdStreamCtx *ctx = (DVhdStreamCtx *)opaque;
	if (!ctx->vhd->write_stream_chunk(buf, (uint32_t)n)) return 0;
	*ctx->done_bytes += n;
	if (ctx->cb && ctx->total_bytes > 0 && (*ctx->done_bytes - ctx->last_rep) >= (512 * 1024)) {
		ctx->last_rep = *ctx->done_bytes;
		int pct = (int)((*ctx->done_bytes * 100ULL) / ctx->total_bytes);
		if (pct > 99) pct = 99;
		ctx->cb("Building C: VHD", ctx->label, pct, 100);
	}
	return n;
}

struct DFinProgCtx {
	exodos_progress_fn cb;
	const char *label;
};

static void d_fin_prog_cb(void *opaque, uint64_t cur, uint64_t max)
{
	DFinProgCtx *ctx = (DFinProgCtx *)opaque;
	if (!ctx || !ctx->cb || max == 0) return;
	int pct = (int)((cur * 100ULL) / max);
	if (pct > 100) pct = 100;
	ctx->cb("Finalizing C: VHD", ctx->label, pct, 100);
}

// -----------------------------------------------------------------------------
// Main Entry Point: exodos_prepare_zip()
// -----------------------------------------------------------------------------

bool exodos_prepare_zip(const char *zip_path,
                        const char *base_zip_path,
                        const char *cache_root,
                        const char *conf_search_dir,
                        uint32_t cache_max_gb,
                        exodos_progress_fn progress_cb,
                        exodos_result_t *out)
{
	memset(out, 0, sizeof(*out));
	if (!zip_path || !zip_path[0] || !cache_root || !cache_root[0]) {
		snprintf(out->error, sizeof(out->error), "Invalid arguments to exodos_prepare_zip");
		return false;
	}

	uint64_t zip_size = 0;
	int64_t zip_mtime = 0;
	if (!d_file_exists(zip_path, &zip_size, &zip_mtime)) {
		snprintf(out->error, sizeof(out->error), "ZIP not found: %s", zip_path);
		return false;
	}

	mz_zip_archive game_zip;
	memset(&game_zip, 0, sizeof(game_zip));
	if (!mz_zip_reader_init_file(&game_zip, zip_path, 0)) {
		snprintf(out->error, sizeof(out->error), "Failed to open ZIP: %s", d_basename(zip_path).c_str());
		return false;
	}

	mz_uint num_files = mz_zip_reader_get_num_files(&game_zip);
	bool has_common = false;
	std::string short_name = detect_zip_short_name(&game_zip, zip_path, &has_common);
	std::string game_cache_dir = std::string(cache_root) + "/" + short_name;
	std::string state_file = game_cache_dir + "/state.txt";

	// 1. Fast cache hit (preserves user saves inside c.vhd!)
	if (d_load_cache_state(state_file, zip_size, zip_mtime, out)) {
		mz_zip_reader_end(&game_zip);
		d_save_cache_state(state_file, zip_size, zip_mtime, *out);
		return true;
	}

	// 2. Enforce LRU cap & create cache folders
	d_mkdir_p(cache_root);
	d_enforce_lru(cache_root, short_name, cache_max_gb);
	d_mkdir_p(game_cache_dir);
	std::string cd_dir = game_cache_dir + "/cd";
	std::string fdd_dir = game_cache_dir + "/floppy";
	d_mkdir_p(cd_dir);
	d_mkdir_p(fdd_dir);

	// 3. Parse !dos/<ShortDir>/dosbox.conf (if present; zero-config fallback if absent)
	ExoDosPlan plan;
	std::string conf_path = find_conf_in_roots(zip_path, short_name, conf_search_dir, "!dos");
	if (!conf_path.empty()) {
		parse_exodos_conf(conf_path, short_name, plan);
	}

	// Build lowercase lookup sets for referenced media
	std::set<std::string> cd_ref_set, fdd_ref_set, cue_bins;
	for (size_t i = 0; i < plan.cd_refs.size(); i++) cd_ref_set.insert(d_lower(plan.cd_refs[i]));
	for (size_t i = 0; i < plan.floppy_refs.size(); i++) fdd_ref_set.insert(d_lower(plan.floppy_refs[i]));
	for (size_t i = 0; i < plan.boot_floppy_refs.size(); i++) fdd_ref_set.insert(d_lower(plan.boot_floppy_refs[i]));
	std::string boot_hdd_low = d_lower(plan.boot_hdd_img);

	// Pre-scan .cue files inside zip to identify referenced .bin/.img/.iso tracks (overall, per-cue, and track->cue)
	std::map<std::string, std::set<std::string>> cue_to_bins;
	std::map<std::string, std::string> bin_to_cue;
	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&game_zip, i, &st)) continue;
		if (mz_zip_reader_is_file_a_directory(&game_zip, i)) continue;
		if (d_ends_with_ci(st.m_filename, ".cue")) {
			std::string cue_low = d_lower(d_basename(st.m_filename));
			std::vector<uint8_t> cdata;
			if (d_extract_entry_vec(&game_zip, i, cdata)) {
				std::stringstream ss(std::string((const char *)cdata.data(), cdata.size()));
				std::string ln;
				while (std::getline(ss, ln)) {
					std::string tr = d_trim(ln);
					if (d_starts_with_ci(tr, "FILE ")) {
						std::string ref;
						size_t q1 = tr.find('"');
						size_t q2 = (q1 != std::string::npos) ? tr.find('"', q1 + 1) : std::string::npos;
						if (q1 != std::string::npos && q2 != std::string::npos) {
							ref = tr.substr(q1 + 1, q2 - q1 - 1);
						} else {
							std::string rest = d_trim(tr.substr(5));
							size_t sp = rest.find_first_of(" \t");
							ref = (sp != std::string::npos) ? rest.substr(0, sp) : rest;
						}
						if (!ref.empty()) {
							std::string b_low = d_lower(d_basename(ref));
							cue_bins.insert(b_low);
							cue_to_bins[cue_low].insert(b_low);
							if (!bin_to_cue.count(b_low)) bin_to_cue[b_low] = cue_low;
						}
					}
				}
			}
		}
	}

	// 4. Classify every entry in the game zip
	// kind: 0 = C: VHD file, 1 = CD image, 2 = Bootable HDD .img, 3 = Floppy .img/.ima,
	//       4 = mount_a_subdir file, 5 = mount_d_subdir file
	struct Entry {
		mz_uint idx;
		std::string zip_rel;   // relative to <ShortName>/ (or full if no common prefix)
		std::string c_rel;     // final path inside C: VHD
		std::string base_name;
		uint64_t size;
		int kind;
	};
	std::vector<Entry> entries;
	entries.reserve(num_files);

	bool ma_is_root = (plan.mount_a_subdir == ".");
	bool md_is_root = (plan.mount_d_subdir == ".");
	std::string ma_pfx = (plan.mount_a_subdir.empty() || ma_is_root) ? "" : (d_lower(plan.mount_a_subdir) + "/");
	std::string md_pfx = (plan.mount_d_subdir.empty() || md_is_root) ? "" : (d_lower(plan.mount_d_subdir) + "/");
	std::string extra_sub_pfx = plan.mount_c_extra_sub.empty() ? "" : (d_lower(plan.mount_c_extra_sub) + "/");

	uint64_t total_work_bytes = 0;
	uint64_t total_c_bytes = 0;
	int boot_hdd_idx = -1;
	bool has_run_bat = false;
	std::vector<std::string> root_exes;

	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&game_zip, i, &st)) continue;
		std::string fn = st.m_filename;
		for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';
		if (mz_zip_reader_is_file_a_directory(&game_zip, i) || fn.empty() || fn.back() == '/') continue;

		// zip_rel strips leading <ShortName>/ if has_common
		std::string zip_rel = fn;
		if (has_common && d_starts_with_ci(zip_rel, (short_name + "/").c_str())) {
			zip_rel = zip_rel.substr(short_name.size() + 1);
		}
		while (!zip_rel.empty() && zip_rel.front() == '/') zip_rel.erase(zip_rel.begin());
		if (zip_rel.empty()) continue;

		// c_rel applies the exact `mount c` mapping from dosbox.conf!
		std::string c_rel = zip_rel;
		if (plan.mount_c_keep_shortdir && has_common) {
			c_rel = short_name + "/" + zip_rel;
		} else if (!extra_sub_pfx.empty() && d_starts_with_ci(zip_rel, extra_sub_pfx.c_str())) {
			c_rel = zip_rel.substr(extra_sub_pfx.size());
		}

		std::string base = d_basename(zip_rel);
		std::string base_low = d_lower(base);
		std::string zrel_low = d_lower(zip_rel);
		std::string crel_low = d_lower(c_rel);

		int kind = 0;
		bool std_fdd_sz = (st.m_uncomp_size == 163840 || st.m_uncomp_size == 184320 ||
		                   st.m_uncomp_size == 327680 || st.m_uncomp_size == 368640 ||
		                   st.m_uncomp_size == 737280 || st.m_uncomp_size == 1228800 ||
		                   st.m_uncomp_size == 1474560 || st.m_uncomp_size == 2949120);
		bool in_ma_sub = (!ma_pfx.empty() && d_starts_with_ci(zrel_low, ma_pfx.c_str()));
		bool in_md_sub = (!md_pfx.empty() && d_starts_with_ci(zrel_low, md_pfx.c_str()));
		bool is_iso_cd = d_ends_with_ci(base, ".iso") &&
		                 (cd_ref_set.count(base_low) || d_starts_with_ci(zrel_low, "cd/") ||
		                  d_starts_with_ci(crel_low, "cd/") || st.m_uncomp_size >= 256 * 1024);

		if (!boot_hdd_low.empty() && base_low == boot_hdd_low) {
			kind = 2;
			boot_hdd_idx = (int)entries.size();
		} else if (!in_ma_sub &&
		           (fdd_ref_set.count(base_low) ||
		            d_ends_with_ci(base, ".ima") || d_ends_with_ci(base, ".vfd") ||
		            (d_ends_with_ci(base, ".img") && std_fdd_sz &&
		             (d_starts_with_ci(zrel_low, "floppy/") || d_starts_with_ci(crel_low, "floppy/") || plan.boot_floppy_mode) &&
		             !d_starts_with_ci(zrel_low, "cd/") && !cd_ref_set.count(base_low) && !cue_bins.count(base_low)))) {
			kind = 3;
		} else if (cd_ref_set.count(base_low) || cue_bins.count(base_low) ||
		           d_ends_with_ci(base, ".cue") || is_iso_cd ||
		           d_ends_with_ci(base, ".gog") || d_ends_with_ci(base, ".ccd") ||
		           d_ends_with_ci(base, ".sub") || d_ends_with_ci(base, ".chd") ||
		           (d_ends_with_ci(base, ".bin") && (d_starts_with_ci(zrel_low, "cd/") || d_starts_with_ci(crel_low, "cd/"))) ||
		           (d_ends_with_ci(base, ".img") && (d_starts_with_ci(zrel_low, "cd/") || d_starts_with_ci(crel_low, "cd/")))) {
			kind = 1;
		} else if (in_md_sub && st.m_uncomp_size > 16 * 1024 * 1024) {
			// Large mount_d_subdir files live on D: ISO only (keep C: lean)
			kind = 5;
		}
		// Note: mount_a_subdir and <=16MB mount_d_subdir entries stay kind = 0 (on C:)
		// AND are mirrored into ma_stage_dir/md_stage_dir below so both C:\sub\ and A:/D: work!

		// Also check zero-config launch candidates in C: root
		if (kind == 0) {
			if (crel_low == "run.bat") has_run_bat = true;
			if (c_rel.find('/') == std::string::npos &&
			    (d_ends_with_ci(base, ".exe") || d_ends_with_ci(base, ".com") || d_ends_with_ci(base, ".bat"))) {
				if (base_low != "install.bat" && base_low != "setup.exe" && base_low != "setsound.exe" && base_low != "sound.exe") {
					root_exes.push_back(base);
				}
			}
		}

		Entry e;
		e.idx = i;
		e.zip_rel = zip_rel;
		e.c_rel = c_rel;
		e.base_name = base;
		e.size = st.m_uncomp_size;
		e.kind = kind;
		entries.push_back(e);

		total_work_bytes += st.m_uncomp_size;
		if (kind == 0) total_c_bytes += st.m_uncomp_size;
	}

	// Pre-determine ordered disc list so multi-CD games lazily defer Disc 2+ extraction!
	std::set<std::string> eager_cd_low;
	bool lazy_multi_cd = false;
	{
		std::map<std::string, std::string> pre_cd_low;
		std::vector<std::string> pre_cues, pre_isos;
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 1) continue;
			std::string bl = d_lower(entries[i].base_name);
			pre_cd_low[bl] = bl;
			if (d_ends_with_ci(bl, ".cue")) pre_cues.push_back(bl);
			else if (!cue_bins.count(bl) && (d_ends_with_ci(bl, ".iso") || d_ends_with_ci(bl, ".gog") || d_ends_with_ci(bl, ".chd"))) pre_isos.push_back(bl);
		}
		std::vector<std::string> pre_order;
		std::set<std::string> pre_used;
		for (size_t i = 0; i < plan.cd_refs.size(); i++) {
			std::string rl = d_lower(plan.cd_refs[i]);
			auto btc = bin_to_cue.find(rl);
			if (btc != bin_to_cue.end() && pre_cd_low.count(btc->second)) rl = btc->second;
			if (pre_cd_low.count(rl) && !pre_used.count(rl)) { pre_order.push_back(rl); pre_used.insert(rl); }
		}
		std::sort(pre_cues.begin(), pre_cues.end());
		std::sort(pre_isos.begin(), pre_isos.end());
		for (size_t i = 0; i < pre_cues.size(); i++)
			if (!pre_used.count(pre_cues[i])) { pre_order.push_back(pre_cues[i]); pre_used.insert(pre_cues[i]); }
		for (size_t i = 0; i < pre_isos.size(); i++)
			if (!pre_used.count(pre_isos[i])) { pre_order.push_back(pre_isos[i]); pre_used.insert(pre_isos[i]); }

		if (pre_order.size() > 1) {
			std::string disc1 = pre_order[0];
			bool disc1_tracks_ok = true;
			eager_cd_low.insert(disc1);
			auto ctb = cue_to_bins.find(disc1);
			if (ctb != cue_to_bins.end() && !ctb->second.empty()) {
				bool matched_any = false;
				for (auto it = ctb->second.begin(); it != ctb->second.end(); ++it) {
					eager_cd_low.insert(*it);
					if (pre_cd_low.count(*it)) matched_any = true;
				}
				if (!matched_any) disc1_tracks_ok = false;
			} else if (d_ends_with_ci(disc1, ".cue")) {
				disc1_tracks_ok = false;
			}
			if (d_ends_with_ci(disc1, ".ccd") && disc1.size() > 4) {
				std::string stem = disc1.substr(0, disc1.size() - 4);
				eager_cd_low.insert(stem + ".img");
				eager_cd_low.insert(stem + ".bin");
				eager_cd_low.insert(stem + ".sub");
			}
			if (disc1_tracks_ok) {
				lazy_multi_cd = true;
				// Always extract tiny text metadata files (.cue/.ccd) for all discs; defer .sub (20-30MB) & disc 2+ tracks
				for (size_t i = 0; i < entries.size(); i++) {
					if (entries[i].kind != 1) continue;
					std::string bl = d_lower(entries[i].base_name);
					if (d_ends_with_ci(bl, ".cue") || d_ends_with_ci(bl, ".ccd")) {
						eager_cd_low.insert(bl);
					} else if (!eager_cd_low.count(bl)) {
						if (total_work_bytes >= entries[i].size) total_work_bytes -= entries[i].size;
					}
				}
			}
		}
	}

	uint64_t done_bytes = 0;
	if (progress_cb) {
		progress_cb(NULL, NULL, 0, 0);
		progress_cb("Preparing eXoDOS", short_name.c_str(), 1, 100);
	}

	// 5. Extract CD images (kind 1, Disc 1 eager / Disc 2+ lazy), Floppy images (kind 3), and mount_a / mount_d subdirs (kind 4/5)
	std::map<std::string, std::string> cd_by_low, fdd_by_low;
	std::vector<std::string> ext_cues, ext_isos, ext_fdds;
	std::string ma_stage_dir = fdd_dir + "/_mount_a";
	std::string md_stage_dir = cd_dir + "/_mount_d";
	bool has_ma_files = false, has_md_files = false;

	for (size_t i = 0; i < entries.size(); i++) {
		int k = entries[i].kind;
		if (k != 1 && k != 3 && k != 4 && k != 5) continue;

		std::string dst;
		if (k == 1) {
			dst = cd_dir + "/" + entries[i].base_name;
		} else if (k == 3) {
			dst = fdd_dir + "/" + entries[i].base_name;
		} else if (k == 4) {
			std::string sub = entries[i].zip_rel.substr(ma_pfx.size());
			dst = ma_stage_dir + "/" + sub;
			d_mkdir_p(d_dirname(dst));
			has_ma_files = true;
		} else {
			std::string sub = entries[i].zip_rel.substr(md_pfx.size());
			dst = md_stage_dir + "/" + sub;
			d_mkdir_p(d_dirname(dst));
			has_md_files = true;
		}

		bool defer_extract = (k == 1 && lazy_multi_cd && !eager_cd_low.count(d_lower(entries[i].base_name)));
		if (!defer_extract) {
			bool ok = exo_extract_zip_entry_fast(&game_zip, zip_path, entries[i].idx, dst.c_str(),
			                                     &done_bytes, total_work_bytes, progress_cb,
			                                     "Preparing eXoDOS", entries[i].base_name.c_str());
			if (!ok) {
				unlink(dst.c_str());
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "ZIP extract failed: %s", entries[i].zip_rel.c_str());
				return false;
			}
		}

		if (k == 1) {
			std::string bl = d_lower(entries[i].base_name);
			cd_by_low[bl] = dst;
			if (d_ends_with_ci(dst, ".cue")) ext_cues.push_back(dst);
			else if (!cue_bins.count(bl) && (d_ends_with_ci(dst, ".iso") || d_ends_with_ci(dst, ".gog") || d_ends_with_ci(dst, ".chd"))) ext_isos.push_back(dst);
		} else if (k == 3) {
			fdd_by_low[d_lower(entries[i].base_name)] = dst;
			ext_fdds.push_back(dst);
		}
	}

	// Mirror C: entries belonging to `mount a <dir>` or `mount d <dir> -t cdrom` into
	// the FAT12/ISO9660 staging folder while keeping them on C: too (matches DOSBox)!
	if (ma_is_root || md_is_root || !ma_pfx.empty() || !md_pfx.empty()) {
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 0) continue;
			std::string zrel_low = d_lower(entries[i].zip_rel);
			if (ma_is_root || (!ma_pfx.empty() && d_starts_with_ci(zrel_low, ma_pfx.c_str()))) {
				std::string sub = ma_is_root ? entries[i].zip_rel : entries[i].zip_rel.substr(ma_pfx.size());
				std::string dst = ma_stage_dir + "/" + sub;
				d_mkdir_p(d_dirname(dst));
				if (exo_extract_zip_entry_fast(&game_zip, zip_path, entries[i].idx, dst.c_str(),
				                               &done_bytes, total_work_bytes, NULL, "", "")) {
					has_ma_files = true;
				}
			}
			if (md_is_root || (!md_pfx.empty() && d_starts_with_ci(zrel_low, md_pfx.c_str()))) {
				std::string sub = md_is_root ? entries[i].zip_rel : entries[i].zip_rel.substr(md_pfx.size());
				std::string dst = md_stage_dir + "/" + sub;
				d_mkdir_p(d_dirname(dst));
				if (exo_extract_zip_entry_fast(&game_zip, zip_path, entries[i].idx, dst.c_str(),
				                               &done_bytes, total_work_bytes, NULL, "", "")) {
					has_md_files = true;
				}
			}
		}
	}

	// Build on-the-fly FAT12 floppy image if `mount a <dir> -t floppy` was specified
	if (has_ma_files) {
		std::string fdd_out = fdd_dir + "/mount_a.img";
		std::string ferr;
		if (build_fat12_floppy_from_dir(ma_stage_dir.c_str(), fdd_out.c_str(), short_name.c_str(), &ferr)) {
			fdd_by_low["mount_a.img"] = fdd_out;
			ext_fdds.insert(ext_fdds.begin(), fdd_out);
		}
	}
	// Build on-the-fly ISO9660 CD image if `mount d <dir> -t cdrom [-label ...]` was specified
	if (has_md_files) {
		std::string iso_out = cd_dir + "/mount_d.iso";
		std::string ierr;
		if (build_iso9660_from_dir(md_stage_dir.c_str(), iso_out.c_str(), plan.mount_d_label.c_str(), &ierr)) {
			cd_by_low["mount_d.iso"] = iso_out;
			ext_isos.insert(ext_isos.begin(), iso_out);
		}
	}

	for (size_t i = 0; i < ext_cues.size(); i++) d_normalize_cue(ext_cues[i], cd_dir);

	// Auto-wrap raw 2352-byte/sector standalone .img/.bin/.iso CD images in a synthesized .cue sheet!
	for (auto it = cd_by_low.begin(); it != cd_by_low.end(); ++it) {
		if (!d_ends_with_ci(it->second, ".cue") && !d_ends_with_ci(it->second, ".ccd") && d_file_exists(it->second)) {
			// Skip if already referenced by an existing .cue
			if (!cue_bins.count(it->first)) {
				std::string wrapped = d_wrap_raw2352_cue(it->second, cd_dir);
				if (wrapped != it->second) {
					it->second = wrapped;
					ext_cues.push_back(wrapped);
				}
			}
		}
	}

	// Order CDs: dosbox.conf order first (resolving raw .img/.iso/.bin refs to their owning .cue!), then remaining .cue/.iso
	std::vector<std::string> ordered_cds;
	std::set<std::string> used_cds;
	for (size_t i = 0; i < plan.cd_refs.size(); i++) {
		std::string rl = d_lower(plan.cd_refs[i]);
		auto btc = bin_to_cue.find(rl);
		if (btc != bin_to_cue.end() && cd_by_low.count(btc->second)) rl = btc->second;
		auto it = cd_by_low.find(rl);
		if (it != cd_by_low.end() && !used_cds.count(it->second)) {
			ordered_cds.push_back(it->second);
			used_cds.insert(it->second);
		}
	}
	auto ci_base_less = [](const std::string &a, const std::string &b) {
		return d_lower(d_basename(a)) < d_lower(d_basename(b));
	};
	std::sort(ext_cues.begin(), ext_cues.end(), ci_base_less);
	std::sort(ext_isos.begin(), ext_isos.end(), ci_base_less);
	for (size_t i = 0; i < ext_cues.size(); i++)
		if (!used_cds.count(ext_cues[i])) { ordered_cds.push_back(ext_cues[i]); used_cds.insert(ext_cues[i]); }
	for (size_t i = 0; i < ext_isos.size(); i++)
		if (!used_cds.count(ext_isos[i])) { ordered_cds.push_back(ext_isos[i]); used_cds.insert(ext_isos[i]); }

	// Order Floppies: boot_floppy_refs / floppy_refs first, then remaining
	std::vector<std::string> ordered_fdds;
	std::set<std::string> used_fdds;
	for (size_t i = 0; i < plan.boot_floppy_refs.size(); i++) {
		auto it = fdd_by_low.find(d_lower(plan.boot_floppy_refs[i]));
		if (it != fdd_by_low.end() && !used_fdds.count(it->second)) {
			ordered_fdds.push_back(it->second);
			used_fdds.insert(it->second);
		}
	}
	for (size_t i = 0; i < plan.floppy_refs.size(); i++) {
		auto it = fdd_by_low.find(d_lower(plan.floppy_refs[i]));
		if (it != fdd_by_low.end() && !used_fdds.count(it->second)) {
			ordered_fdds.push_back(it->second);
			used_fdds.insert(it->second);
		}
	}
	std::sort(ext_fdds.begin(), ext_fdds.end());
	for (size_t i = 0; i < ext_fdds.size(); i++)
		if (!used_fdds.count(ext_fdds[i])) { ordered_fdds.push_back(ext_fdds[i]); used_fdds.insert(ext_fdds[i]); }

	// Determine conflict-free GUS IRQ (default 5; shift to 11 if SB explicitly uses IRQ 5!)
	int gus_irq = (plan.sb_irq == 5) ? 11 : 5;
	bool include_gus = plan.gus_enabled; // true by default unless gus=false explicitly

	std::string c_vhd_path = game_cache_dir + "/c.vhd";
	std::string c_vhd_tmp  = game_cache_dir + "/c.vhd.tmp";
	bool used_fat16 = false;

	// 6A. PC-Booter Floppy mode (no C: VHD needed if no C: files, or build tiny C: too)
	if (plan.boot_hdd_mode && boot_hdd_idx >= 0) {
		const Entry &bi = entries[boot_hdd_idx];
		bool ok = exo_extract_zip_entry_fast(&game_zip, zip_path, bi.idx, c_vhd_tmp.c_str(),
		                                     &done_bytes, total_work_bytes, progress_cb,
		                                     "Preparing eXoDOS", bi.base_name.c_str());
		mz_zip_reader_end(&game_zip);
		if (!ok || !vhd_append_footer(c_vhd_tmp.c_str())) {
			unlink(c_vhd_tmp.c_str());
			snprintf(out->error, sizeof(out->error), "Failed extracting HDD image %s", bi.base_name.c_str());
			return false;
		}
		rename(c_vhd_tmp.c_str(), c_vhd_path.c_str());
	} else if (plan.boot_floppy_mode && !ordered_fdds.empty()) {
		mz_zip_reader_end(&game_zip);
		c_vhd_path.clear();
	} else {
		// 6B. Standard eXoDOS Direct-ZIP Container -> Isolated MS-DOS 7.1 FAT16 (<= 1984 MB) / FAT32 VHD
		if (!base_zip_path || !d_file_exists(base_zip_path)) {
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "Base DOS container missing: %s",
			         base_zip_path ? base_zip_path : "(null)");
			return false;
		}
		mz_zip_archive base_zip;
		memset(&base_zip, 0, sizeof(base_zip));
		if (!mz_zip_reader_init_file(&base_zip, base_zip_path, 0)) {
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "Cannot open base zip: %s", base_zip_path);
			return false;
		}

		std::vector<uint8_t> mbr_b, vbr16_b, vbr0_b, vbr2_b;
		int i_mbr   = mz_zip_reader_locate_file(&base_zip, "_boot/mbr.bin", NULL, 0);
		int i_vbr16 = mz_zip_reader_locate_file(&base_zip, "_boot/vbr_fat16.bin", NULL, 0);
		int i_vbr0  = mz_zip_reader_locate_file(&base_zip, "_boot/vbr0.bin", NULL, 0);
		int i_vbr2  = mz_zip_reader_locate_file(&base_zip, "_boot/vbr2.bin", NULL, 0);
		if (i_mbr < 0 || !d_extract_entry_vec(&base_zip, i_mbr, mbr_b) || mbr_b.size() != 512) {
			mz_zip_reader_end(&base_zip);
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "Invalid _boot/mbr.bin in %s", base_zip_path);
			return false;
		}

		// Calculate cluster-aware VHD size: exact per-file cluster rounding + per-directory
		// overhead + GUS + generous headroom. Auto-promote to FAT32 whenever:
		//  - total size > 512 MB, OR
		//  - root directory entry count > 440 (FAT16 root is capped at 512 entries!).
		// Also mirror Fat32VhdWriter::init() exact spc_ tiers (<=512 MB: 4K, <=1024 MB: 8K,
		// >1024 MB: 16K) so huge file-count packs (e.g. Unlimited Adventures 49,352 files)
		// never under-allocate when crossing a cluster-size tier boundary.
		uint64_t est_4k = 0, est_8k = 0, est_16k = 0;
		uint64_t c_file_cnt = 0;
		uint64_t root_entries = 0;
		std::set<std::string> unique_dirs;
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 0) continue;
			c_file_cnt++;
			size_t sl = entries[i].c_rel.find('/');
			if (sl == std::string::npos) {
				root_entries++;
			} else {
				std::string dp = d_lower(d_dirname(entries[i].c_rel));
				unique_dirs.insert(dp);
				// Also count top-level folder in root directory
				unique_dirs.insert(d_lower(entries[i].c_rel.substr(0, sl)));
			}
			uint64_t sz = entries[i].size ? entries[i].size : 1;
			est_4k  += (sz + 4095ULL) & ~4095ULL;
			est_8k  += (sz + 8191ULL) & ~8191ULL;
			est_16k += (sz + 16383ULL) & ~16383ULL;
		}
		// Count unique top-level folders toward FAT16 root limit
		std::set<std::string> root_dirs;
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 0) continue;
			size_t sl = entries[i].c_rel.find('/');
			if (sl != std::string::npos) root_dirs.insert(d_lower(entries[i].c_rel.substr(0, sl)));
		}
		bool root_ok_fat16 = (root_entries + root_dirs.size()) <= 440;
		uint64_t dir_overhead = ((uint64_t)unique_dirs.size() + 64ULL) * 8192ULL + (c_file_cnt * 128ULL);
		if (c_file_cnt > 2000) dir_overhead += (est_4k / 4ULL);
		uint64_t gus_bytes    = include_gus ? (12ULL * 1024 * 1024) : 0;
		uint32_t c_mb_16      = (uint32_t)(((est_8k + dir_overhead + gus_bytes) / (1024ULL * 1024ULL)) + 48);
		if (c_mb_16 < 64) c_mb_16 = 64;
		c_mb_16 = (c_mb_16 + 15) & ~15U;

		Fat32VhdWriter vhd;
		bool vhd_ok = false;
		if (root_ok_fat16 && c_mb_16 <= 512 && i_vbr16 >= 0 && d_extract_entry_vec(&base_zip, i_vbr16, vbr16_b) && vbr16_b.size() == 512) {
			vhd_ok = vhd.init_fat16(c_vhd_tmp.c_str(), c_mb_16, mbr_b.data(), vbr16_b.data(), "EXODOS");
			used_fat16 = true;
		} else if (i_vbr0 >= 0 && i_vbr2 >= 0 &&
		           d_extract_entry_vec(&base_zip, i_vbr0, vbr0_b) && vbr0_b.size() == 512 &&
		           d_extract_entry_vec(&base_zip, i_vbr2, vbr2_b) && vbr2_b.size() == 512) {
			uint32_t c_mb_32 = (uint32_t)(((est_4k + dir_overhead + gus_bytes) / (1024ULL * 1024ULL)) + 96);
			if (c_mb_32 > 512) {
				uint64_t dir_8k = ((uint64_t)unique_dirs.size() + 64ULL) * 8192ULL + (c_file_cnt * 128ULL);
				uint32_t m8 = (uint32_t)(((est_8k + dir_8k + gus_bytes) / (1024ULL * 1024ULL)) + 96);
				if (m8 > c_mb_32) c_mb_32 = m8;
			}
			if (c_mb_32 > 1024) {
				uint64_t dir_16k = ((uint64_t)unique_dirs.size() + 64ULL) * 16384ULL + (c_file_cnt * 128ULL);
				uint32_t m16 = (uint32_t)(((est_16k + dir_16k + gus_bytes) / (1024ULL * 1024ULL)) + 128);
				if (m16 > c_mb_32) c_mb_32 = m16;
			}
			if (c_mb_32 < 96) c_mb_32 = 96;
			c_mb_32 = (c_mb_32 + 15) & ~15U;
			vhd_ok = vhd.init(c_vhd_tmp.c_str(), c_mb_32, mbr_b.data(), vbr0_b.data(), vbr2_b.data(), "EXODOS");
			used_fat16 = false;
		}
		if (!vhd_ok) {
			mz_zip_reader_end(&base_zip);
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "VHD init failed: %s", vhd.last_error().c_str());
			return false;
		}

		// Write IO.SYS, MSDOS.SYS, COMMAND.COM FIRST (IO.SYS at cluster 2!)
		static const char *BOOT_FIRST[3] = { "IO.SYS", "MSDOS.SYS", "COMMAND.COM" };
		for (int b = 0; b < 3; b++) {
			int bi = mz_zip_reader_locate_file(&base_zip, BOOT_FIRST[b], NULL, 0);
			if (bi < 0) continue;
			std::vector<uint8_t> data;
			if (!d_extract_entry_vec(&base_zip, bi, data)) continue;
			uint8_t attr = (b < 2) ? (FAT_ATTR_RO | FAT_ATTR_HIDDEN | FAT_ATTR_SYSTEM) : FAT_ATTR_ARCHIVE;
			if (!vhd.add_file(BOOT_FIRST[b], data.data(), (uint32_t)data.size(), attr)) {
				vhd.close_abort(); unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&base_zip); mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "Failed writing %s", BOOT_FIRST[b]);
				return false;
			}
		}

		// Pre-index game file paths so base container files never duplicate files
		// already bundled by the game zip (e.g. Duke3DAt's own ULTRASND/ tree)
		// or collide with root-level game files literally named "DOS" (PBArc94) or "TMP" (mugoose2).
		std::set<std::string> game_files_low;
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind == 0) game_files_low.insert(d_lower(entries[i].c_rel));
		}
		std::string dos_dir = game_files_low.count("dos") ? "_EXODOS" : "DOS";
		std::string drv_dir = game_files_low.count("drivers") ? "_EXODRV" : "DRIVERS";
		std::string z_dir   = game_files_low.count("exo_z") ? "_EXOZ" : "EXO_Z";

		// Copy DOS/, DRIVERS/, EXO_Z/, and (if GUS enabled) _gus/ULTRASND/ -> ULTRASND/
		mz_uint base_cnt = mz_zip_reader_get_num_files(&base_zip);
		for (mz_uint i = 0; i < base_cnt; i++) {
			mz_zip_archive_file_stat st;
			if (!mz_zip_reader_file_stat(&base_zip, i, &st)) continue;
			if (mz_zip_reader_is_file_a_directory(&base_zip, i)) continue;
			std::string fn = st.m_filename;
			if (d_starts_with_ci(fn, "_boot/")) continue;
			if (strcasecmp(fn.c_str(), "IO.SYS") == 0 ||
			    strcasecmp(fn.c_str(), "MSDOS.SYS") == 0 ||
			    strcasecmp(fn.c_str(), "COMMAND.COM") == 0) continue;

			std::string dst_rel = fn;
			if (d_starts_with_ci(fn, "_gus/")) {
				if (!include_gus) continue;
				dst_rel = fn.substr(5); // strip "_gus/" -> "ULTRASND/..."
			} else if (d_starts_with_ci(fn, "DOS/") && dos_dir != "DOS") {
				dst_rel = dos_dir + fn.substr(3);
			} else if (d_starts_with_ci(fn, "DRIVERS/") && drv_dir != "DRIVERS") {
				dst_rel = drv_dir + fn.substr(7);
			} else if (d_starts_with_ci(fn, "EXO_Z/") && z_dir != "EXO_Z") {
				dst_rel = z_dir + fn.substr(5);
			}
			if (game_files_low.count(d_lower(dst_rel))) continue;

			std::vector<uint8_t> data;
			if (!d_extract_entry_vec(&base_zip, i, data)) continue;
			// Patch ULTRASND.INI IRQ dynamically if SB16 is using IRQ 5!
			if (include_gus && strcasecmp(dst_rel.c_str(), "ULTRASND/ULTRASND.INI") == 0 && gus_irq != 5) {
				char ini[256];
				snprintf(ini, sizeof(ini),
				         "[General]\r\nPatchDir=C:\\ULTRASND\\MIDI\\\r\n"
				         "[Sound]\r\nBasePort=240\r\nPlayDMA=3\r\nRecordDMA=3\r\n"
				         "GF1IRQ=%d\r\nMIDIIRQ=%d\r\n", gus_irq, gus_irq);
				data.assign((const uint8_t *)ini, (const uint8_t *)ini + strlen(ini));
			}
			if (!vhd.add_file(dst_rel, data.data(), (uint32_t)data.size())) {
				vhd.close_abort(); unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&base_zip); mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "Base copy failed: %s", dst_rel.c_str());
				return false;
			}
		}
		// If no floppy was mounted and A: isn't assigned to an ISO, provide a blank
		// formatted FAT12 floppy so `IF EXIST A:\...` returns FALSE cleanly instead
		// of triggering MS-DOS INT 24h "General failure reading drive A / Abort, Retry, Fail?"!
		if (ordered_fdds.empty() && plan.cd_drive_letter != 'A') {
			int i_bfdd = mz_zip_reader_locate_file(&base_zip, "_boot/blank_fdd.img", NULL, 0);
			if (i_bfdd >= 0) {
				std::vector<uint8_t> fdata;
				if (d_extract_entry_vec(&base_zip, i_bfdd, fdata) && !fdata.empty()) {
					std::string bp = fdd_dir + "/blank_a.img";
					FILE *bf = fopen(bp.c_str(), "wb");
					if (bf) {
						fwrite(fdata.data(), 1, fdata.size(), bf);
						fclose(bf);
						ordered_fdds.push_back(bp);
					}
				}
			}
		}
		mz_zip_reader_end(&base_zip);
		std::string tmp_dir = game_files_low.count("tmp") ? "_EXOTMP" : "TMP";
		vhd.ensure_dir(tmp_dir);

		// Stream ALL untouched game files directly into C: VHD (zero game patching!)
		bool has_jemm_ovl = false;
		bool has_dos4gvm = false;
		bool has_dos4gw = false;
		bool has_sierra_sb_drv = false;
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 0) continue;
			const std::string &rel = entries[i].c_rel;
			std::string rel_low = d_lower(rel);
			std::string base_low = d_lower(entries[i].base_name);
			if (base_low == "jemm.ovl") {
				has_jemm_ovl = true;
			}
			if (base_low == "dos4gw.exe" || base_low == "dos4g.exe" ||
			    base_low == "dos32a.exe" || base_low == "pmodew.exe") {
				has_dos4gw = true;
			}
			if (base_low == "sndblast.drv" || base_low == "sblaster.drv") {
				has_sierra_sb_drv = true;
			}
			if (!has_dos4gvm && d_ends_with_ci(base_low, ".bat") &&
			    entries[i].size > 0 && entries[i].size <= 8192) {
				std::vector<uint8_t> bdata;
				if (d_extract_entry_vec(&game_zip, entries[i].idx, bdata)) {
					std::string btxt((const char *)bdata.data(), bdata.size());
					if (d_lower(btxt).find("dos4gvm") != std::string::npos) {
						has_dos4gvm = true;
					}
				}
			}
			if (rel_low == "io.sys" || rel_low == "msdos.sys" || rel_low == "command.com" ||
			    rel_low == "config.sys" || rel_low == "autoexec.bat") {
				done_bytes += entries[i].size;
				continue;
			}
			if (!vhd.begin_stream_file(rel, (uint32_t)entries[i].size, FAT_ATTR_ARCHIVE)) {
				vhd.close_abort(); unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "VHD stream init failed (%s): %s",
				         rel.c_str(), vhd.last_error().c_str());
				return false;
			}
			DVhdStreamCtx sctx = { &vhd, &done_bytes, total_work_bytes, progress_cb, short_name.c_str(), done_bytes };
			mz_bool ok = mz_zip_reader_extract_to_callback(&game_zip, entries[i].idx, d_vhd_write_cb, &sctx, 0);
			if (!ok || !vhd.finish_stream_file()) {
				vhd.close_abort(); unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "VHD stream failed (%s): %s",
				         rel.c_str(), vhd.last_error().c_str());
				return false;
			}
		}
		mz_zip_reader_end(&game_zip);

		// Detect Mac/PC hybrid ISO9660 collision on Disc 1
		bool use_mscdex = (!ordered_cds.empty()) && d_iso_has_mac_collision(ordered_cds[0]);

		// Generate exact per-game CONFIG.SYS driven by dosbox.conf
		// Exclude C000-C7FF (32 KB VGA/SVGA BIOS) and CE00-CFFF (MiSTer HPS shared mailbox).
		// EMM386 automatically scans C800-CDFF (24 KB) and E000-EFFF (+28 KB UMB on SeaBIOS,
		// +64 KB on MiSTer z486 = 88 KB clean UMB), loading MSCDEX.EXE + TSRs into UMB.
		// Never use I=B000-B7FF: DOS/4GW & SVGA games (e.g. Need for Speed SE, BioForge,
		// Hercules/MDA debug consoles, 128 KB VGA window) write directly to B000:0000 and
		// corrupt UMB-resident MSCDEX/VIDE-CDD if B000-B7FF is mapped as upper memory!
		// When dosbox.conf sets `ems=false`, or the game ships Origin's JEMM.OVL (which installs
		// its own V86/EMS hypervisor and conflicts with EMM386 VCPI per WC4 README), or a launch
		// batch enables DOS/4GW virtual memory (`DOS4GVM`, which stalls in O(N^2) VCPI page-table
		// scans under EMM386 on 32-64 MB systems while DOSBox runs it cleanly over plain XMS),
		// skip EMM386.EXE and boot with clean HIMEM.SYS XMS.
		bool has_cd = (!ordered_cds.empty() || !plan.mount_d_subdir.empty());
		bool use_ems = plan.ems_enabled && !has_jemm_ovl && !has_dos4gvm;
		// DOSBox `cycles=auto` runs 16-bit real-mode titles at ~3000 cycles and only boosts to
		// `cycles=max` on entering protected mode. Real-mode Sierra SCI0/SCI1 SNDBLAST.DRV polls
		// a fixed 512-iteration loop waiting for the SB DSP IRQ (156 us), which times out at 85 MHz.
		// Match DOSBox's real-mode `cycles=auto` rate (15 MHz = 5000 cycles) when no 32-bit DOS
		// extender is bundled.
		if ((plan.cycles.empty() || plan.cycles == "auto") && has_sierra_sb_drv && !has_dos4gw) {
			plan.cycles = "5000";
		}
		std::string config_sys = "REM eXoDOS Native Direct-ZIP Container\r\n";
		bool use_umb = false;
		if (plan.xms_enabled || plan.ems_enabled) {
			config_sys += "DEVICE=C:\\" + dos_dir + "\\HIMEM.SYS /TESTMEM:OFF\r\n";
			if (use_ems) {
				config_sys += "DEVICE=C:\\" + dos_dir + "\\EMM386.EXE RAM X=C000-C7FF X=CE00-CFFF FRAME=D000\r\n";
				bool want_umb = plan.umb_enabled || (!plan.xms_enabled && plan.ems_enabled);
				config_sys += want_umb ? "DOS=HIGH,UMB\r\n" : "DOS=HIGH\r\n";
				use_umb = want_umb;
			} else {
				config_sys += "DOS=HIGH\r\n";
			}
		}
		const char *dev_kw = use_umb ? "DEVICEHIGH=" : "DEVICE=";
		config_sys += std::string(dev_kw) + "C:\\" + dos_dir + "\\SETVER.EXE\r\n";
		// Load ATAPI CD-ROM driver when any CD is mounted (standard /D:MSCD001 device name)
		if (has_cd) {
			config_sys += std::string(dev_kw) + "C:\\" + drv_dir + "\\VIDE-CDD.SYS /D:MSCD001\r\n";
		}
		if (use_umb) {
			config_sys +=
				"FILESHIGH=100\r\n"
				"BUFFERSHIGH=15\r\n"
				"FCBSHIGH=1\r\n"
				"STACKSHIGH=0,0\r\n"
				"LASTDRIVEHIGH=Z\r\n";
		} else {
			config_sys +=
				"FILES=100\r\n"
				"BUFFERS=15\r\n"
				"FCBS=1\r\n"
				"STACKS=0,0\r\n"
				"LASTDRIVE=Z\r\n";
		}
		config_sys += "SHELL=C:\\COMMAND.COM /E:1024 /P\r\n";

		// Determine BLASTER T-code & SBPro flag from dosbox.conf sbtype
		int sb_t = 6; // SB16 default
		int sb_sbp = 0;
		if (plan.sbtype == "sbpro2") { sb_t = 4; sb_sbp = 1; }
		else if (plan.sbtype == "sbpro1") { sb_t = 2; sb_sbp = 1; }
		else if (plan.sbtype == "sb2") { sb_t = 3; sb_sbp = 1; }
		else if (plan.sbtype == "sb1") { sb_t = 1; sb_sbp = 1; }

		char sb_line[128], sbsetup_line[64], gus_line[64];
		if (plan.sb_hdma > 0) {
			snprintf(sb_line, sizeof(sb_line), "SET BLASTER=A220 I%d D%d H%d P330 T%d\r\n",
			         plan.sb_irq, plan.sb_dma, plan.sb_hdma, sb_t);
		} else {
			snprintf(sb_line, sizeof(sb_line), "SET BLASTER=A220 I%d D%d P330 T%d\r\n",
			         plan.sb_irq, plan.sb_dma, sb_t);
		}
		snprintf(sbsetup_line, sizeof(sbsetup_line), "Z:\\SBSETUP.COM %d %d %d %d\r\n",
		         plan.sb_irq, plan.sb_dma, plan.sb_hdma, sb_sbp);
		snprintf(gus_line, sizeof(gus_line), "SET ULTRASND=240,3,3,%d,%d\r\n", gus_irq, gus_irq);

		// Generate exact per-game AUTOEXEC.BAT with genuine Z:\ DOSBox tools!
		const char *lh_pfx = use_umb ? "LH " : "";
		std::string autoexec =
			"@ECHO OFF\r\n"
			"SET COPYCMD=/Y\r\n"
			"SET TEMP=C:\\" + tmp_dir + "\r\n"
			"SET TMP=C:\\" + tmp_dir + "\r\n"
			"C:\\" + dos_dir + "\\SUBST.EXE Z: C:\\" + z_dir + "\r\n";
		if (!plan.mount_b_subdir.empty()) {
			std::string b_target = "C:\\";
			if (plan.mount_b_subdir != ".") {
				std::string bs = plan.mount_b_subdir;
				for (size_t k = 0; k < bs.size(); k++) if (bs[k] == '/') bs[k] = '\\';
				b_target += bs;
			}
			autoexec += "C:\\" + dos_dir + "\\SUBST.EXE B: " + b_target + "\r\n";
		}
		for (size_t i = 0; i < plan.mount_subst_drives.size(); i++) {
			char dl = plan.mount_subst_drives[i].first;
			if (has_cd && dl == (plan.cd_drive_letter ? plan.cd_drive_letter : 'D')) continue;
			std::string d_target = "C:\\";
			if (plan.mount_subst_drives[i].second != ".") {
				std::string ds = plan.mount_subst_drives[i].second;
				for (size_t k = 0; k < ds.size(); k++) if (ds[k] == '/') ds[k] = '\\';
				d_target += ds;
			}
			char ddrv[4] = { dl, ':', ' ', 0 };
			autoexec += "C:\\" + dos_dir + "\\SUBST.EXE " + std::string(ddrv) + d_target + "\r\n";
		}
		autoexec += include_gus
			? ("SET PATH=C:\\;Z:\\;C:\\" + dos_dir + ";C:\\" + drv_dir + ";C:\\ULTRASND\r\n")
			: ("SET PATH=C:\\;Z:\\;C:\\" + dos_dir + ";C:\\" + drv_dir + "\r\n");
		// Load MSCDEX first so it claims the 32 KB B000-B7FF UMB block cleanly (0 B conventional!)
		if (has_cd) {
			char cd_drv[2] = { plan.cd_drive_letter ? plan.cd_drive_letter : 'D', 0 };
			const char *ems_flag = use_ems ? " /E" : "";
			(void)use_mscdex;
			autoexec += std::string(lh_pfx) + "C:\\" + dos_dir + "\\MSCDEX.EXE /D:MSCD001 /L:" + cd_drv + ems_flag + " /M:8 >NUL\r\n";
		}
		autoexec += std::string(lh_pfx) + "Z:\\EXOSH.COM\r\n";
		autoexec += std::string(lh_pfx) + "Z:\\R200FIX.COM\r\n";

		if (plan.sbtype != "none") {
			autoexec += sb_line;
			autoexec += sbsetup_line;
		}
		if (include_gus) {
			autoexec += gus_line;
			autoexec += "SET ULTRADIR=C:\\ULTRASND\r\n";
			autoexec += "IF EXIST C:\\ULTRASND\\ULTRINIT.EXE C:\\ULTRASND\\ULTRINIT.EXE -ej >NUL\r\n";
		}
		autoexec += "IF EXIST C:\\" + drv_dir + "\\CTMOUSE.EXE " + std::string(lh_pfx) + "C:\\" + drv_dir + "\\CTMOUSE.EXE /P /R2 >NUL\r\n";
		if (!plan.dos_ver.empty()) {
			autoexec += "Z:\\VER.COM SET " + plan.dos_ver + "\r\n";
		}
		if (!plan.cycles.empty() && plan.cycles != "auto" && plan.cycles != "max") {
			autoexec += "Z:\\CYCLES.COM " + plan.cycles + "\r\n";
		}
		if (plan.mididevice == "mt32" || plan.mididevice == "fluidsynth") {
			autoexec += "Z:\\CONFIG.COM -set \"mididevice=" + plan.mididevice + "\"\r\n";
		}

		if (plan.found_conf && !plan.autoexec.empty()) {
			for (size_t i = 0; i < plan.autoexec.size(); i++) {
				autoexec += plan.autoexec[i] + "\r\n";
			}
		} else {
			// Zero-config fallback when !dos/<ShortDir>/dosbox.conf is absent
			if (has_run_bat) {
				autoexec += "CALL RUN.BAT\r\n";
			} else if (root_exes.size() == 1) {
				autoexec += root_exes[0] + "\r\n";
			} else {
				autoexec += "DIR /W\r\n";
			}
		}

		DFinProgCtx fprog = { progress_cb, short_name.c_str() };
		if (progress_cb) {
			progress_cb(NULL, NULL, 0, 0);
			progress_cb("Finalizing C: VHD", short_name.c_str(), 1, 100);
		}
		if (!vhd.add_file("CONFIG.SYS", config_sys.data(), (uint32_t)config_sys.size()) ||
		    !vhd.add_file("AUTOEXEC.BAT", autoexec.data(), (uint32_t)autoexec.size()) ||
		    !vhd.finalize(d_fin_prog_cb, &fprog)) {
			vhd.close_abort(); unlink(c_vhd_tmp.c_str());
			snprintf(out->error, sizeof(out->error), "VHD finalize failed: %s", vhd.last_error().c_str());
			return false;
		}
		rename(c_vhd_tmp.c_str(), c_vhd_path.c_str());
	}

	if (progress_cb) progress_cb(NULL, NULL, 0, 0);

	// 7. Populate result & save state
	snprintf(out->short_name, sizeof(out->short_name), "%s", short_name.c_str());
	snprintf(out->game_cache_dir, sizeof(out->game_cache_dir), "%s", game_cache_dir.c_str());
	snprintf(out->source_zip_path, sizeof(out->source_zip_path), "%s", zip_path);
	snprintf(out->c_vhd_path, sizeof(out->c_vhd_path), "%s", c_vhd_path.c_str());
	out->cd_count = 0;
	for (size_t i = 0; i < ordered_cds.size() && i < EXODOS_MAX_DISCS; i++) {
		snprintf(out->cd_paths[i], sizeof(out->cd_paths[i]), "%s", ordered_cds[i].c_str());
		out->cd_count++;
	}
	out->floppy_count = 0;
	for (size_t i = 0; i < ordered_fdds.size() && i < EXODOS_MAX_DISCS; i++) {
		snprintf(out->floppy_paths[i], sizeof(out->floppy_paths[i]), "%s", ordered_fdds[i].c_str());
		out->floppy_count++;
	}
	snprintf(out->machine, sizeof(out->machine), "%s", plan.machine.c_str());
	out->memsize_mb = plan.memsize_mb;
	snprintf(out->cycles, sizeof(out->cycles), "%s", plan.cycles.c_str());
	snprintf(out->sbtype, sizeof(out->sbtype), "%s", plan.sbtype.c_str());
	out->sb_irq = plan.sb_irq;
	out->sb_dma = plan.sb_dma;
	out->sb_hdma = plan.sb_hdma;
	out->gus_enabled = include_gus;
	out->gus_irq = gus_irq;
	snprintf(out->mididevice, sizeof(out->mididevice), "%s", plan.mididevice.c_str());
	out->ems_enabled = plan.ems_enabled;
	out->xms_enabled = plan.xms_enabled;
	out->umb_enabled = plan.umb_enabled;
	snprintf(out->dos_ver, sizeof(out->dos_ver), "%s", plan.dos_ver.c_str());
	out->is_fat16 = used_fat16;
	out->boot_hdd_img = plan.boot_hdd_mode;
	out->boot_floppy = plan.boot_floppy_mode;
	out->cached = false;
	out->ok = true;

	d_save_cache_state(state_file, zip_size, zip_mtime, *out);
	return true;
}

// -----------------------------------------------------------------------------
// On-Demand Lazy Disc Extraction (Ctrl+F4 / Z:\IMGMOUNT for eXoDOS & eXoWin3x)
// -----------------------------------------------------------------------------

static void d_collect_cue_refs(const std::string &cue_path, std::vector<std::string> &refs_out)
{
	std::ifstream in(cue_path.c_str());
	if (!in.is_open()) return;
	std::string ln;
	while (std::getline(in, ln)) {
		std::string tr = d_trim(ln);
		if (d_starts_with_ci(tr, "FILE ")) {
			std::string ref;
			size_t q1 = tr.find('"');
			size_t q2 = (q1 != std::string::npos) ? tr.find('"', q1 + 1) : std::string::npos;
			if (q1 != std::string::npos && q2 != std::string::npos) {
				ref = tr.substr(q1 + 1, q2 - q1 - 1);
			} else {
				std::string rest = d_trim(tr.substr(5));
				size_t sp = rest.find_first_of(" \t");
				ref = (sp != std::string::npos) ? rest.substr(0, sp) : rest;
			}
			std::string b = d_basename(ref);
			if (!b.empty()) refs_out.push_back(b);
		}
	}
}

bool exodos_ensure_cd_extracted(const char *cd_path,
                                const char *game_cache_dir,
                                const char *source_zip_path,
                                exodos_progress_fn progress_cb,
                                char *err_buf,
                                size_t err_buf_sz)
{
	if (err_buf && err_buf_sz) err_buf[0] = 0;
	if (!cd_path || !cd_path[0]) return true;

	std::string target = cd_path;
	std::string cd_dir = d_dirname(target);
	if (cd_dir.empty() && game_cache_dir && game_cache_dir[0]) {
		cd_dir = std::string(game_cache_dir) + "/cd";
	}
	std::string base = d_basename(target);
	bool is_cue = d_ends_with_ci(target, ".cue");
	bool is_ccd = d_ends_with_ci(target, ".ccd");

	// Check which files are missing (primary disc + any .cue/.ccd track files)
	std::set<std::string> needed_low;
	if (!d_file_exists(target)) {
		needed_low.insert(d_lower(base));
	}
	if (is_cue && d_file_exists(target)) {
		std::vector<std::string> refs;
		d_collect_cue_refs(target, refs);
		for (size_t i = 0; i < refs.size(); i++) {
			std::string hit = d_find_child_ci(cd_dir, refs[i]);
			if (hit.empty() || !d_file_exists(hit)) needed_low.insert(d_lower(refs[i]));
		}
	}
	if (is_ccd && base.size() > 4) {
		std::string stem = base.substr(0, base.size() - 4);
		const char *exts[3] = { ".img", ".bin", ".sub" };
		for (int e = 0; e < 3; e++) {
			std::string cand = stem + exts[e];
			std::string hit = d_find_child_ci(cd_dir, cand);
			if (hit.empty() || !d_file_exists(hit)) needed_low.insert(d_lower(cand));
		}
	}

	// Fast path: everything already extracted on disk!
	if (needed_low.empty()) return true;

	if (!source_zip_path || !source_zip_path[0] || !d_file_exists(source_zip_path)) {
		if (err_buf) snprintf(err_buf, err_buf_sz, "Source ZIP unavailable for lazy disc: %s", base.c_str());
		return false;
	}

	d_mkdir_p(cd_dir);
	mz_zip_archive z;
	memset(&z, 0, sizeof(z));
	if (!mz_zip_reader_init_file(&z, source_zip_path, 0)) {
		if (err_buf) snprintf(err_buf, err_buf_sz, "Cannot open source ZIP: %s", source_zip_path);
		return false;
	}
	mz_uint n = mz_zip_reader_get_num_files(&z);

	// If the .cue itself was missing, extract it first so we can discover its track files
	if (is_cue && needed_low.count(d_lower(base))) {
		for (mz_uint i = 0; i < n; i++) {
			mz_zip_archive_file_stat st;
			if (!mz_zip_reader_file_stat(&z, i, &st) || mz_zip_reader_is_file_a_directory(&z, i)) continue;
			if (strcasecmp(d_basename(st.m_filename).c_str(), base.c_str()) == 0) {
				if (exo_extract_zip_entry_fast(&z, source_zip_path, i, target.c_str(), NULL, 0, NULL, NULL, NULL)) {
					needed_low.erase(d_lower(base));
					std::vector<std::string> refs;
					d_collect_cue_refs(target, refs);
					for (size_t r = 0; r < refs.size(); r++) {
						std::string hit = d_find_child_ci(cd_dir, refs[r]);
						if (hit.empty() || !d_file_exists(hit)) needed_low.insert(d_lower(refs[r]));
					}
				}
				break;
			}
		}
	}

	// Find all remaining needed ZIP entries and sum their sizes for accurate progress bar
	struct LazyJob { mz_uint idx; std::string dst; std::string label; uint64_t size; };
	std::vector<LazyJob> jobs;
	uint64_t total_b = 0;
	for (mz_uint i = 0; i < n && !needed_low.empty(); i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&z, i, &st) || mz_zip_reader_is_file_a_directory(&z, i)) continue;
		std::string b = d_basename(st.m_filename);
		std::string bl = d_lower(b);
		if (needed_low.count(bl)) {
			LazyJob j;
			j.idx = i;
			j.label = b;
			j.dst = (bl == d_lower(base)) ? target : (cd_dir + "/" + b);
			j.size = st.m_uncomp_size;
			jobs.push_back(j);
			total_b += st.m_uncomp_size;
			needed_low.erase(bl);
		}
	}

	uint64_t done_b = 0;
	if (!jobs.empty() && progress_cb) {
		progress_cb(NULL, NULL, 0, 0);
		progress_cb("Extracting Disc", base.c_str(), 1, 100);
	}

	bool ok = true;
	for (size_t i = 0; i < jobs.size(); i++) {
		if (!exo_extract_zip_entry_fast(&z, source_zip_path, jobs[i].idx, jobs[i].dst.c_str(),
		                                &done_b, total_b, progress_cb,
		                                "Extracting Disc", jobs[i].label.c_str())) {
			ok = false;
			if (err_buf) snprintf(err_buf, err_buf_sz, "Failed extracting %s", jobs[i].label.c_str());
			break;
		}
	}

	mz_zip_reader_end(&z);
	if (!jobs.empty() && progress_cb) progress_cb(NULL, NULL, 0, 0);

	if (ok && is_cue && d_file_exists(target)) {
		d_normalize_cue(target, cd_dir);
	}
	if (ok && !d_file_exists(target)) {
		if (err_buf) snprintf(err_buf, err_buf_sz, "Disc image not found in ZIP: %s", base.c_str());
		return false;
	}
	return ok;
}

// -----------------------------------------------------------------------------
// Live ATA 0xFA "@EXO:" Hypercall Dispatcher (shared between MiSTer & QEMU!)
// -----------------------------------------------------------------------------

static std::string resolve_media_file(const std::string &req,
                                      const std::string &game_cache_dir,
                                      const char *source_zip_path,
                                      bool prefer_floppy,
                                      bool eager_extract = true)
{
	std::string base = d_basename(req);
	if (base.empty()) return "";

	// 1. Check already-extracted cache subdirs (cd/, floppy/, root)
	const char *order[3] = {
		prefer_floppy ? "floppy" : "cd",
		prefer_floppy ? "cd" : "floppy",
		""
	};
	for (int i = 0; i < 3; i++) {
		std::string dir = order[i][0] ? (game_cache_dir + "/" + order[i]) : game_cache_dir;
		std::string hit = d_find_child_ci(dir, base);
		if (!hit.empty() && d_file_exists(hit)) {
			if (eager_extract && !prefer_floppy) {
				if (d_ends_with_ci(hit, ".cue") || d_ends_with_ci(hit, ".ccd")) {
					exodos_ensure_cd_extracted(hit.c_str(), game_cache_dir.c_str(), source_zip_path, NULL, NULL, 0);
				} else {
					hit = d_wrap_raw2352_cue(hit, d_dirname(hit));
				}
			}
			return hit;
		}
	}

	// 2. Locate in source_zip_path (extract immediately if eager_extract, else return lazy target path)
	if (source_zip_path && source_zip_path[0] && d_file_exists(source_zip_path)) {
		mz_zip_archive z;
		memset(&z, 0, sizeof(z));
		if (mz_zip_reader_init_file(&z, source_zip_path, 0)) {
			mz_uint n = mz_zip_reader_get_num_files(&z);
			for (mz_uint i = 0; i < n; i++) {
				mz_zip_archive_file_stat st;
				if (!mz_zip_reader_file_stat(&z, i, &st)) continue;
				if (mz_zip_reader_is_file_a_directory(&z, i)) continue;
				if (strcasecmp(d_basename(st.m_filename).c_str(), base.c_str()) == 0) {
					std::string dst_dir = game_cache_dir + (prefer_floppy ? "/floppy" : "/cd");
					d_mkdir_p(dst_dir);
					std::string dst = dst_dir + "/" + d_basename(st.m_filename);
					if (!eager_extract) {
						mz_zip_reader_end(&z);
						return dst;
					}
					bool ok = exo_extract_zip_entry_fast(&z, source_zip_path, i, dst.c_str(), NULL, 0, NULL, NULL, NULL);
					mz_zip_reader_end(&z);
					if (ok) {
						if (!prefer_floppy) {
							if (d_ends_with_ci(dst, ".cue") || d_ends_with_ci(dst, ".ccd")) {
								exodos_ensure_cd_extracted(dst.c_str(), game_cache_dir.c_str(), source_zip_path, NULL, NULL, 0);
							} else {
								dst = d_wrap_raw2352_cue(dst, dst_dir);
							}
						}
						return dst;
					}
					return "";
				}
			}
			mz_zip_reader_end(&z);
		}
	}
	return "";
}

bool exodos_handle_hypercall(const char *pkt,
                             const char *game_cache_dir,
                             const char *source_zip_path,
                             const exo_hypercall_ops_t *ops,
                             char *err_buf,
                             size_t err_buf_sz)
{
	if (err_buf && err_buf_sz) err_buf[0] = 0;
	if (!pkt || strncmp(pkt, "@EXO:", 5) != 0) {
		if (err_buf) snprintf(err_buf, err_buf_sz, "Not an @EXO: packet");
		return false;
	}

	std::string body = d_trim(pkt + 5);
	std::vector<std::string> args = d_split_args_quoted(body);
	if (args.empty()) return true;
	std::string verb = d_upper(args[0]);
	std::string gdir = game_cache_dir ? game_cache_dir : "";

	if (verb == "IMGMOUNT") {
		if (args.size() < 3) return false;
		std::string drv = d_lower(args[1]);
		std::string mtype;
		std::vector<std::string> files;
		for (size_t i = 2; i < args.size(); i++) {
			if (!args[i].empty() && args[i][0] == '-') {
				std::string fl = d_lower(args[i]);
				if (fl == "-t" && i + 1 < args.size()) mtype = d_lower(args[++i]);
				else if (fl == "-fs" || fl == "-ide" || fl == "-size") { if (i + 1 < args.size()) i++; }
				continue;
			}
			files.push_back(args[i]);
		}
		bool is_fdd = (drv == "a" || drv == "b" || drv == "0" || drv == "1" || mtype == "floppy");
		int drvnum = 4; // default IDE 1-0 (CD0)
		if (drv == "a" || drv == "0") drvnum = 0;
		else if (drv == "b" || drv == "1") drvnum = 1;
		else if (drv == "c" || drv == "2") drvnum = 2;
		else if (drv == "e") drvnum = 5;
		else drvnum = 4;

		std::vector<std::string> resolved;
		for (size_t i = 0; i < files.size(); i++) {
			std::string h = resolve_media_file(files[i], gdir, source_zip_path, is_fdd, (i == 0));
			if (!h.empty()) resolved.push_back(h);
		}
		if (resolved.empty()) {
			if (err_buf) snprintf(err_buf, err_buf_sz, "IMGMOUNT: media not found");
			return false;
		}
		if (ops && ops->set_disc_queue) {
			std::vector<const char *> ptrs;
			for (size_t i = 0; i < resolved.size(); i++) ptrs.push_back(resolved[i].c_str());
			ops->set_disc_queue(ops->opaque, is_fdd, ptrs.data(), (int)ptrs.size());
		}
		if (ops && ops->mount_image) {
			return ops->mount_image(ops->opaque, drvnum, resolved[0].c_str());
		}
		return true;
	}

	if (verb == "MOUNT") {
		if (args.size() < 2) return true;
		if (d_lower(args[1]) == "-u") {
			// Unmount drive
			std::string drv = (args.size() >= 3) ? d_lower(args[2]) : "";
			int drvnum = (drv == "a") ? 0 : (drv == "b") ? 1 : (drv == "d") ? 4 : (drv == "e") ? 5 : -1;
			if (drvnum >= 0 && ops && ops->mount_image) ops->mount_image(ops->opaque, drvnum, "");
			return true;
		}
		if (args.size() < 3) return true;
		std::string drv = d_lower(args[1]);
		std::string src = args[2];
		std::string mtype = "dir";
		std::string mlabel = "EXOMOUNT";
		for (size_t i = 3; i < args.size(); i++) {
			std::string fl = d_lower(args[i]);
			if (fl == "-t" && i + 1 < args.size()) mtype = d_lower(args[++i]);
			else if (fl == "-label" && i + 1 < args.size()) mlabel = args[++i];
		}

		// Extract target subdir from source_zip if requested live
		if ((mtype == "floppy" || mtype == "cdrom") && !gdir.empty()) {
			bool is_fdd = (mtype == "floppy" || drv == "a" || drv == "b");
			std::string stage = gdir + (is_fdd ? "/floppy/_live_mount_" : "/cd/_live_mount_") + drv;
			// Check pre-staged _mount_a / _mount_d first
			std::string pre = gdir + (is_fdd ? "/floppy/mount_a.img" : "/cd/mount_d.iso");
			if (d_file_exists(pre) && ops && ops->mount_image) {
				return ops->mount_image(ops->opaque, is_fdd ? (drv == "b" ? 1 : 0) : (drv == "e" ? 5 : 4), pre.c_str());
			}
			// Otherwise unpack matching subdir from source_zip on-the-fly
			if (source_zip_path && source_zip_path[0] && d_file_exists(source_zip_path)) {
				std::string norm_src = src;
				for (size_t i = 0; i < norm_src.size(); i++) if (norm_src[i] == '\\') norm_src[i] = '/';
				while (!norm_src.empty() && norm_src.back() == '/') norm_src.pop_back();
				std::string tail = d_basename(norm_src);
				mz_zip_archive z;
				memset(&z, 0, sizeof(z));
				int copied = 0;
				if (mz_zip_reader_init_file(&z, source_zip_path, 0)) {
					d_rm_rf(stage);
					d_mkdir_p(stage);
					mz_uint n = mz_zip_reader_get_num_files(&z);
					std::string needle = "/" + d_lower(tail) + "/";
					for (mz_uint i = 0; i < n; i++) {
						mz_zip_archive_file_stat st;
						if (!mz_zip_reader_file_stat(&z, i, &st)) continue;
						if (mz_zip_reader_is_file_a_directory(&z, i)) continue;
						std::string fn = st.m_filename;
						for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';
						std::string fnl = "/" + d_lower(fn);
						size_t pos = fnl.find(needle);
						if (pos != std::string::npos) {
							std::string rel = fn.substr(pos + needle.size() - 1);
							std::string dst = stage + "/" + rel;
							d_mkdir_p(d_dirname(dst));
							if (mz_zip_reader_extract_to_file(&z, i, dst.c_str(), 0)) copied++;
						}
					}
					mz_zip_reader_end(&z);
				}
				if (copied > 0) {
					std::string out_img = gdir + (is_fdd ? "/floppy/live_" : "/cd/live_") + drv + (is_fdd ? ".img" : ".iso");
					std::string berr;
					bool ok = is_fdd
						? build_fat12_floppy_from_dir(stage.c_str(), out_img.c_str(), mlabel.c_str(), &berr)
						: build_iso9660_from_dir(stage.c_str(), out_img.c_str(), mlabel.c_str(), &berr);
					if (ok && ops && ops->mount_image) {
						return ops->mount_image(ops->opaque, is_fdd ? (drv == "b" ? 1 : 0) : (drv == "e" ? 5 : 4), out_img.c_str());
					}
				}
			}
		}
		return true;
	}

	if (verb == "BOOT") {
		char boot_drv = 'a';
		std::vector<std::string> imgs;
		for (size_t i = 1; i < args.size(); i++) {
			if (d_lower(args[i]) == "-l" && i + 1 < args.size()) {
				boot_drv = (char)tolower((unsigned char)args[++i][0]);
			} else if (!args[i].empty() && args[i][0] != '-') {
				imgs.push_back(args[i]);
			}
		}
		if (!imgs.empty()) {
			bool is_fdd = (boot_drv == 'a' || boot_drv == 'b');
			std::vector<std::string> resolved;
			for (size_t i = 0; i < imgs.size(); i++) {
				std::string h = resolve_media_file(imgs[i], gdir, source_zip_path, is_fdd);
				if (!h.empty()) resolved.push_back(h);
			}
			if (!resolved.empty()) {
				if (ops && ops->set_disc_queue) {
					std::vector<const char *> ptrs;
					for (size_t i = 0; i < resolved.size(); i++) ptrs.push_back(resolved[i].c_str());
					ops->set_disc_queue(ops->opaque, is_fdd, ptrs.data(), (int)ptrs.size());
				}
				if (ops && ops->mount_image) {
					ops->mount_image(ops->opaque, is_fdd ? 0 : 2, resolved[0].c_str());
				}
			}
		}
		if (ops && ops->request_boot) ops->request_boot(ops->opaque, boot_drv);
		return true;
	}

	if (verb == "CONFIG") {
		std::string bl = d_lower(body);
		if (bl.find("mididevice=mt32") != std::string::npos) {
			if (ops && ops->set_midi_mode) ops->set_midi_mode(ops->opaque, "mt32");
		} else if (bl.find("mididevice=fluidsynth") != std::string::npos) {
			if (ops && ops->set_midi_mode) ops->set_midi_mode(ops->opaque, "fluidsynth");
		} else if (bl.find("mididevice=default") != std::string::npos || bl.find("mididevice=auto") != std::string::npos) {
			if (ops && ops->set_midi_mode) ops->set_midi_mode(ops->opaque, "default");
		}
		size_t cp = bl.find("cycles=");
		if (cp != std::string::npos && ops && ops->set_cycles) {
			std::string cv = d_trim(bl.substr(cp + 7));
			size_t q = cv.find('"');
			if (q != std::string::npos) cv = cv.substr(0, q);
			ops->set_cycles(ops->opaque, cv.c_str());
		}
		return true;
	}

	if (verb == "CYCLES") {
		if (args.size() >= 2 && ops && ops->set_cycles) {
			ops->set_cycles(ops->opaque, d_trim(body.substr(6)).c_str());
		}
		return true;
	}

	if (verb == "MIXER") {
		return true; // Local SB16 mixer already programmed by Z:\MIXER.COM
	}

	if (verb == "EXIT") {
		if (ops && ops->request_exit) ops->request_exit(ops->opaque);
		return true;
	}

	return true;
}

// -----------------------------------------------------------------------------
// Optional standalone CLI for macOS/Linux ao486-sandbox & unit testing
// -----------------------------------------------------------------------------
#ifdef EXODOS_STANDALONE

static void d_cli_progress(const char *title, const char *detail, int cur, int max)
{
	if (!title) return;
	fprintf(stderr, "\r[%s] %s (%d/%d)   ", title, detail ? detail : "", cur, max);
	fflush(stderr);
}

static void d_print_json_str(const char *s)
{
	putchar('"');
	for (const char *p = s; *p; p++) {
		if (*p == '"' || *p == '\\') { putchar('\\'); putchar(*p); }
		else if ((unsigned char)*p >= 0x20) putchar(*p);
	}
	putchar('"');
}

int main(int argc, char **argv)
{
	const char *zip_path = NULL;
	const char *base_zip = NULL;
	const char *cache_dir = NULL;
	const char *conf_dir = NULL;
	const char *ensure_cd = NULL;
	uint32_t cache_gb = 32;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--zip") && i + 1 < argc) zip_path = argv[++i];
		else if (!strcmp(argv[i], "--base") && i + 1 < argc) base_zip = argv[++i];
		else if (!strcmp(argv[i], "--cache") && i + 1 < argc) cache_dir = argv[++i];
		else if (!strcmp(argv[i], "--conf-dir") && i + 1 < argc) conf_dir = argv[++i];
		else if (!strcmp(argv[i], "--ensure-cd") && i + 1 < argc) ensure_cd = argv[++i];
		else if (!strcmp(argv[i], "--cache-gb") && i + 1 < argc) cache_gb = (uint32_t)atoi(argv[++i]);
	}

	if (ensure_cd && zip_path) {
		char err[256] = {};
		bool ok = exodos_ensure_cd_extracted(ensure_cd, cache_dir ? cache_dir : "", zip_path, d_cli_progress, err, sizeof(err));
		fprintf(stderr, "\n");
		printf("{\"ok\":%s,\"error\":", ok ? "true" : "false");
		d_print_json_str(err);
		printf("}\n");
		return ok ? 0 : 1;
	}

	if (!zip_path || !base_zip || !cache_dir) {
		fprintf(stderr, "Usage: exodos_container --zip <game.zip> --base <exodos_base.zip> --cache <dir> [--conf-dir <dir>] [--cache-gb 32]\n");
		return 2;
	}

	exodos_result_t res;
	bool ok = exodos_prepare_zip(zip_path, base_zip, cache_dir, conf_dir, cache_gb, d_cli_progress, &res);
	fprintf(stderr, "\n");

	printf("{\"ok\":%s,\"error\":", ok ? "true" : "false");
	d_print_json_str(res.error);
	printf(",\"short_name\":"); d_print_json_str(res.short_name);
	printf(",\"game_cache_dir\":"); d_print_json_str(res.game_cache_dir);
	printf(",\"c_vhd\":"); d_print_json_str(res.c_vhd_path);
	printf(",\"cds\":[");
	for (int i = 0; i < res.cd_count; i++) {
		if (i > 0) putchar(',');
		d_print_json_str(res.cd_paths[i]);
	}
	printf("],\"floppies\":[");
	for (int i = 0; i < res.floppy_count; i++) {
		if (i > 0) putchar(',');
		d_print_json_str(res.floppy_paths[i]);
	}
	printf("],\"machine\":"); d_print_json_str(res.machine);
	printf(",\"memsize_mb\":%d,\"cycles\":", res.memsize_mb); d_print_json_str(res.cycles);
	printf(",\"sbtype\":"); d_print_json_str(res.sbtype);
	printf(",\"sb_irq\":%d,\"sb_dma\":%d,\"sb_hdma\":%d,\"gus\":%s,\"gus_irq\":%d,\"mididevice\":",
	       res.sb_irq, res.sb_dma, res.sb_hdma, res.gus_enabled ? "true" : "false", res.gus_irq);
	d_print_json_str(res.mididevice);
	printf(",\"ems\":%s,\"xms\":%s,\"umb\":%s,\"is_fat16\":%s,\"boot_hdd\":%s,\"boot_floppy\":%s,\"cached\":%s}\n",
	       res.ems_enabled ? "true" : "false", res.xms_enabled ? "true" : "false",
	       res.umb_enabled ? "true" : "false", res.is_fat16 ? "true" : "false",
	       res.boot_hdd_img ? "true" : "false", res.boot_floppy ? "true" : "false",
	       res.cached ? "true" : "false");
	return ok ? 0 : 1;
}

#endif // EXODOS_STANDALONE
