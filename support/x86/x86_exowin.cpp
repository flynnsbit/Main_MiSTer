#include "x86_exowin.h"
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

static std::string to_lower(const std::string &s)
{
	std::string r = s;
	for (size_t i = 0; i < r.size(); i++) r[i] = (char)tolower((unsigned char)r[i]);
	return r;
}

static std::string to_upper(const std::string &s)
{
	std::string r = s;
	for (size_t i = 0; i < r.size(); i++) r[i] = (char)toupper((unsigned char)r[i]);
	return r;
}

static std::string trim(const std::string &s)
{
	size_t a = 0;
	while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
	size_t b = s.size();
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
	return s.substr(a, b - a);
}

static bool ends_with_ci(const std::string &s, const char *suffix)
{
	size_t sl = strlen(suffix);
	if (s.size() < sl) return false;
	return strcasecmp(s.c_str() + s.size() - sl, suffix) == 0;
}

static bool starts_with_ci(const std::string &s, const char *prefix)
{
	size_t pl = strlen(prefix);
	if (s.size() < pl) return false;
	return strncasecmp(s.c_str(), prefix, pl) == 0;
}

static std::string basename_str(const std::string &p)
{
	size_t s = p.find_last_of("/\\");
	return (s == std::string::npos) ? p : p.substr(s + 1);
}

static std::string dirname_str(const std::string &p)
{
	size_t s = p.find_last_of("/\\");
	return (s == std::string::npos) ? "." : p.substr(0, s);
}

static bool mkdir_p(const std::string &path)
{
	if (path.empty()) return false;
	std::string cur;
	for (size_t i = 0; i < path.size(); i++) {
		cur.push_back(path[i]);
		if (path[i] == '/' && cur.size() > 1) {
			mkdir(cur.c_str(), 0755);
		}
	}
	if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) {
		struct stat st;
		if (stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
	}
	return true;
}

static bool file_exists_stat(const std::string &p, uint64_t *size_out = NULL, int64_t *mtime_out = NULL)
{
	struct stat st;
	if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
	if (size_out) *size_out = (uint64_t)st.st_size;
	if (mtime_out) *mtime_out = (int64_t)st.st_mtime;
	return true;
}

static bool rm_rf_dir(const std::string &dir)
{
	DIR *d = opendir(dir.c_str());
	if (!d) return false;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		std::string child = dir + "/" + de->d_name;
		struct stat st;
		if (lstat(child.c_str(), &st) == 0) {
			if (S_ISDIR(st.st_mode)) rm_rf_dir(child);
			else unlink(child.c_str());
		}
	}
	closedir(d);
	return rmdir(dir.c_str()) == 0;
}

static uint64_t dir_size_bytes(const std::string &dir)
{
	DIR *d = opendir(dir.c_str());
	if (!d) return 0;
	uint64_t total = 0;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		std::string child = dir + "/" + de->d_name;
		struct stat st;
		if (lstat(child.c_str(), &st) == 0) {
			if (S_ISDIR(st.st_mode)) total += dir_size_bytes(child);
			else if (S_ISREG(st.st_mode)) total += (uint64_t)st.st_size;
		}
	}
	closedir(d);
	return total;
}

// Case-insensitive directory entry lookup (single path segment)
static std::string find_child_ci(const std::string &parent, const std::string &name)
{
	DIR *d = opendir(parent.c_str());
	if (!d) return "";
	std::string res;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (strcasecmp(de->d_name, name.c_str()) == 0) {
			res = parent + "/" + de->d_name;
			break;
		}
	}
	closedir(d);
	return res;
}

// -----------------------------------------------------------------------------
// DOSBox dosbox.conf parser
// -----------------------------------------------------------------------------

struct DosboxPlan {
	bool found_conf;
	int memsize_mb;
	bool boot_hdd_mode;
	std::string boot_hdd_img;            // basename or relpath for `imgmount c ...`
	std::vector<std::string> cd_refs;    // ordered disc basenames from `imgmount d ...`
	std::string subst_d_folder;          // if `mount d <folder>` (folder-as-CD)
	std::string floppy_ref;              // if `imgmount a ...`
	std::vector<std::string> autoexec;   // translated commands after mounts
};

static std::vector<std::string> split_args_quoted(const std::string &line)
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

static std::string find_dosbox_conf(const std::string &zip_path,
                                    const std::string &short_name,
                                    const char *conf_search_dir)
{
	std::vector<std::string> roots;
	std::string zdir = dirname_str(zip_path);
	roots.push_back(zdir);
	roots.push_back(dirname_str(zdir));
	if (conf_search_dir && conf_search_dir[0]) roots.push_back(conf_search_dir);

	for (size_t i = 0; i < roots.size(); i++) {
		std::string w3x = find_child_ci(roots[i], "!win3x");
		if (w3x.empty()) continue;
		std::string gdir = find_child_ci(w3x, short_name);
		if (gdir.empty()) continue;
		std::string conf = find_child_ci(gdir, "dosbox.conf");
		if (!conf.empty() && file_exists_stat(conf)) return conf;
	}
	return "";
}

// Patch eXoWin3x's 16-bit NE RUNEXIT.EXE in-memory to skip only USER.ExitWindows(0,0).
// Why we MUST keep `win runexit <app>` intact instead of stripping `runexit`:
//   1. When WIN.COM launches a path-qualified app (`win c:\gadget\gadget.exe`), KRNL386.EXE
//      changes the DOS working directory to the EXE's folder (`C:\GADGET`), breaking CWD-relative
//      CD games like Gadget (`d: ; cd data ; win runexit c:\gadget\gadget.exe`). Bare `runexit`
//      preserves the exact DOS CWD (`D:\DATA`) across WinExec().
//   2. On fast 85 MHz z486 silicon, stub launchers like Sierra's AUTORUN.EXE (3-D Ultra Pinball)
//      spawn the real game off CD-ROM and exit immediately, causing stock RUNEXIT.EXE to call
//      USER.7 ExitWindows(0,0) prematurely and kill Win3.1 back to C:\>.
// Patching `6A 00` -> `EB 09` (`jmp short +9`) right before `push 0; push 0; push 0; call far USER.7`
// skips ExitWindows(0,0) cleanly straight onto `leave; xor ax, ax` without disturbing the NE reloc!
static void patch_runexit_no_exitwindows(std::vector<uint8_t> &data)
{
	static const uint8_t kSig[16] = {
		0x75, 0xE8,                   // jnz wait_loop
		0x6A, 0x00,                   // push 0
		0x6A, 0x00,                   // push 0
		0x6A, 0x00,                   // push 0
		0x9A, 0xFF, 0xFF, 0x00, 0x00, // call far USER.7 (ExitWindows)
		0xC9,                         // leave
		0x31, 0xC0                    // xor ax, ax
	};
	if (data.size() < 0x490) return;
	auto it = std::search(data.begin(), data.end(), kSig, kSig + sizeof(kSig));
	if (it != data.end()) {
		size_t pos = (size_t)(it - data.begin());
		data[pos + 2] = 0xEB; // jmp short +9 -> lands cleanly on 0xC9 (leave)
		data[pos + 3] = 0x09;
		printf("EXOWIN: Patched RUNEXIT.EXE ExitWindows jump at 0x%zx (preserving DOS CWD)\n", pos + 2);
	}
}

static void parse_dosbox_conf(const std::string &conf_path, const std::string &short_name, DosboxPlan &plan)
{
	plan.found_conf = false;
	plan.memsize_mb = 0;
	plan.boot_hdd_mode = false;
	plan.boot_hdd_img.clear();
	plan.cd_refs.clear();
	plan.subst_d_folder.clear();
	plan.floppy_ref.clear();
	plan.autoexec.clear();

	std::ifstream in(conf_path.c_str());
	if (!in.is_open()) return;
	plan.found_conf = true;

	std::string section;
	std::string line;
	while (std::getline(in, line)) {
		std::string s = trim(line);
		if (s.empty() || s[0] == '#') continue;
		if (s.front() == '[' && s.back() == ']') {
			section = to_lower(s.substr(1, s.size() - 2));
			continue;
		}
		if (section == "dosbox") {
			size_t eq = s.find('=');
			if (eq != std::string::npos) {
				std::string k = to_lower(trim(s.substr(0, eq)));
				std::string v = trim(s.substr(eq + 1));
				if (k == "memsize") plan.memsize_mb = atoi(v.c_str());
			}
			continue;
		}
		if (section != "autoexec") continue;

		std::string cmd = s;
		if (!cmd.empty() && cmd[0] == '@') cmd = trim(cmd.substr(1));
		if (cmd.empty()) continue;

		std::vector<std::string> args = split_args_quoted(cmd);
		if (args.empty()) continue;
		std::string kw = to_lower(args[0]);

		if (kw == "imgmount" && args.size() >= 3) {
			std::string drv = to_lower(args[1]);
			std::vector<std::string> files;
			for (size_t i = 2; i < args.size(); i++) {
				if (!args[i].empty() && args[i][0] == '-') {
					// Skip flag and its argument (-t cdrom, -fs iso, -ide 2m, -size ...)
					if (to_lower(args[i]) == "-t" || to_lower(args[i]) == "-fs" ||
					    to_lower(args[i]) == "-ide" || to_lower(args[i]) == "-size") {
						i++;
					}
					continue;
				}
				files.push_back(args[i]);
			}
			if (drv == "c" || drv == "2") {
				if (!files.empty()) {
					plan.boot_hdd_mode = true;
					plan.boot_hdd_img = basename_str(files[0]);
				}
			} else if (drv == "d") {
				for (size_t i = 0; i < files.size(); i++) {
					plan.cd_refs.push_back(basename_str(files[i]));
				}
			} else if (drv == "a" || drv == "0") {
				if (!files.empty()) plan.floppy_ref = basename_str(files[0]);
			}
			continue;
		}

		if (kw == "mount" && args.size() >= 3) {
			std::string drv = to_lower(args[1]);
			if (drv == "d") {
				// e.g. mount d .\eXoWin3x\ShortName\CD -t cdrom
				std::string src = args[2];
				for (size_t i = 0; i < src.size(); i++) if (src[i] == '/') src[i] = '\\';
				// Strip up to \<short_name>\ to get C:\<rel>
				std::string needle = "\\" + to_lower(short_name) + "\\";
				std::string low_src = to_lower(src);
				size_t pos = low_src.find(needle);
				if (pos != std::string::npos) {
					std::string rel = src.substr(pos + needle.size());
					while (!rel.empty() && rel.back() == '\\') rel.pop_back();
					plan.subst_d_folder = rel.empty() ? "C:\\" : ("C:\\" + rel);
				}
			}
			continue;
		}

		if (kw == "boot") {
			plan.boot_hdd_mode = true;
			continue;
		}

		// Skip DOSBox-only or interactive-stall lines
		if (kw == "exit" || kw == "pause" || kw == "cls" || kw == "cycles" ||
		    kw == "aspect" || kw == "mixer" || kw == "keyb" || kw == "ver" ||
		    kw == "fakeshar" || kw == "fakeshare" || kw == "rem") {
			continue;
		}
		if (kw == "echo" || kw == "echo.") {
			std::string low = to_lower(cmd);
			if (low.find("ctrl-f4") != std::string::npos || low.find("switch cd") != std::string::npos ||
			    low == "echo." || low == "echo off") {
				continue;
			}
		}

		// Rewrite PATH= so Z:\ becomes C:\DOS;C:\DRIVERS while preserving game-specific paths!
		if (starts_with_ci(cmd, "path=") || starts_with_ci(cmd, "path ") || starts_with_ci(cmd, "set path=")) {
			std::string rhs;
			size_t eq = cmd.find('=');
			if (eq != std::string::npos) rhs = cmd.substr(eq + 1);
			else rhs = trim(cmd.substr(4));
			std::string rebuilt = "SET PATH=C:\\;C:\\DOS;C:\\DRIVERS;C:\\WINDOWS";
			std::stringstream ss(rhs);
			std::string tok;
			while (std::getline(ss, tok, ';')) {
				std::string t = trim(tok);
				if (t.empty()) continue;
				std::string tl = to_lower(t);
				if (tl == "z:\\" || tl == "z:" || tl == "c:\\" || tl == "c:" ||
				    tl == "c:\\windows" || tl == "c:\\windows\\" ||
				    tl == "c:\\dos" || tl == "c:\\dos\\" ||
				    tl == "c:\\drivers" || tl == "c:\\drivers\\") {
					continue;
				}
				rebuilt += ";" + t;
			}
			plan.autoexec.push_back(rebuilt);
			continue;
		}

		plan.autoexec.push_back(cmd);
	}
}

// -----------------------------------------------------------------------------
// Real-hardware in-memory transforms
// -----------------------------------------------------------------------------

// Sanitize DOSBox-only `if errorlevel = N` -> `if errorlevel N` for real MS-DOS COMMAND.COM,
// and strip `win runexit <app>` -> `win <app>` so stub launchers don't prematurely close Win3.1.
static std::string sanitize_bat(const std::string &raw)
{
	std::string out;
	out.reserve(raw.size() + 64);
	std::stringstream ss(raw);
	std::string line;
	while (std::getline(ss, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string low = to_lower(line);
		size_t pos = low.find("errorlevel");
		if (pos != std::string::npos) {
			size_t p = pos + 10;
			while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) p++;
			if (p < line.size() && line[p] == '=') {
				line.erase(p, 1);
			}
		}
		out += line + "\r\n";
	}
	return out;
}

// Detect required S3 video card from WINDOWS/SYSTEM.INI [boot] display.drv=
// Returns 1 for S3 Trio64 (s3trio.drv / s3t64.drv), 2 for S3 Vision864 (s3vsnd.drv, default).
static int detect_system_ini_video_card(const std::string &raw)
{
	std::stringstream ss(raw);
	std::string line;
	bool in_boot = false;
	while (std::getline(ss, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string tr = trim(line);
		if (tr.empty() || tr[0] == ';') continue;
		if (tr.front() == '[' && tr.back() == ']') {
			in_boot = (strcasecmp(tr.c_str(), "[boot]") == 0);
			continue;
		}
		if (!in_boot) continue;
		size_t eq = tr.find('=');
		if (eq == std::string::npos) continue;
		std::string key = to_lower(trim(tr.substr(0, eq)));
		if (key == "display.drv") {
			std::string val = to_lower(trim(tr.substr(eq + 1)));
			if (val.find("trio") != std::string::npos ||
			    val.find("s3t64") != std::string::npos ||
			    val.find("764") != std::string::npos) {
				return 1; // S3 Trio64
			}
			return 2; // S3 Vision864
		}
	}
	return 2;
}

// Patch WINDOWS/SYSTEM.INI:
//  1) Disable Roland intelligent-mode IRQ-9 driver (rdmpu401.drv) when SB16 UART MPU-401 is present
//     (z486_MiSTer wires MPU-401 ACK to SB16 IRQ 7 in UART mode, not dedicated IRQ 9).
//  2) Inject MaxPhysPage into [386Enh] when memsize_mb is capped (<= 32).
static std::string patch_system_ini(const std::string &raw, int memsize_mb)
{
	bool need_maxphys = (memsize_mb > 0 && memsize_mb <= 32);
	char hexbuf[32] = {};
	if (need_maxphys) {
		snprintf(hexbuf, sizeof(hexbuf), "MaxPhysPage=%X", memsize_mb * 256);
	}

	std::string out;
	out.reserve(raw.size() + 128);
	std::stringstream ss(raw);
	std::string line;
	bool in_386 = false;
	bool in_drivers = false;
	bool found_386 = false;
	bool wrote_maxphys = false;

	while (std::getline(ss, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string tr = trim(line);
		if (!tr.empty() && tr.front() == '[' && tr.back() == ']') {
			if (in_386 && need_maxphys && !wrote_maxphys) {
				out += std::string(hexbuf) + "\r\n";
				wrote_maxphys = true;
			}
			in_386 = (strcasecmp(tr.c_str(), "[386Enh]") == 0);
			in_drivers = (strcasecmp(tr.c_str(), "[drivers]") == 0);
			if (in_386) found_386 = true;
			out += line + "\r\n";
			continue;
		}
		if (in_drivers) {
			std::string low = to_lower(tr);
			if (low.find("=rdmpu401.drv") != std::string::npos ||
			    low.find("=mpu401.drv") != std::string::npos) {
				out += ";" + line + "\r\n";
				continue;
			}
		}
		if (in_386 && need_maxphys && starts_with_ci(tr, "maxphyspage=")) {
			out += std::string(hexbuf) + "\r\n";
			wrote_maxphys = true;
			continue;
		}
		out += line + "\r\n";
	}
	if (in_386 && need_maxphys && !wrote_maxphys) {
		out += std::string(hexbuf) + "\r\n";
		wrote_maxphys = true;
	}
	if (need_maxphys && !found_386) {
		out += "\r\n[386Enh]\r\n" + std::string(hexbuf) + "\r\n";
	}
	return out;
}

static const char *WING_PROFILES[] = {
	"S3VSND.DRV640x480x8(0,12)v3.10.0.61-5D92-1.0.0.37=ECHGECHGECHGECHGDDFFDDFFDDFFDDFFZZZZZZZZZZZZZZZZDDFFDDFGDDFFDDFF1F",
	"S3VSND.DRV800x600x8(0,12)v3.10.0.61-5D92-1.0.0.37=ECHGECHGECHGECHGDDFFDDFFDDFFDDFFZZZZZZZZZZZZZZZZDDFFDDFGDDFFDDFF1F",
	"S3VSND.DRV1024x768x8(0,12)v3.10.0.61-5D92-1.0.0.37=ECHGECHGECHGECHGDDFFDDFFDDFFDDFFZZZZZZZZZZZZZZZZDDFFDDFGDDFFDDFF1F",
	"S3VSND.DRV640x480x16(2,12)v3.10.0.61-5D92-1.0.0.37N=ZZICZZIHZZIHZZIHZZDGZZGGZZGGZZGGZZZZZZZZZZZZZZZZZZIHZZIHZZGGZZGH0F",
	"S3VSND.DRV800x600x16(2,12)v3.10.0.61-5D92-1.0.0.37N=ZZICZZIHZZIHZZIHZZDGZZGGZZGGZZGGZZZZZZZZZZZZZZZZZZIHZZIHZZGGZZGH0F",
	"S3VSND.DRV640x480x32(12,12)v3.10.0.61-5D92-1.0.0.37N=ZZIHZZIHZZIHZZIHZZGGZZGGZZGGZZGGZZZZZZZZZZZZZZZZZZIGZZIHZZGHZZGH0U",
	"S3VSND.DRV640x480x8(0,12)v3.10.0.61-4126-1.0.0.37=ECHGECHGECHGECHGDDFFDDFFDDFFDDFFZZZZZZZZZZZZZZZZDDFFDDFGDDFFDDFF1F",
	"S3VSND.DRV800x600x8(0,12)v3.10.0.61-4126-1.0.0.37=ECHGECHGECHGECHGDDFFDDFFDDFFDDFFZZZZZZZZZZZZZZZZDDFFDDFGDDFFDDFF1F",
	"S3VSND.DRV640x480x16(2,12)v3.10.0.61-4126-1.0.0.37N=ZZICZZIHZZIHZZIHZZDGZZGGZZGGZZGGZZZZZZZZZZZZZZZZZZIHZZIHZZGGZZGH0F",
	NULL
};

// Inject pre-calibrated [WinG] profiles into WINDOWS/WIN.INI so WinG never stalls
static std::string patch_win_ini(const std::string &raw)
{
	std::string out;
	out.reserve(raw.size() + 1500);
	std::stringstream ss(raw);
	std::string line;
	bool in_wing = false;
	bool found_wing = false;
	std::set<std::string> existing;

	auto flush_missing = [&]() {
		for (int i = 0; WING_PROFILES[i]; i++) {
			std::string e = WING_PROFILES[i];
			size_t eq = e.find('=');
			std::string k = to_lower(e.substr(0, eq));
			if (existing.find(k) == existing.end()) {
				out += e + "\r\n";
			}
		}
	};

	while (std::getline(ss, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string tr = trim(line);
		if (!tr.empty() && tr.front() == '[' && tr.back() == ']') {
			if (in_wing) {
				flush_missing();
				in_wing = false;
			}
			if (strcasecmp(tr.c_str(), "[WinG]") == 0) {
				in_wing = true;
				found_wing = true;
			}
			out += line + "\r\n";
			continue;
		}
		if (in_wing) {
			size_t eq = tr.find('=');
			if (eq != std::string::npos) existing.insert(to_lower(tr.substr(0, eq)));
		}
		out += line + "\r\n";
	}
	if (in_wing) {
		flush_missing();
	} else if (!found_wing) {
		out += "\r\n[WinG]\r\n";
		flush_missing();
	}
	return out;
}

// -----------------------------------------------------------------------------
// .cue case normalizer & ISO9660 Mac/PC hybrid (FLAGS & 4) detector
// -----------------------------------------------------------------------------

static std::string normalize_cue_file(const std::string &cue_path, const std::string &cd_dir)
{
	std::ifstream in(cue_path.c_str());
	if (!in.is_open()) return "";

	std::vector<std::string> lines;
	std::string line;
	std::string first_data_bin;
	bool modified = false;

	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		std::string tr = trim(line);
		if (starts_with_ci(tr, "FILE ")) {
			size_t q1 = line.find('"');
			size_t q2 = (q1 != std::string::npos) ? line.find('"', q1 + 1) : std::string::npos;
			std::string ref;
			if (q1 != std::string::npos && q2 != std::string::npos) {
				ref = line.substr(q1 + 1, q2 - q1 - 1);
			} else {
				std::vector<std::string> parts = split_args_quoted(tr);
				if (parts.size() >= 2) ref = parts[1];
			}
			if (!ref.empty()) {
				std::string base = basename_str(ref);
				std::string matched = find_child_ci(cd_dir, base);
				if (!matched.empty()) {
					std::string actual_base = basename_str(matched);
					if (first_data_bin.empty()) first_data_bin = matched;
					if (actual_base != ref) {
						if (q1 != std::string::npos && q2 != std::string::npos) {
							line = line.substr(0, q1 + 1) + actual_base + line.substr(q2);
						} else {
							line = "FILE \"" + actual_base + "\" BINARY";
						}
						modified = true;
					}
				}
			}
		}
		lines.push_back(line);
	}
	in.close();

	if (modified) {
		std::ofstream out(cue_path.c_str(), std::ios::binary | std::ios::trunc);
		for (size_t i = 0; i < lines.size(); i++) {
			out << lines[i] << "\r\n";
		}
	}
	return first_data_bin;
}

static bool iso_read_sector(FILE *f, uint32_t lba, uint32_t stride, uint32_t data_off, uint8_t buf[2048])
{
	if (fseeko(f, (off_t)lba * (off_t)stride + (off_t)data_off, SEEK_SET) != 0) return false;
	return fread(buf, 1, 2048, f) == 2048;
}

static bool iso_has_mac_associated_collision(const std::string &cd_path)
{
	std::string target = cd_path;
	if (ends_with_ci(cd_path, ".cue")) {
		target = normalize_cue_file(cd_path, dirname_str(cd_path));
		if (target.empty()) return false;
	}
	FILE *f = fopen(target.c_str(), "rb");
	if (!f) return false;

	static const uint32_t strides[3] = { 2048, 2352, 2352 };
	static const uint32_t offs[3]    = { 0,    16,   24   };
	uint32_t stride = 0, data_off = 0;
	uint8_t pvd[2048];
	bool found_pvd = false;
	for (int i = 0; i < 3; i++) {
		if (iso_read_sector(f, 16, strides[i], offs[i], pvd) &&
		    pvd[0] == 1 && memcmp(pvd + 1, "CD001", 5) == 0) {
			stride = strides[i];
			data_off = offs[i];
			found_pvd = true;
			break;
		}
	}
	if (!found_pvd) { fclose(f); return false; }

	// Root directory record is at PVD + 156
	uint32_t root_lba  = (uint32_t)pvd[156 + 2] | ((uint32_t)pvd[156 + 3] << 8) |
	                     ((uint32_t)pvd[156 + 4] << 16) | ((uint32_t)pvd[156 + 5] << 24);
	uint32_t root_size = (uint32_t)pvd[156 + 10] | ((uint32_t)pvd[156 + 11] << 8) |
	                     ((uint32_t)pvd[156 + 12] << 16) | ((uint32_t)pvd[156 + 13] << 24);
	if (root_size == 0 || root_size > 1024 * 1024) { fclose(f); return false; }

	// BFS up to 16 directories (root + subdirs) looking for (normal + associated) same-name pair
	struct DirJob { uint32_t lba; uint32_t size; };
	std::vector<DirJob> queue;
	queue.push_back({ root_lba, root_size });
	bool collision = false;

	for (size_t qi = 0; qi < queue.size() && qi < 24 && !collision; qi++) {
		uint32_t secs = (queue[qi].size + 2047) / 2048;
		if (secs > 32) secs = 32;
		std::map<std::string, uint8_t> seen; // bit 0 = normal, bit 1 = associated (flags & 4)
		for (uint32_t s = 0; s < secs && !collision; s++) {
			uint8_t sec[2048];
			if (!iso_read_sector(f, queue[qi].lba + s, stride, data_off, sec)) break;
			uint32_t pos = 0;
			while (pos < 2048) {
				uint8_t rlen = sec[pos];
				if (rlen == 0 || pos + rlen > 2048) break;
				uint8_t flags = sec[pos + 25];
				uint8_t nlen  = sec[pos + 32];
				if (nlen > 0 && pos + 33 + nlen <= 2048) {
					if (!(nlen == 1 && (sec[pos + 33] == 0 || sec[pos + 33] == 1))) {
						std::string nm((const char *)(sec + pos + 33), nlen);
						size_t semi = nm.find(';');
						if (semi != std::string::npos) nm = nm.substr(0, semi);
						std::string unm = to_upper(nm);
						uint8_t bit = (flags & 0x04) ? 2 : 1;
						seen[unm] |= bit;
						if (seen[unm] == 3) {
							collision = true;
							break;
						}
						if ((flags & 0x02) && !(flags & 0x04) && queue.size() < 24) {
							uint32_t clba = (uint32_t)sec[pos + 2] | ((uint32_t)sec[pos + 3] << 8) |
							                ((uint32_t)sec[pos + 4] << 16) | ((uint32_t)sec[pos + 5] << 24);
							uint32_t csz  = (uint32_t)sec[pos + 10] | ((uint32_t)sec[pos + 11] << 8) |
							                ((uint32_t)sec[pos + 12] << 16) | ((uint32_t)sec[pos + 13] << 24);
							if (csz > 0 && csz <= 256 * 1024) queue.push_back({ clba, csz });
						}
					}
				}
				pos += rlen;
			}
		}
	}

	fclose(f);
	return collision;
}

// -----------------------------------------------------------------------------
// LRU Cache State & Eviction
// -----------------------------------------------------------------------------

static bool load_cache_state(const std::string &state_file,
                             uint64_t expected_zip_size,
                             int64_t expected_zip_mtime,
                             exowin_result_t *out)
{
	std::ifstream in(state_file.c_str());
	if (!in.is_open()) return false;

	std::map<std::string, std::string> kv;
	std::string line;
	while (std::getline(in, line)) {
		size_t eq = line.find('=');
		if (eq != std::string::npos) {
			kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
		}
	}

	if (atoi(kv["engine_ver"].c_str()) != EXOWIN_ENGINE_VER) return false;
	if (strtoull(kv["zip_size"].c_str(), NULL, 10) != expected_zip_size) return false;
	if (strtoll(kv["zip_mtime"].c_str(), NULL, 10) != expected_zip_mtime) return false;

	std::string cvhd = kv["c_vhd"];
	if (cvhd.empty() || !file_exists_stat(cvhd)) return false;

	int cd_cnt = atoi(kv["cd_count"].c_str());
	if (cd_cnt < 0 || cd_cnt > EXOWIN_MAX_CDS) return false;
	for (int i = 0; i < cd_cnt; i++) {
		char key[16];
		snprintf(key, sizeof(key), "cd_%d", i);
		std::string p = kv[key];
		// Only Disc 1 (cd_0) is required on disk; Disc 2+ may be lazily extracted on demand!
		if (p.empty() || (i == 0 && !file_exists_stat(p))) return false;
		snprintf(out->cd_paths[i], sizeof(out->cd_paths[i]), "%s", p.c_str());
	}

	std::string flp = kv["floppy"];
	if (!flp.empty() && !file_exists_stat(flp)) return false;

	std::string gdir = kv["game_cache_dir"];
	if (gdir.empty()) {
		size_t sl = cvhd.rfind('/');
		if (sl != std::string::npos) gdir = cvhd.substr(0, sl);
	}

	snprintf(out->short_name, sizeof(out->short_name), "%s", kv["short_name"].c_str());
	snprintf(out->game_cache_dir, sizeof(out->game_cache_dir), "%s", gdir.c_str());
	snprintf(out->c_vhd_path, sizeof(out->c_vhd_path), "%s", cvhd.c_str());
	out->cd_count = cd_cnt;
	snprintf(out->floppy_path, sizeof(out->floppy_path), "%s", flp.c_str());
	out->memsize_mb = atoi(kv["memsize_mb"].c_str());
	int vc = atoi(kv["video_card"].c_str());
	out->video_card = (vc == 1 || vc == 2) ? vc : 2;
	out->boot_hdd_img = (atoi(kv["boot_hdd_img"].c_str()) != 0);
	out->cached = true;
	out->ok = true;
	return true;
}

static void save_cache_state(const std::string &state_file,
                             uint64_t zip_size,
                             int64_t zip_mtime,
                             const exowin_result_t &res)
{
	std::ofstream out(state_file.c_str(), std::ios::trunc);
	if (!out.is_open()) return;
	out << "engine_ver=" << EXOWIN_ENGINE_VER << "\n";
	out << "zip_size=" << zip_size << "\n";
	out << "zip_mtime=" << zip_mtime << "\n";
	out << "last_used=" << (long long)time(NULL) << "\n";
	out << "short_name=" << res.short_name << "\n";
	out << "game_cache_dir=" << res.game_cache_dir << "\n";
	out << "c_vhd=" << res.c_vhd_path << "\n";
	out << "cd_count=" << res.cd_count << "\n";
	for (int i = 0; i < res.cd_count; i++) {
		out << "cd_" << i << "=" << res.cd_paths[i] << "\n";
	}
	out << "floppy=" << res.floppy_path << "\n";
	out << "memsize_mb=" << res.memsize_mb << "\n";
	out << "video_card=" << res.video_card << "\n";
	out << "boot_hdd_img=" << (res.boot_hdd_img ? 1 : 0) << "\n";
}

// Evict oldest cd/ directories if total cache exceeds cache_max_gb (preserves c.vhd saves!)
static void enforce_lru_cache_cap(const std::string &cache_root,
                                  const std::string &keep_short,
                                  uint32_t cache_max_gb)
{
	if (cache_max_gb == 0) return;
	uint64_t cap_bytes = (uint64_t)cache_max_gb * 1024ULL * 1024ULL * 1024ULL;

	struct CacheSlot {
		std::string name;
		std::string cd_dir;
		int64_t last_used;
		uint64_t cd_bytes;
	};
	std::vector<CacheSlot> slots;
	uint64_t total_bytes = 0;

	DIR *d = opendir(cache_root.c_str());
	if (!d) return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') continue;
		std::string gdir = cache_root + "/" + de->d_name;
		struct stat st;
		if (stat(gdir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
		uint64_t gsz = dir_size_bytes(gdir);
		total_bytes += gsz;
		if (strcasecmp(de->d_name, keep_short.c_str()) == 0) continue;

		std::string cddir = gdir + "/cd";
		uint64_t cdsz = dir_size_bytes(cddir);
		if (cdsz == 0) continue;

		int64_t lu = st.st_mtime;
		std::ifstream sf((gdir + "/state.txt").c_str());
		std::string ln;
		while (std::getline(sf, ln)) {
			if (starts_with_ci(ln, "last_used=")) {
				lu = strtoll(ln.c_str() + 10, NULL, 10);
				break;
			}
		}
		slots.push_back({ de->d_name, cddir, lu, cdsz });
	}
	closedir(d);

	if (total_bytes <= cap_bytes) return;
	std::sort(slots.begin(), slots.end(), [](const CacheSlot &a, const CacheSlot &b) {
		return a.last_used < b.last_used;
	});
	for (size_t i = 0; i < slots.size() && total_bytes > cap_bytes; i++) {
		printf("eXoWin3x cache LRU: evicting CD cache %s (%.1f MB)\n",
		       slots[i].name.c_str(), (double)slots[i].cd_bytes / (1024.0 * 1024.0));
		rm_rf_dir(slots[i].cd_dir);
		if (total_bytes >= slots[i].cd_bytes) total_bytes -= slots[i].cd_bytes;
		else total_bytes = 0;
	}
}

// -----------------------------------------------------------------------------
// miniz streaming helpers
// -----------------------------------------------------------------------------

struct VhdStreamCtx {
	Fat32VhdWriter *vhd;
	uint64_t *done_bytes;
	uint64_t total_bytes;
	exowin_progress_fn cb;
	const char *detail;
	uint64_t last_cb_bytes;
};

static size_t vhd_miniz_write_cb(void *pOpaque, mz_uint64 file_ofs, const void *pBuf, size_t n)
{
	(void)file_ofs;
	VhdStreamCtx *ctx = (VhdStreamCtx *)pOpaque;
	if (!ctx->vhd->write_stream_chunk(pBuf, (uint32_t)n)) return 0;
	*(ctx->done_bytes) += n;
	if (ctx->cb && (*(ctx->done_bytes) - ctx->last_cb_bytes >= 256 * 1024)) {
		ctx->last_cb_bytes = *(ctx->done_bytes);
		int cur_kb = (int)(*(ctx->done_bytes) / 1024);
		int max_kb = (int)((ctx->total_bytes + 1023) / 1024);
		if (max_kb < 1) max_kb = 1;
		if (cur_kb < 1) cur_kb = 1;
		ctx->cb("Preparing eXoWin3x", ctx->detail, cur_kb, max_kb);
	}
	return n;
}

struct FinalizeProgCtx {
	exowin_progress_fn cb;
	const char *detail;
};

static void vhd_finalize_prog_cb(void *opaque, uint64_t cur, uint64_t max)
{
	FinalizeProgCtx *f = (FinalizeProgCtx *)opaque;
	if (!f || !f->cb || max == 0) return;
	int c = (int)(cur / (1024 * 1024));
	int m = (int)((max + 1024 * 1024 - 1) / (1024 * 1024));
	if (m < 1) m = 1;
	if (c < 1) c = 1;
	f->cb("Finalizing C: VHD", f->detail, c, m);
}

static bool extract_zip_entry_to_vec(mz_zip_archive *za, mz_uint idx, std::vector<uint8_t> &out)
{
	size_t sz = 0;
	void *buf = mz_zip_reader_extract_to_heap(za, idx, &sz, 0);
	if (!buf) return false;
	out.assign((uint8_t *)buf, (uint8_t *)buf + sz);
	mz_free(buf);
	return true;
}

// -----------------------------------------------------------------------------
// Main Entrypoint: exowin_prepare_zip()
// -----------------------------------------------------------------------------

bool exowin_prepare_zip(const char *zip_path,
                        const char *base_zip_path,
                        const char *cache_root,
                        const char *conf_search_dir,
                        uint32_t cache_max_gb,
                        exowin_progress_fn progress_cb,
                        exowin_result_t *out)
{
	memset(out, 0, sizeof(*out));

	uint64_t zip_size = 0;
	int64_t zip_mtime = 0;
	if (!zip_path || !file_exists_stat(zip_path, &zip_size, &zip_mtime)) {
		snprintf(out->error, sizeof(out->error), "ZIP not found: %s", zip_path ? zip_path : "(null)");
		return false;
	}

	mz_zip_archive game_zip;
	memset(&game_zip, 0, sizeof(game_zip));
	if (!mz_zip_reader_init_file(&game_zip, zip_path, 0)) {
		snprintf(out->error, sizeof(out->error), "Cannot open ZIP: %s", zip_path);
		return false;
	}

	mz_uint num_files = mz_zip_reader_get_num_files(&game_zip);
	if (num_files == 0) {
		mz_zip_reader_end(&game_zip);
		snprintf(out->error, sizeof(out->error), "ZIP archive is empty");
		return false;
	}

	// 1. Detect top-level <ShortName> folder inside zip
	std::string short_name;
	bool has_common_prefix = true;
	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&game_zip, i, &st)) continue;
		std::string fn = st.m_filename;
		for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';
		size_t sl = fn.find('/');
		if (sl == std::string::npos || sl == 0) {
			has_common_prefix = false;
			break;
		}
		std::string top = fn.substr(0, sl);
		if (short_name.empty()) short_name = top;
		else if (strcasecmp(short_name.c_str(), top.c_str()) != 0) {
			has_common_prefix = false;
			break;
		}
	}
	if (!has_common_prefix || short_name.empty()) {
		// Derive clean short_name from zip filename
		std::string b = basename_str(zip_path);
		size_t dot = b.rfind('.');
		if (dot != std::string::npos) b = b.substr(0, dot);
		short_name.clear();
		for (size_t i = 0; i < b.size() && short_name.size() < 24; i++) {
			if (isalnum((unsigned char)b[i])) short_name.push_back(b[i]);
		}
		if (short_name.empty()) short_name = "EXOGAME";
	}

	std::string game_cache_dir = std::string(cache_root) + "/" + short_name;
	std::string state_file = game_cache_dir + "/state.txt";

	// 2. Fast cache-hit check (preserves user save games in c.vhd!)
	if (load_cache_state(state_file, zip_size, zip_mtime, out)) {
		mz_zip_reader_end(&game_zip);
		// Touch last_used timestamp
		save_cache_state(state_file, zip_size, zip_mtime, *out);
		return true;
	}

	// 3. Enforce LRU cap before unpacking
	mkdir_p(cache_root);
	enforce_lru_cache_cap(cache_root, short_name, cache_max_gb);
	mkdir_p(game_cache_dir);
	std::string cd_dir = game_cache_dir + "/cd";
	mkdir_p(cd_dir);

	// 4. Locate and parse dosbox.conf (if present)
	DosboxPlan plan;
	std::string conf_path = find_dosbox_conf(zip_path, short_name, conf_search_dir);
	if (!conf_path.empty()) {
		parse_dosbox_conf(conf_path, short_name, plan);
	} else {
		plan.found_conf = false;
		plan.memsize_mb = 0;
		plan.boot_hdd_mode = false;
	}

	// Build set of referenced disc basenames (lowercase)
	std::set<std::string> cd_ref_set;
	for (size_t i = 0; i < plan.cd_refs.size(); i++) cd_ref_set.insert(to_lower(plan.cd_refs[i]));
	std::string boot_img_low = to_lower(plan.boot_hdd_img);
	std::string floppy_low   = to_lower(plan.floppy_ref);

	// 5. Classify every entry in the game zip
	struct ZipEntryInfo {
		mz_uint idx;
		std::string rel_path; // stripped of leading <ShortName>/
		std::string base_name;
		uint64_t uncomp_size;
		bool is_dir;
		int kind; // 0 = C: VHD file, 1 = CD image file, 2 = Bootable HDD .img, 3 = Floppy .img
	};
	std::vector<ZipEntryInfo> entries;
	entries.reserve(num_files);

	// Pre-scan .cue files inside zip to discover referenced .img/.bin filenames (overall & per-cue)
	std::set<std::string> cue_referenced_bins;
	std::map<std::string, std::set<std::string>> cue_to_bins;
	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&game_zip, i, &st)) continue;
		if (mz_zip_reader_is_file_a_directory(&game_zip, i)) continue;
		if (ends_with_ci(st.m_filename, ".cue")) {
			std::string cue_low = to_lower(basename_str(st.m_filename));
			std::vector<uint8_t> cdata;
			if (extract_zip_entry_to_vec(&game_zip, i, cdata)) {
				std::string ctxt((const char *)cdata.data(), cdata.size());
				std::stringstream ss(ctxt);
				std::string ln;
				while (std::getline(ss, ln)) {
					std::string tr = trim(ln);
					if (starts_with_ci(tr, "FILE ")) {
						std::string ref;
						size_t q1 = tr.find('"');
						size_t q2 = (q1 != std::string::npos) ? tr.find('"', q1 + 1) : std::string::npos;
						if (q1 != std::string::npos && q2 != std::string::npos) {
							ref = tr.substr(q1 + 1, q2 - q1 - 1);
						} else {
							std::string rest = trim(tr.substr(5));
							size_t sp = rest.find_first_of(" \t");
							ref = (sp != std::string::npos) ? rest.substr(0, sp) : rest;
						}
						if (!ref.empty()) {
							std::string b_low = to_lower(basename_str(ref));
							cue_referenced_bins.insert(b_low);
							cue_to_bins[cue_low].insert(b_low);
						}
					}
				}
			}
		}
	}

	uint64_t total_work_bytes = 0;
	uint64_t total_c_bytes = 0;
	std::vector<std::string> empty_dirs;
	int boot_hdd_entry_idx = -1;

	for (mz_uint i = 0; i < num_files; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&game_zip, i, &st)) continue;
		std::string fn = st.m_filename;
		for (size_t k = 0; k < fn.size(); k++) if (fn[k] == '\\') fn[k] = '/';

		std::string rel = fn;
		if (has_common_prefix && starts_with_ci(rel, (short_name + "/").c_str())) {
			rel = rel.substr(short_name.size() + 1);
		}
		while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
		if (rel.empty()) continue;

		bool is_dir = (mz_zip_reader_is_file_a_directory(&game_zip, i) != 0) || (rel.back() == '/');
		if (is_dir) {
			while (!rel.empty() && rel.back() == '/') rel.pop_back();
			std::string rl = to_lower(rel);
			if (!rel.empty() && rl != "cd" && !starts_with_ci(rl, "cd/") &&
			    rl != "floppy" && !starts_with_ci(rl, "floppy/")) {
				empty_dirs.push_back(rel);
			}
			continue;
		}

		std::string base = basename_str(rel);
		std::string base_low = to_lower(base);
		std::string rel_low = to_lower(rel);

		int kind = 0;
		if (!boot_img_low.empty() && base_low == boot_img_low) {
			kind = 2;
			boot_hdd_entry_idx = (int)entries.size();
		} else if (!floppy_low.empty() && base_low == floppy_low) {
			kind = 3;
		} else if (ends_with_ci(base, ".cue") || ends_with_ci(base, ".bin") ||
		           ends_with_ci(base, ".iso") || ends_with_ci(base, ".gog") ||
		           ends_with_ci(base, ".ccd") || ends_with_ci(base, ".sub") ||
		           cd_ref_set.count(base_low) || cue_referenced_bins.count(base_low)) {
			// Guard: only treat .bin as a CD track when it lives in cd/ or is explicitly
			// referenced by dosbox.conf or a .cue file. Never steal game data archives off C:
			// (e.g. 7th Level C:\7THLEVEL\ARCADE\ARCADE.BIN, C:\7THLEVEL\BEAST\BEAST.BIN)!
			bool is_cue_or_iso = ends_with_ci(base, ".cue") || ends_with_ci(base, ".iso") ||
			                     ends_with_ci(base, ".gog") || ends_with_ci(base, ".ccd") ||
			                     ends_with_ci(base, ".sub") || cd_ref_set.count(base_low) ||
			                     cue_referenced_bins.count(base_low);
			bool in_cd_dir = starts_with_ci(rel_low, "cd/");
			if (is_cue_or_iso || (ends_with_ci(base, ".bin") && in_cd_dir)) {
				kind = 1;
			}
		} else if (ends_with_ci(base, ".img")) {
			if (starts_with_ci(rel_low, "cd/") && st.m_uncomp_size > 4 * 1024 * 1024) {
				kind = 1; // CD track image
			} else if (!plan.found_conf && st.m_uncomp_size > 8 * 1024 * 1024) {
				// Auto-detect bootable HDD .img if dosbox.conf is missing
				kind = 2;
				boot_hdd_entry_idx = (int)entries.size();
				plan.boot_hdd_mode = true;
			}
		}

		ZipEntryInfo ei;
		ei.idx = i;
		ei.rel_path = rel;
		ei.base_name = base;
		ei.uncomp_size = st.m_uncomp_size;
		ei.is_dir = false;
		ei.kind = kind;
		entries.push_back(ei);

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
			std::string bl = to_lower(entries[i].base_name);
			pre_cd_low[bl] = bl;
			if (ends_with_ci(bl, ".cue")) pre_cues.push_back(bl);
			else if (ends_with_ci(bl, ".iso") || ends_with_ci(bl, ".gog")) pre_isos.push_back(bl);
		}
		std::vector<std::string> pre_order;
		std::set<std::string> pre_used;
		for (size_t i = 0; i < plan.cd_refs.size(); i++) {
			std::string rl = to_lower(plan.cd_refs[i]);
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
			} else if (ends_with_ci(disc1, ".cue")) {
				disc1_tracks_ok = false;
			}
			if (ends_with_ci(disc1, ".ccd") && disc1.size() > 4) {
				std::string stem = disc1.substr(0, disc1.size() - 4);
				eager_cd_low.insert(stem + ".img");
				eager_cd_low.insert(stem + ".bin");
				eager_cd_low.insert(stem + ".sub");
			}
			if (disc1_tracks_ok) {
				lazy_multi_cd = true;
				for (size_t i = 0; i < entries.size(); i++) {
					if (entries[i].kind != 1) continue;
					std::string bl = to_lower(entries[i].base_name);
					if (ends_with_ci(bl, ".cue") || ends_with_ci(bl, ".ccd")) {
						eager_cd_low.insert(bl);
					} else if (!eager_cd_low.count(bl)) {
						if (total_work_bytes >= entries[i].uncomp_size) total_work_bytes -= entries[i].uncomp_size;
					}
				}
			}
		}
	}

	uint64_t done_bytes = 0;
	std::string c_vhd_path = game_cache_dir + "/c.vhd";
	std::string c_vhd_tmp  = game_cache_dir + "/c.vhd.tmp";
	if (progress_cb) {
		// Reset Main_MiSTer's static ProgressMessage state first, then draw immediately!
		progress_cb(NULL, NULL, 0, 0);
		progress_cb("Preparing eXoWin3x", short_name.c_str(), 1, 100);
	}

	// 6. Extract CD (Disc 1 eager, Disc 2+ lazy) & Floppy images to cache/<ShortName>/cd/
	std::map<std::string, std::string> extracted_cd_by_low;
	std::vector<std::string> extracted_cues;
	std::vector<std::string> extracted_isos;
	std::string floppy_out_path;

	for (size_t i = 0; i < entries.size(); i++) {
		if (entries[i].kind != 1 && entries[i].kind != 3) continue;
		std::string dst = (entries[i].kind == 1)
			? (cd_dir + "/" + entries[i].base_name)
			: (game_cache_dir + "/" + entries[i].base_name);

		bool defer_extract = (entries[i].kind == 1 && lazy_multi_cd && !eager_cd_low.count(to_lower(entries[i].base_name)));
		if (!defer_extract) {
			bool ok = exo_extract_zip_entry_fast(&game_zip, zip_path, entries[i].idx, dst.c_str(),
			                                     &done_bytes, total_work_bytes, progress_cb,
			                                     "Extracting CD/Disk", entries[i].base_name.c_str());
			if (!ok) {
				unlink(dst.c_str());
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "ZIP extract failed: %s", entries[i].rel_path.c_str());
				return false;
			}
		}

		if (entries[i].kind == 1) {
			extracted_cd_by_low[to_lower(entries[i].base_name)] = dst;
			if (ends_with_ci(dst, ".cue")) extracted_cues.push_back(dst);
			else if (ends_with_ci(dst, ".iso") || ends_with_ci(dst, ".gog")) extracted_isos.push_back(dst);
		} else {
			floppy_out_path = dst;
		}
	}

	// Normalize .cue FILE "..." references for case-sensitive filesystems
	for (size_t i = 0; i < extracted_cues.size(); i++) {
		normalize_cue_file(extracted_cues[i], cd_dir);
	}

	// Build final ordered CD list (prefer dosbox.conf order; fallback to sorted .cue then .iso)
	std::vector<std::string> ordered_cds;
	std::set<std::string> used_cds;
	for (size_t i = 0; i < plan.cd_refs.size(); i++) {
		auto it = extracted_cd_by_low.find(to_lower(plan.cd_refs[i]));
		if (it != extracted_cd_by_low.end() && !used_cds.count(it->second)) {
			ordered_cds.push_back(it->second);
			used_cds.insert(it->second);
		}
	}
	std::sort(extracted_cues.begin(), extracted_cues.end());
	std::sort(extracted_isos.begin(), extracted_isos.end());
	for (size_t i = 0; i < extracted_cues.size(); i++) {
		if (!used_cds.count(extracted_cues[i])) {
			ordered_cds.push_back(extracted_cues[i]);
			used_cds.insert(extracted_cues[i]);
		}
	}
	for (size_t i = 0; i < extracted_isos.size(); i++) {
		if (!used_cds.count(extracted_isos[i])) {
			ordered_cds.push_back(extracted_isos[i]);
			used_cds.insert(extracted_isos[i]);
		}
	}

	int detected_vcard = 2; // Default S3 Vision864 (s3vsnd.drv); switches to 1 if s3trio.drv detected

	// 7A. Mode 1: Bootable HDD .img inside zip (e.g. JackAtic/i150_304.img)
	if (plan.boot_hdd_mode && boot_hdd_entry_idx >= 0) {
		const ZipEntryInfo &bi = entries[boot_hdd_entry_idx];
		bool ok = exo_extract_zip_entry_fast(&game_zip, zip_path, bi.idx, c_vhd_tmp.c_str(),
		                                     &done_bytes, total_work_bytes, progress_cb,
		                                     "Extracting CD/Disk", bi.base_name.c_str());
		mz_zip_reader_end(&game_zip);

		if (!ok || !vhd_append_footer(c_vhd_tmp.c_str())) {
			unlink(c_vhd_tmp.c_str());
			snprintf(out->error, sizeof(out->error), "Failed extracting bootable HDD image %s", bi.base_name.c_str());
			return false;
		}
		rename(c_vhd_tmp.c_str(), c_vhd_path.c_str());
	}
	else {
		// 7B. Mode 2: Standard eXoWin3x zip -> Isolated MS-DOS 7.1 FAT32 VHD
		if (!base_zip_path || !file_exists_stat(base_zip_path)) {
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

		// Load MBR, VBR0, VBR2 from exowin3x_base.zip
		std::vector<uint8_t> mbr_b, vbr0_b, vbr2_b;
		int idx_mbr  = mz_zip_reader_locate_file(&base_zip, "_boot/mbr.bin", NULL, 0);
		int idx_vbr0 = mz_zip_reader_locate_file(&base_zip, "_boot/vbr0.bin", NULL, 0);
		int idx_vbr2 = mz_zip_reader_locate_file(&base_zip, "_boot/vbr2.bin", NULL, 0);
		if (idx_mbr < 0 || idx_vbr0 < 0 || idx_vbr2 < 0 ||
		    !extract_zip_entry_to_vec(&base_zip, idx_mbr, mbr_b) || mbr_b.size() != 512 ||
		    !extract_zip_entry_to_vec(&base_zip, idx_vbr0, vbr0_b) || vbr0_b.size() != 512 ||
		    !extract_zip_entry_to_vec(&base_zip, idx_vbr2, vbr2_b) || vbr2_b.size() != 512) {
			mz_zip_reader_end(&base_zip);
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "Invalid _boot sectors in %s", base_zip_path);
			return false;
		}

		// Calculate dynamic FAT32 VHD size: non-CD payload + 32 MB headroom, min 96 MB
		uint32_t c_mb = (uint32_t)((total_c_bytes / (1024ULL * 1024ULL)) + 32);
		if (c_mb < 96) c_mb = 96;
		// Round up to 16 MB boundary
		c_mb = (c_mb + 15) & ~15U;

		Fat32VhdWriter vhd;
		if (!vhd.init(c_vhd_tmp.c_str(), c_mb, mbr_b.data(), vbr0_b.data(), vbr2_b.data(), "EXOWIN3X")) {
			mz_zip_reader_end(&base_zip);
			mz_zip_reader_end(&game_zip);
			snprintf(out->error, sizeof(out->error), "VHD init failed: %s", vhd.last_error().c_str());
			return false;
		}

		// Write IO.SYS, MSDOS.SYS, COMMAND.COM FIRST (required by MS-DOS 7.1 boot sector!)
		static const char *BOOT_FIRST[3] = { "IO.SYS", "MSDOS.SYS", "COMMAND.COM" };
		for (int b = 0; b < 3; b++) {
			int bi = mz_zip_reader_locate_file(&base_zip, BOOT_FIRST[b], NULL, 0);
			if (bi < 0) continue;
			std::vector<uint8_t> data;
			if (!extract_zip_entry_to_vec(&base_zip, bi, data)) continue;
			uint8_t attr = (b < 2) ? (FAT_ATTR_RO | FAT_ATTR_HIDDEN | FAT_ATTR_SYSTEM) : FAT_ATTR_ARCHIVE;
			if (!vhd.add_file(BOOT_FIRST[b], data.data(), (uint32_t)data.size(), attr)) {
				vhd.close_abort();
				unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&base_zip);
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "Failed writing %s", BOOT_FIRST[b]);
				return false;
			}
		}

		// Copy remaining DOS/ & DRIVERS/ files from exowin3x_base.zip
		// Capture optional _win3x/DISPDIB.DLL (v4.0.0.483 w/ DisplayDibWindow) for
		// Windows 3.1 games that omit DISPDIB.DLL or ship older VfW 1.1 v3.50.
		std::vector<uint8_t> base_dispdib;
		mz_uint base_cnt = mz_zip_reader_get_num_files(&base_zip);
		for (mz_uint i = 0; i < base_cnt; i++) {
			mz_zip_archive_file_stat st;
			if (!mz_zip_reader_file_stat(&base_zip, i, &st)) continue;
			if (mz_zip_reader_is_file_a_directory(&base_zip, i)) continue;
			std::string fn = st.m_filename;
			if (starts_with_ci(fn, "_boot/")) continue;
			if (starts_with_ci(fn, "_win3x/")) {
				if (strcasecmp(fn.c_str(), "_win3x/DISPDIB.DLL") == 0) {
					extract_zip_entry_to_vec(&base_zip, i, base_dispdib);
				}
				continue;
			}
			if (strcasecmp(fn.c_str(), "IO.SYS") == 0 ||
			    strcasecmp(fn.c_str(), "MSDOS.SYS") == 0 ||
			    strcasecmp(fn.c_str(), "COMMAND.COM") == 0) continue;
			std::vector<uint8_t> data;
			if (!extract_zip_entry_to_vec(&base_zip, i, data)) continue;
			if (!vhd.add_file(fn, data.data(), (uint32_t)data.size())) {
				vhd.close_abort();
				unlink(c_vhd_tmp.c_str());
				mz_zip_reader_end(&base_zip);
				mz_zip_reader_end(&game_zip);
				snprintf(out->error, sizeof(out->error), "Base copy failed: %s", fn.c_str());
				return false;
			}
		}
		mz_zip_reader_end(&base_zip);
		vhd.ensure_dir("TMP");
		// Preserve empty directories from the game archive (e.g. 9: The Last Resort C:\NINE\LR_GAMES\)
		for (size_t i = 0; i < empty_dirs.size(); i++) {
			vhd.ensure_dir(empty_dirs[i]);
		}

		bool has_win_sys   = false;
		bool wrote_dispdib = false;

		// Stream all non-CD files from game_zip directly into FAT32 VHD
		for (size_t i = 0; i < entries.size(); i++) {
			if (entries[i].kind != 0) continue;
			const std::string &rel = entries[i].rel_path;
			std::string rel_low = to_lower(rel);
			if (starts_with_ci(rel_low, "windows/system/")) has_win_sys = true;

			// Protect container boot files & skip Pentium-only Encarta ACM codec on 486
			if (rel_low == "io.sys" || rel_low == "msdos.sys" || rel_low == "command.com" ||
			    rel_low == "config.sys" || rel_low == "autoexec.bat" ||
			    ends_with_ci(rel_low, "/vct16151.acm")) {
				done_bytes += entries[i].uncomp_size;
				continue;
			}

			// Upgrade older VfW 1.1 DISPDIB.DLL (lacking DisplayDibWindow) to v4.0.0.483
			if (rel_low == "windows/system/dispdib.dll" && !base_dispdib.empty()) {
				std::vector<uint8_t> gdata;
				if (!extract_zip_entry_to_vec(&game_zip, entries[i].idx, gdata)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "Extract failed: %s", rel.c_str());
					return false;
				}
				static const char kDdw[] = "DisplayDibWindow";
				bool has_ddw = std::search(gdata.begin(), gdata.end(), kDdw, kDdw + sizeof(kDdw) - 1) != gdata.end();
				const std::vector<uint8_t> &use_dll = has_ddw ? gdata : base_dispdib;
				if (!vhd.add_file(rel, use_dll.data(), (uint32_t)use_dll.size(), FAT_ATTR_ARCHIVE, 0x5D92, 0x0000)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "VHD write failed: %s", vhd.last_error().c_str());
					return false;
				}
				wrote_dispdib = true;
				done_bytes += entries[i].uncomp_size;
				continue;
			}

			// Small config/batch files get clean in-memory hardware transforms
			bool is_sys_ini = (rel_low == "windows/system.ini");
			bool is_win_ini = (rel_low == "windows/win.ini");
			bool is_bat     = ends_with_ci(rel_low, ".bat") && entries[i].uncomp_size < 256 * 1024;
			bool is_runexit = (rel_low == "runexit.exe" || ends_with_ci(rel_low, "/runexit.exe")) && entries[i].uncomp_size < 512 * 1024;
			bool is_s3drv   = (rel_low == "windows/system/s3vsnd.drv");

			uint16_t fdate = 0x5D92; // Pinned date matching WinG pre-calc profile (-5D92-)
			uint16_t ftime = 0x0000;
			if (is_s3drv) {
				fdate = 0x5D92;
				ftime = 0x0000;
			}

			if (is_runexit) {
				std::vector<uint8_t> data;
				if (!extract_zip_entry_to_vec(&game_zip, entries[i].idx, data)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "Extract failed: %s", rel.c_str());
					return false;
				}
				patch_runexit_no_exitwindows(data);
				if (!vhd.add_file(rel, data.data(), (uint32_t)data.size(), FAT_ATTR_ARCHIVE, fdate, ftime)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "VHD write failed: %s", vhd.last_error().c_str());
					return false;
				}
				done_bytes += entries[i].uncomp_size;
			} else if (is_sys_ini || is_win_ini || is_bat) {
				std::vector<uint8_t> data;
				if (!extract_zip_entry_to_vec(&game_zip, entries[i].idx, data)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "Extract failed: %s", rel.c_str());
					return false;
				}
				std::string txt((const char *)data.data(), data.size());
				if (is_sys_ini) {
					detected_vcard = detect_system_ini_video_card(txt);
					txt = patch_system_ini(txt, plan.memsize_mb);
				}
				else if (is_win_ini) txt = patch_win_ini(txt);
				else if (is_bat) txt = sanitize_bat(txt);

				if (!vhd.add_file(rel, txt.data(), (uint32_t)txt.size(), FAT_ATTR_ARCHIVE, fdate, ftime)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "VHD write failed: %s", vhd.last_error().c_str());
					return false;
				}
				done_bytes += entries[i].uncomp_size;
			} else {
				// Direct zero-copy stream from miniz -> FAT32 clusters!
				if (!vhd.begin_stream_file(rel, (uint32_t)entries[i].uncomp_size, FAT_ATTR_ARCHIVE, fdate, ftime)) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "VHD stream init failed: %s", vhd.last_error().c_str());
					return false;
				}
				VhdStreamCtx sctx = { &vhd, &done_bytes, total_work_bytes, progress_cb, short_name.c_str(), done_bytes };
				mz_bool ok = mz_zip_reader_extract_to_callback(&game_zip, entries[i].idx, vhd_miniz_write_cb, &sctx, 0);
				if (!ok || !vhd.finish_stream_file()) {
					vhd.close_abort();
					unlink(c_vhd_tmp.c_str());
					mz_zip_reader_end(&game_zip);
					snprintf(out->error, sizeof(out->error), "VHD stream failed on %s: %s",
					         rel.c_str(), vhd.last_error().c_str());
					return false;
				}
			}
		}
		mz_zip_reader_end(&game_zip);

		// Install DISPDIB.DLL v4.0.0.483 if game has WINDOWS/SYSTEM/ but omitted DISPDIB.DLL (e.g. Comix Zone)
		if (has_win_sys && !wrote_dispdib && !base_dispdib.empty()) {
			if (!vhd.add_file("WINDOWS/SYSTEM/DISPDIB.DLL", base_dispdib.data(), (uint32_t)base_dispdib.size(), FAT_ATTR_ARCHIVE, 0x5D92, 0x0000)) {
				vhd.close_abort();
				unlink(c_vhd_tmp.c_str());
				snprintf(out->error, sizeof(out->error), "VHD write failed (DISPDIB.DLL): %s", vhd.last_error().c_str());
				return false;
			}
		}

		// Detect Mac/PC hybrid ISO9660 (FLAGS & 4) on disc 1
		bool use_mscdex = false;
		if (!ordered_cds.empty()) {
			use_mscdex = iso_has_mac_associated_collision(ordered_cds[0]);
		}

		// Generate CONFIG.SYS
		std::string config_sys =
			"REM eXoWin3x Direct-ZIP Container (MS-DOS 7.1 W3XSTART)\r\n"
			"DEVICE=C:\\DOS\\HIMEM.SYS /TESTMEM:OFF\r\n"
			"DOS=HIGH\r\n"
			"DEVICE=C:\\DOS\\SETVER.EXE\r\n";
		if (!ordered_cds.empty()) {
			config_sys += "DEVICE=C:\\DRIVERS\\VIDE-CDD.SYS /D:IDE-CD\r\n";
		}
		config_sys +=
			"FILES=60\r\n"
			"BUFFERS=30\r\n"
			"LASTDRIVE=Z\r\n"
			"SHELL=C:\\COMMAND.COM /E:2048 /P\r\n";

		// Generate AUTOEXEC.BAT
		std::string autoexec =
			"@ECHO OFF\r\n"
			"SET TEMP=C:\\TMP\r\n"
			"SET TMP=C:\\TMP\r\n"
			"SET SOUND=C:\\SB16\r\n"
			"SET BLASTER=A220 I7 D1 H5 P330 T6\r\n"
			"SET MIDI=SYNTH:1 MAP:E\r\n"
			"SET PATH=C:\\;C:\\DOS;C:\\DRIVERS;C:\\WINDOWS\r\n"
			"IF EXIST C:\\DRIVERS\\SBCTL.EXE C:\\DRIVERS\\SBCTL.EXE I7 T6 >NUL\r\n"
			"IF EXIST C:\\DRIVERS\\CTMOUSE.EXE C:\\DRIVERS\\CTMOUSE.EXE /P /R2 >NUL\r\n";

		if (!ordered_cds.empty()) {
			if (use_mscdex) {
				autoexec += "C:\\DOS\\MSCDEX.EXE /D:IDE-CD /L:D /M:36 >NUL\r\n";
			} else {
				autoexec += "C:\\DRIVERS\\SHSUCDX.COM /D:IDE-CD /L:D /V /C >NUL\r\n";
			}
		} else if (!plan.subst_d_folder.empty()) {
			autoexec += "C:\\DOS\\SUBST.EXE D: " + plan.subst_d_folder + "\r\n";
		}

		if (plan.found_conf && !plan.autoexec.empty()) {
			for (size_t i = 0; i < plan.autoexec.size(); i++) {
				autoexec += plan.autoexec[i] + "\r\n";
			}
		} else {
			// Zero-config fallback when !win3x/dosbox.conf is absent
			autoexec += "C:\r\nCD \\WINDOWS\r\nWIN\r\n";
		}

		FinalizeProgCtx fprog = { progress_cb, short_name.c_str() };
		if (progress_cb) {
			progress_cb(NULL, NULL, 0, 0);
			progress_cb("Finalizing C: VHD", short_name.c_str(), 1, 100);
		}
		if (!vhd.add_file("CONFIG.SYS", config_sys.data(), (uint32_t)config_sys.size()) ||
		    !vhd.add_file("AUTOEXEC.BAT", autoexec.data(), (uint32_t)autoexec.size()) ||
		    !vhd.finalize(vhd_finalize_prog_cb, &fprog)) {
			vhd.close_abort();
			unlink(c_vhd_tmp.c_str());
			snprintf(out->error, sizeof(out->error), "VHD finalize failed: %s", vhd.last_error().c_str());
			return false;
		}
		rename(c_vhd_tmp.c_str(), c_vhd_path.c_str());
	}

	if (progress_cb) progress_cb(NULL, NULL, 0, 0);

	// 8. Populate result & save cache state
	snprintf(out->short_name, sizeof(out->short_name), "%s", short_name.c_str());
	snprintf(out->game_cache_dir, sizeof(out->game_cache_dir), "%s", game_cache_dir.c_str());
	snprintf(out->c_vhd_path, sizeof(out->c_vhd_path), "%s", c_vhd_path.c_str());
	out->cd_count = 0;
	for (size_t i = 0; i < ordered_cds.size() && i < EXOWIN_MAX_CDS; i++) {
		snprintf(out->cd_paths[i], sizeof(out->cd_paths[i]), "%s", ordered_cds[i].c_str());
		out->cd_count++;
	}
	snprintf(out->floppy_path, sizeof(out->floppy_path), "%s", floppy_out_path.c_str());
	out->memsize_mb = plan.memsize_mb;
	out->video_card = detected_vcard;
	out->boot_hdd_img = plan.boot_hdd_mode;
	out->cached = false;
	out->ok = true;

	save_cache_state(state_file, zip_size, zip_mtime, *out);
	return true;
}

// -----------------------------------------------------------------------------
// Optional standalone CLI for macOS/Linux ao486-sandbox & unit testing
// -----------------------------------------------------------------------------
#ifdef EXOWIN_STANDALONE

static void cli_progress(const char *title, const char *detail, int cur, int max)
{
	if (!title) return;
	fprintf(stderr, "\r[%s] %s (%d/%d)   ", title, detail ? detail : "", cur, max);
	fflush(stderr);
}

static void print_json_str(const char *s)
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
	uint32_t cache_gb = 32;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--zip") && i + 1 < argc) zip_path = argv[++i];
		else if (!strcmp(argv[i], "--base") && i + 1 < argc) base_zip = argv[++i];
		else if (!strcmp(argv[i], "--cache") && i + 1 < argc) cache_dir = argv[++i];
		else if (!strcmp(argv[i], "--conf-dir") && i + 1 < argc) conf_dir = argv[++i];
		else if (!strcmp(argv[i], "--cache-gb") && i + 1 < argc) cache_gb = (uint32_t)atoi(argv[++i]);
	}

	if (!zip_path || !base_zip || !cache_dir) {
		fprintf(stderr, "Usage: exowin_container --zip <game.zip> --base <exowin3x_base.zip> --cache <dir> [--conf-dir <dir>] [--cache-gb 32]\n");
		return 2;
	}

	exowin_result_t res;
	bool ok = exowin_prepare_zip(zip_path, base_zip, cache_dir, conf_dir, cache_gb, cli_progress, &res);
	fprintf(stderr, "\n");

	printf("{\"ok\":%s,\"error\":", ok ? "true" : "false");
	print_json_str(res.error);
	printf(",\"short_name\":"); print_json_str(res.short_name);
	printf(",\"c_vhd\":"); print_json_str(res.c_vhd_path);
	printf(",\"cds\":[");
	for (int i = 0; i < res.cd_count; i++) {
		if (i > 0) putchar(',');
		print_json_str(res.cd_paths[i]);
	}
	printf("],\"floppy\":"); print_json_str(res.floppy_path);
	printf(",\"memsize_mb\":%d,\"video_card\":%d,\"cached\":%s,\"boot_hdd_img\":%s}\n",
	       res.memsize_mb, res.video_card, res.cached ? "true" : "false", res.boot_hdd_img ? "true" : "false");
	return ok ? 0 : 1;
}

#endif // EXOWIN_STANDALONE
