#ifndef __EXO_FAST_IO_H__
#define __EXO_FAST_IO_H__

// =============================================================================
// High-throughput 2-core streaming ZIP entry extractor for MiSTer DE10-Nano.
//
// Why this matters on MiSTer FPGA:
//   MiSTer mounts /media/fat (exFAT) with `sync,dirsync`.
//   - Default stdio 4 KiB fwrite() on sync exFAT runs at ~1.4 MB/s.
//   - Large aligned 4 MiB POSIX write() runs at ~12.1 MB/s (8.6x faster!).
//
// Architecture:
//   - Parses ZIP Local File Header directly from the zip_path via raw POSIX fd
//     with a 2 MiB sequential read buffer + posix_fadvise(POSIX_FADV_SEQUENTIAL).
//   - Producer (Core 0): inflates raw DEFLATE using native ARM libz (-lz) with
//     windowBits = -MAX_WBITS (no redundant 700 MB software CRC-32) or copies
//     STORE entries directly into 4 MiB double-buffered slots.
//   - Consumer (Core 1 pthread): writes each filled 4 MiB slot to dst_path in
//     a single POSIX write() call while Core 0 inflates the next 4 MiB slot in
//     parallel — fully saturating the SD card write ceiling on both ARM cores.
//   - Small entries (< 256 KiB) bypass pthread creation and write in one shot.
// =============================================================================

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <vector>

#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#endif
#include "miniz.h"

#ifndef EXO_NO_ZLIB
#  if defined(__has_include)
#    if __has_include(<zlib.h>)
#      include <zlib.h>
#    elif __has_include("../uef/zlib.h")
#      include "../uef/zlib.h"
#    else
#      define EXO_NO_ZLIB 1
#    endif
#  else
#    include "../uef/zlib.h"
#  endif
#endif

typedef void (*exo_fast_progress_fn)(const char *title, const char *detail, int cur, int max);

static inline bool exo_write_all_fd(int fd, const uint8_t *buf, size_t len)
{
	while (len > 0) {
		ssize_t w = write(fd, buf, len);
		if (w < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (w == 0) return false;
		buf += (size_t)w;
		len -= (size_t)w;
	}
	return true;
}

static inline bool exo_pread_exact(int fd, uint64_t off, uint8_t *buf, size_t len)
{
	while (len > 0) {
		ssize_t r = pread(fd, buf, len, (off_t)off);
		if (r < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (r == 0) return false;
		buf += (size_t)r;
		off += (uint64_t)r;
		len -= (size_t)r;
	}
	return true;
}

// Double-buffered 2-core writer (2 x 4 MiB = 8 MiB)
struct ExoAsyncWriter {
	static const int NUM_SLOTS = 2;
	static const size_t SLOT_CAP = 4 * 1024 * 1024; // 4 MiB -> 12.1 MB/s peak on sync exFAT

	int out_fd;
	uint8_t *slots[NUM_SLOTS];
	size_t slot_len[NUM_SLOTS];
	bool slot_full[NUM_SLOTS];

	pthread_mutex_t mu;
	pthread_cond_t cv_empty;
	pthread_cond_t cv_full;
	pthread_t thr;
	bool thr_started;
	bool producer_done;
	bool write_err;

	ExoAsyncWriter()
		: out_fd(-1), thr_started(false), producer_done(false), write_err(false)
	{
		for (int i = 0; i < NUM_SLOTS; i++) {
			slots[i] = NULL;
			slot_len[i] = 0;
			slot_full[i] = false;
		}
		pthread_mutex_init(&mu, NULL);
		pthread_cond_init(&cv_empty, NULL);
		pthread_cond_init(&cv_full, NULL);
	}

	~ExoAsyncWriter()
	{
		for (int i = 0; i < NUM_SLOTS; i++) {
			if (slots[i]) free(slots[i]);
		}
		pthread_cond_destroy(&cv_full);
		pthread_cond_destroy(&cv_empty);
		pthread_mutex_destroy(&mu);
	}

	static void *writer_thread_fn(void *arg)
	{
		ExoAsyncWriter *w = (ExoAsyncWriter *)arg;
		int idx = 0;
		for (;;) {
			pthread_mutex_lock(&w->mu);
			while (!w->slot_full[idx] && !w->producer_done && !w->write_err) {
				pthread_cond_wait(&w->cv_full, &w->mu);
			}
			if (!w->slot_full[idx]) {
				pthread_mutex_unlock(&w->mu);
				break;
			}
			size_t len = w->slot_len[idx];
			uint8_t *ptr = w->slots[idx];
			pthread_mutex_unlock(&w->mu);

			bool ok = (len == 0) ? true : exo_write_all_fd(w->out_fd, ptr, len);

			pthread_mutex_lock(&w->mu);
			if (!ok) w->write_err = true;
			w->slot_len[idx] = 0;
			w->slot_full[idx] = false;
			pthread_cond_signal(&w->cv_empty);
			pthread_mutex_unlock(&w->mu);

			idx = (idx + 1) % NUM_SLOTS;
			if (!ok) break;
		}
		return NULL;
	}

	bool start(int fd)
	{
		out_fd = fd;
		for (int i = 0; i < NUM_SLOTS; i++) {
			slots[i] = (uint8_t *)malloc(SLOT_CAP);
			if (!slots[i]) return false;
		}
		if (pthread_create(&thr, NULL, writer_thread_fn, this) != 0) return false;
		thr_started = true;
		return true;
	}

	uint8_t *acquire_empty(int idx)
	{
		pthread_mutex_lock(&mu);
		while (slot_full[idx] && !write_err) {
			pthread_cond_wait(&cv_empty, &mu);
		}
		bool err = write_err;
		pthread_mutex_unlock(&mu);
		return err ? NULL : slots[idx];
	}

	bool commit_full(int idx, size_t len)
	{
		pthread_mutex_lock(&mu);
		bool err = write_err;
		if (!err && len > 0) {
			slot_len[idx] = len;
			slot_full[idx] = true;
			pthread_cond_signal(&cv_full);
		}
		pthread_mutex_unlock(&mu);
		return !err;
	}

	bool finish()
	{
		if (thr_started) {
			pthread_mutex_lock(&mu);
			producer_done = true;
			pthread_cond_broadcast(&cv_full);
			pthread_mutex_unlock(&mu);
			pthread_join(thr, NULL);
			thr_started = false;
		}
		return !write_err;
	}
};

// High-speed extraction of a single ZIP archive entry directly to `dst_path`.
// Falls back cleanly to miniz callback if method is unusual or zip_path is unavailable.
static inline bool exo_extract_zip_entry_fast(mz_zip_archive *zip,
                                              const char *zip_path,
                                              mz_uint file_idx,
                                              const char *dst_path,
                                              uint64_t *done_bytes,
                                              uint64_t total_bytes,
                                              exo_fast_progress_fn prog_cb,
                                              const char *prog_title,
                                              const char *prog_label)
{
	mz_zip_archive_file_stat st;
	if (!mz_zip_reader_file_stat(zip, file_idx, &st)) return false;

	// Fast path for tiny files (< 256 KiB): extract to memory & single POSIX write()
	if (st.m_uncomp_size < 256 * 1024 || !zip_path || !zip_path[0] ||
	    (st.m_method != 0 && st.m_method != MZ_DEFLATED)) {
		size_t sz = 0;
		void *mem = mz_zip_reader_extract_to_heap(zip, file_idx, &sz, 0);
		if (!mem && st.m_uncomp_size > 0) return false;
		int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (out_fd < 0) {
			if (mem) mz_free(mem);
			return false;
		}
		bool ok = (sz == 0) ? true : exo_write_all_fd(out_fd, (const uint8_t *)mem, sz);
		close(out_fd);
		if (mem) mz_free(mem);
		if (!ok) {
			unlink(dst_path);
			return false;
		}
		if (done_bytes) *done_bytes += st.m_uncomp_size;
		return true;
	}

	// Open raw input ZIP fd and locate payload after Local File Header
	int in_fd = open(zip_path, O_RDONLY);
	if (in_fd < 0) return false;

	uint8_t ldh[30];
	if (!exo_pread_exact(in_fd, st.m_local_header_ofs, ldh, 30) ||
	    ldh[0] != 0x50 || ldh[1] != 0x4B || ldh[2] != 0x03 || ldh[3] != 0x04) {
		close(in_fd);
		return false;
	}
	uint16_t fn_len = (uint16_t)(ldh[26] | (ldh[27] << 8));
	uint16_t ex_len = (uint16_t)(ldh[28] | (ldh[29] << 8));
	uint64_t data_off = st.m_local_header_ofs + 30ULL + fn_len + ex_len;
	uint64_t comp_rem = st.m_comp_size;

#if defined(__linux__)
	posix_fadvise(in_fd, (off_t)data_off, (off_t)comp_rem, POSIX_FADV_SEQUENTIAL);
#endif

	int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (out_fd < 0) {
		close(in_fd);
		return false;
	}

	// Start 2-core 4 MiB double-buffered writer thread
	ExoAsyncWriter writer;
	if (!writer.start(out_fd)) {
		close(out_fd);
		close(in_fd);
		unlink(dst_path);
		return false;
	}

	static const size_t IN_BUF_CAP = 2 * 1024 * 1024; // 2 MiB sequential ZIP reads
	std::vector<uint8_t> in_buf(IN_BUF_CAP);

	bool ok = true;
	int cur_slot = 0;
	uint64_t written_total = 0;
	uint64_t last_rep = done_bytes ? *done_bytes : 0;
	uint64_t cur_in_off = data_off;

	if (prog_cb && total_bytes > 0) {
		int pct = done_bytes ? (int)((*done_bytes * 100ULL) / total_bytes) : 1;
		if (pct < 1) pct = 1;
		if (pct > 99) pct = 99;
		prog_cb(prog_title ? prog_title : "Preparing", prog_label ? prog_label : "", pct, 100);
	}

	auto report_prog = [&](size_t added) {
		written_total += added;
		if (!done_bytes) return;
		*done_bytes += added;
		if (prog_cb && total_bytes > 0 && (*done_bytes - last_rep) >= (512 * 1024)) {
			last_rep = *done_bytes;
			int pct = (int)((*done_bytes * 100ULL) / total_bytes);
			if (pct < 1) pct = 1;
			if (pct > 99) pct = 99;
			prog_cb(prog_title ? prog_title : "Preparing", prog_label ? prog_label : "", pct, 100);
		}
	};

	if (st.m_method == 0) {
		// Uncompressed STORE entry: stream 4 MiB chunks straight to Core 1 writer
		while (comp_rem > 0 && ok) {
			uint8_t *dst_slot = writer.acquire_empty(cur_slot);
			if (!dst_slot) { ok = false; break; }
			size_t want = (comp_rem > ExoAsyncWriter::SLOT_CAP) ? ExoAsyncWriter::SLOT_CAP : (size_t)comp_rem;
			if (!exo_pread_exact(in_fd, cur_in_off, dst_slot, want)) { ok = false; break; }
			cur_in_off += want;
			comp_rem -= want;
			if (!writer.commit_full(cur_slot, want)) { ok = false; break; }
			report_prog(want);
			cur_slot = (cur_slot + 1) % ExoAsyncWriter::NUM_SLOTS;
		}
	} else {
		// Raw DEFLATE (method 8): inflate on Core 0 directly into 4 MiB output slots
#ifndef EXO_NO_ZLIB
		z_stream zs;
		memset(&zs, 0, sizeof(zs));
		if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
			ok = false;
		} else {
			uint8_t *dst_slot = writer.acquire_empty(cur_slot);
			size_t slot_used = 0;
			if (!dst_slot) ok = false;

			bool stream_done = false;
			while (ok && !stream_done) {
				if (zs.avail_in == 0 && comp_rem > 0) {
					size_t rlen = (comp_rem > IN_BUF_CAP) ? IN_BUF_CAP : (size_t)comp_rem;
					if (!exo_pread_exact(in_fd, cur_in_off, in_buf.data(), rlen)) {
						ok = false;
						break;
					}
					cur_in_off += rlen;
					comp_rem -= rlen;
					zs.next_in = in_buf.data();
					zs.avail_in = (uInt)rlen;
				}

				// Inflate in <= 512 KiB slices into the 4 MiB slot so progress bar updates smoothly
				size_t avail = ExoAsyncWriter::SLOT_CAP - slot_used;
				size_t step = (avail > 512 * 1024) ? (512 * 1024) : avail;
				zs.next_out = dst_slot + slot_used;
				zs.avail_out = (uInt)step;

				int zrc = inflate(&zs, Z_NO_FLUSH);
				size_t produced = step - (size_t)zs.avail_out;
				slot_used += produced;
				if (produced > 0) report_prog(produced);

				if (zrc == Z_STREAM_END) {
					stream_done = true;
				} else if (zrc != Z_OK && zrc != Z_BUF_ERROR) {
					ok = false;
					break;
				} else if (zrc == Z_BUF_ERROR && zs.avail_in == 0 && comp_rem == 0) {
					ok = false;
					break;
				}

				if (slot_used >= ExoAsyncWriter::SLOT_CAP || stream_done) {
					if (slot_used > 0) {
						if (!writer.commit_full(cur_slot, slot_used)) { ok = false; break; }
						cur_slot = (cur_slot + 1) % ExoAsyncWriter::NUM_SLOTS;
						slot_used = 0;
						if (!stream_done) {
							dst_slot = writer.acquire_empty(cur_slot);
							if (!dst_slot) { ok = false; break; }
						}
					}
				}
			}
			inflateEnd(&zs);
		}
#else
		// Fallback if built without zlib: miniz tinfl into 4 MiB slots
		tinfl_decompressor decomp;
		tinfl_init(&decomp);
		std::vector<uint8_t> dict(TINFL_LZ_DICT_SIZE);
		size_t dict_ofs = 0;
		size_t in_pos = 0, in_avail = 0;

		uint8_t *dst_slot = writer.acquire_empty(cur_slot);
		size_t slot_used = 0;
		if (!dst_slot) ok = false;

		bool stream_done = false;
		while (ok && !stream_done) {
			if (in_avail == 0 && comp_rem > 0) {
				size_t rlen = (comp_rem > IN_BUF_CAP) ? IN_BUF_CAP : (size_t)comp_rem;
				if (!exo_pread_exact(in_fd, cur_in_off, in_buf.data(), rlen)) { ok = false; break; }
				cur_in_off += rlen;
				comp_rem -= rlen;
				in_pos = 0;
				in_avail = rlen;
			}
			size_t in_b = in_avail;
			size_t out_b = TINFL_LZ_DICT_SIZE - dict_ofs;
			mz_uint32 tflags = (comp_rem > 0) ? TINFL_FLAG_HAS_MORE_INPUT : 0;
			tinfl_status tst = tinfl_decompress(&decomp, in_buf.data() + in_pos, &in_b,
			                                    dict.data(), dict.data() + dict_ofs, &out_b, tflags);
			in_pos += in_b;
			in_avail -= in_b;
			if (out_b > 0) {
				const uint8_t *p = dict.data() + dict_ofs;
				size_t rem = out_b;
				while (rem > 0 && ok) {
					size_t sp = ExoAsyncWriter::SLOT_CAP - slot_used;
					size_t tk = (rem < sp) ? rem : sp;
					memcpy(dst_slot + slot_used, p, tk);
					slot_used += tk; p += tk; rem -= tk;
					report_prog(tk);
					if (slot_used >= ExoAsyncWriter::SLOT_CAP) {
						if (!writer.commit_full(cur_slot, slot_used)) { ok = false; break; }
						cur_slot = (cur_slot + 1) % ExoAsyncWriter::NUM_SLOTS;
						slot_used = 0;
						dst_slot = writer.acquire_empty(cur_slot);
						if (!dst_slot) { ok = false; break; }
					}
				}
				dict_ofs = (dict_ofs + out_b) & (TINFL_LZ_DICT_SIZE - 1);
			}
			if (tst == TINFL_STATUS_DONE) {
				stream_done = true;
				if (slot_used > 0 && ok) {
					if (!writer.commit_full(cur_slot, slot_used)) ok = false;
				}
			} else if (tst < 0) {
				ok = false;
			}
		}
#endif
	}

	bool w_ok = writer.finish();
	close(out_fd);
	close(in_fd);
	if (!ok || !w_ok || written_total != st.m_uncomp_size) {
		unlink(dst_path);
		return false;
	}
	return true;
}

#endif // __EXO_FAST_IO_H__
