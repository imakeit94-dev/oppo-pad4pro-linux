/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * E347/E349 static ARM64 userspace stager for /dev/opd_kexec_i9.
 * Works identically on Android (OPD2409 /data/local/tmp/) and host VM initrd.
 *
 * E349 upgrade: on real SM8750P (!vm_mode), queries live GICR_PROPBASER and
 * GICR_PENDBASER[0..7] via OPD_KEXEC_IOC_GET_GICR_LPI and injects them into
 * the staged DTB's FDT mem_rsvmap (/memreserve/) block in RAM so mainline
 * Linux 7.4 irq-gic-v3-its.c enables RDIST_FLAGS_RD_TABLES_PREALLOCATED and
 * brings up GICv3 ITS collections + PCIe/Wi-Fi 7 MSI interrupts across kexec.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "opd_kexec_gki66_uapi.h"
/* SPDX-License-Identifier: GPL-2.0-only
 * Isolated diagnostic loader only. Fixed, read-only sources. No heap or
 * sleeps here. Timestamps share CLOCK_MONOTONIC with the kernel observer.
 */
#include <time.h>

static void p0_sample(const char *phase)
{
	int saved = errno;
	char buf[4096];
	long long total = -1, avail = -1, free_kb = -1, some = -1, full = -1;
	struct timespec ts;
	unsigned long long when = 0;
	const char *files[] = {"/proc/meminfo", "/proc/pressure/memory"};

	for (unsigned int i = 0; i < 2; ++i) {
		int fd = open(files[i], O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n <= 0)
			continue;
		buf[n] = '\0';
		char *line = buf, *end;
		while ((end = strchr(line, '\n')) != NULL) {
			long long v;
			char *field;
			*end = '\0';
			if (sscanf(line, "MemTotal: %lld kB", &v) == 1)
				total = v;
			else if (sscanf(line, "MemFree: %lld kB", &v) == 1)
				free_kb = v;
			else if (sscanf(line, "MemAvailable: %lld kB", &v) == 1)
				avail = v;
			else if ((field = strstr(line, " total=")) &&
				 sscanf(field, " total=%lld", &v) == 1) {
				if (!strncmp(line, "some ", 5))
					some = v;
				if (!strncmp(line, "full ", 5))
					full = v;
			}
			line = end + 1;
		}
	}
	if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
		when = (unsigned long long)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
	printf("OPD-P0-M1 %s ns=%llu kib=%lld,%lld,%lld psi_us=%lld,%lld\n",
	       phase, when, total, free_kb, avail, some, full);
	fflush(stdout);
	errno = saved;
}

/* Check the complete fixed grammar before forwarding any bytes. */
static int v13_complete(const char *buf, size_t len)
{
	static const struct { const char *key; unsigned int count; } fields[] = {
		{"OPD-V13-K1 t=", 2}, {" ns=", 7}, {" blocks=", 5}, {" rej=", 2},
		{" err=", 9}, {" stop=", 5}, {" ext=", 3}, {" bytes=", 3},
		{" drop=", 8}, {" br1=", 2}, {" br2=", 2}, {" edge=", 2},
		{" ext_pre_b0=", 1}, {" max_ext=", 1}, {" rej_band=", 4},
		{" low_br2=", 2}, {" b3_sub=", 8}
	};
	size_t pos = 0;

	for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
		size_t n = strlen(fields[i].key);

		if (len - pos < n || memcmp(buf + pos, fields[i].key, n))
			return 0;
		pos += n;
		for (unsigned int j = 0; j < fields[i].count; j++) {
			size_t first;

			if (j && (pos == len || buf[pos++] != ','))
				return 0;
			first = pos;
			while (pos < len && buf[pos] >= '0' && buf[pos] <= '9')
				pos++;
			if (pos == first || pos - first > 20 ||
			    (pos - first == 20 && memcmp(buf + first, "18446744073709551615", 20) > 0))
				return 0;
		}
	}
	return pos + 1 == len && buf[pos] == '\n';
}

/* Only ioctls precede this on the fresh O_RDWR fd. A non-seekable misc
 * device may reject pread; plain read then starts at f_pos == 0. */
static int v13_capture(int fd)
{
	char buf[768];
	size_t used = 0;
	int positional = 1;

	while (used < sizeof(buf)) {
		ssize_t n = positional ?
			pread(fd, buf + used, sizeof(buf) - used, (off_t)used) :
			read(fd, buf + used, sizeof(buf) - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && positional && !used && errno == ESPIPE) {
			positional = 0;
			continue;
		}
		if (n <= 0)
			return -1;
		used += (size_t)n;
		if (buf[used - 1] == '\n') {
			if (used >= sizeof(buf) || !v13_complete(buf, used))
				return -1;
			return fwrite(buf, 1, used, stdout) == used && fflush(stdout) == 0 ? 0 : -1;
		}
	}
	return -1;
}


static uint8_t *slurp_file(const char *path, size_t *out_len)
{
	int fd = open(path, O_RDONLY);
	size_t cap = 65536, len = 0;
	uint8_t *buf;

	if (fd < 0) {
		perror(path);
		return NULL;
	}
	buf = malloc(cap);
	if (!buf) {
		close(fd);
		return NULL;
	}
	for (;;) {
		if (len == cap) {
			uint8_t *nb;

			cap *= 2;
			nb = realloc(buf, cap);
			if (!nb) {
				free(buf);
				close(fd);
				return NULL;
			}
			buf = nb;
		}
		ssize_t n = read(fd, buf + len, cap - len);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			perror("read");
			free(buf);
			close(fd);
			return NULL;
		}
		if (n == 0)
			break;
		len += (size_t)n;
	}
	close(fd);
	*out_len = len;
	return buf;
}

static uint64_t read_le64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t read_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p)
{
	return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

static void write_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void write_be64(uint8_t *p, uint64_t v)
{
	write_be32(p, (uint32_t)(v >> 32));
	write_be32(p + 4, (uint32_t)v);
}

static int fdt_append_memreserve(uint8_t **dtb_p, size_t *len_p,
				 const struct opd_kexec_mem_range *ranges,
				 uint32_t count)
{
	uint8_t *dtb = *dtb_p;
	size_t len = *len_p;

	if (!count)
		return 0;
	if (len < 40 || read_be32(dtb) != 0xd00dfeedU)
		return -1;

	uint32_t totalsize = read_be32(dtb + 4);
	uint32_t off_struct = read_be32(dtb + 8);
	uint32_t off_strings = read_be32(dtb + 12);
	uint32_t off_rsv = read_be32(dtb + 16);
	uint32_t version = read_be32(dtb + 20);

	if (version < 17 || totalsize > len || off_rsv < 40 || off_rsv + 16 > totalsize)
		return -1;

	/* Walk existing mem_rsvmap to locate (0, 0) terminator */
	uint32_t term_off = off_rsv;
	while (term_off + 16 <= totalsize) {
		uint64_t a = read_be64(dtb + term_off);
		uint64_t s = read_be64(dtb + term_off + 8);
		if (a == 0 && s == 0)
			break;
		term_off += 16;
	}
	if (term_off + 16 > totalsize)
		return -1;

	/* Filter out any range already covered in existing mem_rsvmap */
	struct opd_kexec_mem_range to_add[OPD_KEXEC_MAX_LPI_RANGES];
	uint32_t add_n = 0;
	for (uint32_t i = 0; i < count && add_n < OPD_KEXEC_MAX_LPI_RANGES; i++) {
		uint64_t b = ranges[i].base;
		uint64_t s = ranges[i].size;
		if (!b || !s)
			continue;
		int covered = 0;
		for (uint32_t p = off_rsv; p < term_off; p += 16) {
			uint64_t ea = read_be64(dtb + p);
			uint64_t es = read_be64(dtb + p + 8);
			if (b >= ea && b + s <= ea + es) {
				covered = 1;
				break;
			}
		}
		if (!covered) {
			to_add[add_n].base = b;
			to_add[add_n].size = s;
			add_n++;
		}
	}
	if (!add_n)
		return 0;

	uint32_t delta = add_n * 16U;
	size_t new_len = (size_t)totalsize + delta;
	if (new_len > OPD_KEXEC_MAX_DTB_BYTES)
		return -1;

	uint8_t *out = malloc(new_len);
	if (!out)
		return -1;

	memcpy(out, dtb, term_off);
	for (uint32_t i = 0; i < add_n; i++) {
		write_be64(out + term_off + i * 16U, to_add[i].base);
		write_be64(out + term_off + i * 16U + 8U, to_add[i].size);
	}
	memcpy(out + term_off + delta, dtb + term_off, totalsize - term_off);

	write_be32(out + 4, totalsize + delta);
	if (off_struct >= term_off)
		write_be32(out + 8, off_struct + delta);
	if (off_strings >= term_off)
		write_be32(out + 12, off_strings + delta);

	free(dtb);
	*dtb_p = out;
	*len_p = new_len;
	return (int)add_n;
}

static int ranges_overlap(uint64_t a_base, uint64_t a_size, uint64_t b_base, uint64_t b_size)
{
	return (a_base < b_base + b_size) && (b_base < a_base + a_size);
}

/*
 * Replace the top-level /memory (or /memory@*) node's `reg` property in-place
 * with exact dynamically harvested (base, size) extents (64-bit addr + size).
 */
static int fdt_replace_memory_reg(uint8_t **dtb_p, size_t *len_p,
				  const struct opd_kexec_mem_range *ranges,
				  uint32_t count)
{
	uint8_t *dtb = *dtb_p;
	size_t len = *len_p;

	if (!count || count > OPD_KEXEC_MAX_HARVEST_EXTENTS_V3)
		return -1;
	if (len < 40 || read_be32(dtb) != 0xd00dfeedU)
		return -1;

	uint32_t totalsize = read_be32(dtb + 4);
	uint32_t off_struct = read_be32(dtb + 8);
	uint32_t off_strings = read_be32(dtb + 12);
	uint32_t off_rsv = read_be32(dtb + 16);
	uint32_t version = read_be32(dtb + 20);
	uint32_t sz_strings = read_be32(dtb + 32);
	uint32_t sz_struct = read_be32(dtb + 36);

	if (version < 17 || totalsize > len ||
	    off_struct + sz_struct > totalsize || off_strings + sz_strings > totalsize)
		return -1;

	uint32_t pos = off_struct, end = off_struct + sz_struct;
	int depth = 0;
	int in_mem = 0;
	uint32_t found_hdr = 0, old_plen = 0, old_nameoff = 0;
	int found = 0;

	while (pos + 4 <= end) {
		uint32_t tok = read_be32(dtb + pos);
		pos += 4;
		if (tok == 1) { /* FDT_BEGIN_NODE */
			const char *name = (const char *)(dtb + pos);
			size_t nlen = strnlen(name, end - pos);
			pos = (pos + (uint32_t)nlen + 1U + 3U) & ~3U;
			depth++;
			if (depth == 2)
				in_mem = (strcmp(name, "memory") == 0 || strncmp(name, "memory@", 7) == 0);
		} else if (tok == 2) { /* FDT_END_NODE */
			if (depth == 2)
				in_mem = 0;
			if (depth > 0)
				depth--;
		} else if (tok == 3) { /* FDT_PROP */
			if (pos + 8 > end)
				break;
			uint32_t hdr_off = pos;
			uint32_t plen = read_be32(dtb + pos);
			uint32_t noff = read_be32(dtb + pos + 4);
			pos += 8;
			if (pos + plen > end || noff >= sz_strings)
				break;
			const char *k = (const char *)(dtb + off_strings + noff);
			if (depth == 2 && in_mem && strcmp(k, "reg") == 0 &&
			    plen >= 16U && (plen % 16U) == 0) {
				found = 1;
				found_hdr = hdr_off;
				old_plen = plen;
				old_nameoff = noff;
				break;
			}
			pos = (pos + plen + 3U) & ~3U;
		} else if (tok == 4) {
			continue;
		} else if (tok == 9) {
			break;
		} else {
			break;
		}
	}

	if (!found)
		return -1;

	uint32_t old_padded = (old_plen + 3U) & ~3U;
	uint32_t new_plen = count * 16U;
	uint32_t val_off = found_hdr + 8U;
	uint32_t tail_off = val_off + old_padded;
	if (tail_off > totalsize)
		return -1;

	int64_t delta = (int64_t)new_plen - (int64_t)old_padded;
	int64_t new_totalsize_s = (int64_t)totalsize + delta;
	if (new_totalsize_s < 40 || (uint64_t)new_totalsize_s > OPD_KEXEC_MAX_DTB_BYTES)
		return -1;

	size_t new_len = (size_t)new_totalsize_s;
	uint8_t *out = malloc(new_len);
	if (!out)
		return -1;

	memcpy(out, dtb, found_hdr);
	write_be32(out + found_hdr, new_plen);
	write_be32(out + found_hdr + 4U, old_nameoff);
	for (uint32_t i = 0; i < count; i++) {
		write_be64(out + val_off + i * 16U, ranges[i].base);
		write_be64(out + val_off + i * 16U + 8U, ranges[i].size);
	}
	memcpy(out + val_off + new_plen, dtb + tail_off, totalsize - tail_off);

	write_be32(out + 4, (uint32_t)new_len);
	write_be32(out + 36, (uint32_t)((int64_t)sz_struct + delta));
	if (off_strings >= tail_off)
		write_be32(out + 12, (uint32_t)((int64_t)off_strings + delta));
	if (off_rsv >= tail_off)
		write_be32(out + 16, (uint32_t)((int64_t)off_rsv + delta));

	free(dtb);
	*dtb_p = out;
	*len_p = new_len;
	return (int)count;
}

static void read_meminfo_mb(uint64_t *out_total_mb, uint64_t *out_free_mb, uint64_t *out_avail_mb)
{
	FILE *f = fopen("/proc/meminfo", "r");
	char line[128];
	uint64_t total_kb = 0, free_kb = 0, avail_kb = 0;

	if (f) {
		while (fgets(line, sizeof(line), f)) {
			unsigned long long v = 0;
			if (sscanf(line, "MemTotal: %llu kB", &v) == 1)
				total_kb = (uint64_t)v;
			else if (sscanf(line, "MemFree: %llu kB", &v) == 1)
				free_kb = (uint64_t)v;
			else if (sscanf(line, "MemAvailable: %llu kB", &v) == 1)
				avail_kb = (uint64_t)v;
		}
		fclose(f);
	}
	*out_total_mb = total_kb / 1024ULL;
	*out_free_mb = free_kb / 1024ULL;
	*out_avail_mb = avail_kb ? (avail_kb / 1024ULL) : *out_free_mb;
}

/*
 * Parse top-level /memory nodes from DTB and subtract any reserved-memory child
 * holes so auto-alloc places Image & DTB strictly inside clean unreserved RAM.
 */
static uint32_t fdt_extract_clean_mem_banks(const uint8_t *dtb, size_t len,
					    struct opd_kexec_mem_range *out,
					    uint32_t max_out)
{
	if (len > OPD_KEXEC_MAX_DTB_BYTES || len < 40 || read_be32(dtb) != 0xd00dfeedU)
		return 0;
	uint32_t totalsize = read_be32(dtb + 4);
	uint32_t off_struct = read_be32(dtb + 8);
	uint32_t off_strings = read_be32(dtb + 12);
	uint32_t sz_strings = read_be32(dtb + 32);
	uint32_t sz_struct = read_be32(dtb + 36);
	if (totalsize > len || (uint64_t)off_struct + sz_struct > totalsize || (uint64_t)off_strings + sz_strings > totalsize)
		return 0;

	struct opd_kexec_mem_range raw_banks[32];
	uint32_t raw_n = 0;
	struct opd_kexec_mem_range rsv_holes[64];
	uint32_t rsv_n = 0;

	uint32_t pos = off_struct, end = off_struct + sz_struct;
	int depth = 0, complete = 0;
	int in_mem = 0;
	int in_rsv_root = 0;
	int in_rsv_child = 0;

	while (pos + 4 <= end) {
		uint32_t tok = read_be32(dtb + pos);
		pos += 4;
		if (tok == 1) { /* FDT_BEGIN_NODE */
			const char *name = (const char *)(dtb + pos);
			size_t nlen = strnlen(name, end - pos);
			if (nlen == end - pos)
				return 0;
			pos = (pos + (uint32_t)nlen + 1U + 3U) & ~3U;
			depth++;
			if (depth == 2) {
				in_mem = (strcmp(name, "memory") == 0 || strncmp(name, "memory@", 7) == 0);
				in_rsv_root = (strcmp(name, "reserved-memory") == 0);
				in_rsv_child = 0;
			} else if (depth == 3 && in_rsv_root) {
				in_rsv_child = 1;
			}
		} else if (tok == 2) { /* FDT_END_NODE */
			if (depth == 3)
				in_rsv_child = 0;
			else if (depth == 2) {
				in_mem = 0;
				in_rsv_root = 0;
			}
			if (!depth)
				return 0;
			depth--;
		} else if (tok == 3) { /* FDT_PROP */
			if (pos + 8 > end)
				break;
			uint32_t plen = read_be32(dtb + pos);
			uint32_t noff = read_be32(dtb + pos + 4);
			pos += 8;
			if (plen > end - pos || noff >= sz_strings ||
			    !memchr(dtb + off_strings + noff, 0, sz_strings - noff))
				break;
			const char *k = (const char *)(dtb + off_strings + noff);
			if (strcmp(k, "reg") == 0) {
				if (((depth == 2 && in_mem) || (depth == 3 && in_rsv_child)) &&
				    (plen % 16U))
					return 0;
				if (depth == 2 && in_mem) {
					for (uint32_t o = 0; o < plen; o += 16) {
						uint64_t b = read_be64(dtb + pos + o);
						uint64_t s = read_be64(dtb + pos + o + 8);
						if (s > 0) {
							if (raw_n >= 32 || b + s < b)
								goto overflow;
							raw_banks[raw_n].base = b;
							raw_banks[raw_n].size = s;
							raw_n++;
						}
					}
				} else if (depth == 3 && in_rsv_child) {
					for (uint32_t o = 0; o < plen; o += 16) {
						uint64_t b = read_be64(dtb + pos + o);
						uint64_t s = read_be64(dtb + pos + o + 8);
						if (s > 0) {
							if (rsv_n >= 64 || b + s < b)
								goto overflow;
							rsv_holes[rsv_n].base = b;
							rsv_holes[rsv_n].size = s;
							rsv_n++;
						}
					}
				}
			}
			pos = (pos + plen + 3U) & ~3U;
		} else if (tok == 4) {
			continue;
		} else if (tok == 9) {
			complete = !depth;
			break;
		} else {
			break;
		}
	}

	if (!complete)
		return 0;

	/* Subtract any overlapping /reserved-memory holes from raw_banks */
	struct opd_kexec_mem_range cur[64];
	uint32_t cur_n = raw_n;
	memcpy(cur, raw_banks, cur_n * sizeof(cur[0]));

	for (uint32_t h = 0; h < rsv_n; h++) {
		uint64_t hb = rsv_holes[h].base;
		uint64_t he = hb + rsv_holes[h].size;
		struct opd_kexec_mem_range nxt[64];
		uint32_t nxt_n = 0;

		for (uint32_t i = 0; i < cur_n; i++) {
			uint64_t b = cur[i].base;
			uint64_t e = b + cur[i].size;
			if (he <= b || hb >= e) {
				if (nxt_n >= 64)
					goto overflow;
				nxt[nxt_n++] = cur[i];
			} else {
				if (hb > b) {
					if (nxt_n >= 64)
						goto overflow;
					nxt[nxt_n].base = b;
					nxt[nxt_n].size = hb - b;
					nxt_n++;
				}
				if (he < e) {
					if (nxt_n >= 64)
						goto overflow;
					nxt[nxt_n].base = he;
					nxt[nxt_n].size = e - he;
					nxt_n++;
				}
			}
		}
		cur_n = nxt_n;
		memcpy(cur, nxt, cur_n * sizeof(cur[0]));
	}

	/* Preserve the original largest-first traversal. Never truncate. */
	for (uint32_t i = 0; i < cur_n; i++) {
		for (uint32_t j = i + 1; j < cur_n; j++) {
			if (cur[j].size > cur[i].size) {
				struct opd_kexec_mem_range tmp = cur[i];
				cur[i] = cur[j];
				cur[j] = tmp;
			}
		}
	}

	if (cur_n > max_out)
		goto overflow;
	memcpy(out, cur, cur_n * sizeof(out[0]));
	return cur_n;

overflow:
	fprintf(stderr, "OPD-KEXEC-LOAD: DTB bank/range overflow, refusing partial list\n");
	return 0;
}

static uint32_t pick_fresh_nonce(void)
{
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) {
		for (int i = 0; i < 64; i++) {
			uint8_t b = 0;
			if (read(fd, &b, 1) == 1 && b >= 0x10 && b <= 0xfe && b != 0x4a) {
				close(fd);
				return (uint32_t)b;
			}
		}
		close(fd);
	}
	uint32_t fb = ((uint32_t)(getpid() ^ 0x55) & 0x7fU) | 0x20U;
	return fb == 0x4a ? 0x4b : fb;
}

static void write_sysfs_str(const char *path, const char *val)
{
	int sfd = open(path, O_WRONLY);
	if (sfd >= 0) {
		ssize_t ignored = write(sfd, val, strlen(val));
		(void)ignored;
		close(sfd);
	}
}

static void offline_secondary_cpus_psci(void)
{
	/*
	 * ARM64 machine_restart() calls smp_send_stop(), which parks CPUs 1..N
	 * in an infinite WFE loop WITHOUT calling PSCI CPU_OFF. When the kexec'd
	 * kernel later calls PSCI CPU_ON(1..N), EL3/Gunyah/Hypervisor returns
	 * PSCI_RET_ALREADY_ON (-4 -> -EINVAL / -22) and only CPU0 boots.
	 * Taking CPUs 1..N offline via sysfs runs psci_cpu_die() -> PSCI CPU_OFF
	 * immediately before LINUX_REBOOT_CMD_RESTART2.
	 */
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(0, &set);
	(void)sched_setaffinity(0, sizeof(set), &set);

	for (int cpu = 0; cpu < 16; cpu++) {
		char p[128];
		snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/core_ctl/enable", cpu);
		write_sysfs_str(p, "0\n");
		snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/core_ctl/min_cpus", cpu);
		write_sysfs_str(p, "0\n");
	}
	for (int pass = 0; pass < 6; pass++) {
		int any_online = 0;
		for (int cpu = 1; cpu < 16; cpu++) {
			char p[128];
			snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", cpu);
			int rfd = open(p, O_RDONLY);
			if (rfd < 0)
				continue;
			char c = '0';
			if (read(rfd, &c, 1) == 1 && c == '1') {
				any_online = 1;
				write_sysfs_str(p, "0\n");
			}
			close(rfd);
		}
		if (!any_online)
			break;
		usleep(20000);
	}
	int ofd = open("/sys/devices/system/cpu/online", O_RDONLY);
	if (ofd >= 0) {
		char buf[64];
		ssize_t n = read(ofd, buf, sizeof(buf) - 1);
		close(ofd);
		if (n > 0) {
			while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
				n--;
			buf[n] = '\0';
			printf("OPD-KEXEC-LOAD: pre-kexec online CPUs after PSCI CPU_OFF: %s\n", buf);
			fflush(stdout);
		}
	}
}

/* Decode into the stager's scratch array only. Never rewrite the DTB
 * until every entry and both kept totals agree with the original policy. */
static int v13_decode(const struct opd_kexec_harvest_req_v3 *h,
		      const struct opd_kexec_stage_req *stage, struct opd_kexec_mem_range *out)
{
	uint32_t prev = 0, low = 0, high = 0;

	if (!h->out_extent_count || h->out_extent_count > OPD_KEXEC_MAX_HARVEST_EXTENTS_V3)
		return -1;
	for (uint32_t i = 0; i < h->out_extent_count; i++) {
		uint32_t start = h->out_extents[i].start_2m, n = h->out_extents[i].len_2m;
		uint64_t pa = (uint64_t)start << 21, bytes = (uint64_t)n << 21;
		uint32_t j;

		if (!n || start < prev || start + n > 0xffffU ||
		    (start < 2048U && start + n > 2048U))
			return -1;
		for (j = 0; j < stage->mem_bank_count; j++) {
			const struct opd_kexec_mem_range *b = &stage->mem_banks[j];

			if (pa >= b->base && bytes <= b->size && pa - b->base <= b->size - bytes)
				break;
		}
		if (j == stage->mem_bank_count)
			return -1;
		prev = start + n;
		if (start < 2048U)
			low += n;
		else
			high += n;
		out[i] = (struct opd_kexec_mem_range){pa, bytes};
	}
	return low == h->out_low4g_2m && high == h->out_high_2m &&
	       h->out_dropped_2m <= 7168U && low + high + h->out_dropped_2m <= 7168U ? 0 : -1;
}

int main(int argc, char **argv)
{
	const char *img_path = NULL;
	const char *dtb_path = NULL;
	const char *dump_dtb_path = NULL;
	uint64_t dest_img = 0xa6000000ULL;
	uint64_t dest_dtb = 0xa7000000ULL;
	int auto_alloc = 0;
	int harvest_ram = 0;
	uint32_t arm = 0;
	uint32_t vm_mode = 0;
	uint32_t nonce = 0;
	int preserve_gicr_lpi = 1;
	int do_unarm = 0;
	int do_reboot_shell = 0;
	struct opd_kexec_mem_range test_rsv[OPD_KEXEC_MAX_LPI_RANGES];
	uint32_t test_rsv_n = 0;
	struct opd_kexec_mem_range ranges[OPD_KEXEC_MAX_HARVEST_EXTENTS_V3];
	uint32_t test_mem_n = 0;
	int fd;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--img") && i + 1 < argc) {
			img_path = argv[++i];
		} else if (!strcmp(argv[i], "--dtb") && i + 1 < argc) {
			dtb_path = argv[++i];
		} else if (!strcmp(argv[i], "--dest-img") && i + 1 < argc) {
			dest_img = strtoull(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "--dest-dtb") && i + 1 < argc) {
			dest_dtb = strtoull(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "--auto-alloc")) {
			auto_alloc = 1;
			dest_img = 0;
			dest_dtb = 0;
		} else if (!strcmp(argv[i], "--harvest-ram")) {
			harvest_ram = 1;
			auto_alloc = 1;
			dest_img = 0;
			dest_dtb = 0;
		} else if (!strcmp(argv[i], "--nonce") && i + 1 < argc) {
			nonce = (uint32_t)(strtoul(argv[++i], NULL, 0) & 0xffU);
		} else if (!strcmp(argv[i], "--arm")) {
			arm = 1;
		} else if (!strcmp(argv[i], "--vm")) {
			vm_mode = 1;
		} else if (!strcmp(argv[i], "--no-preserve-gicr-lpi")) {
			preserve_gicr_lpi = 0;
		} else if (!strcmp(argv[i], "--test-inject-rsv") && i + 1 < argc) {
			const char *spec = argv[++i];
			const char *colon = strchr(spec, ':');
			if (!colon || test_rsv_n >= OPD_KEXEC_MAX_LPI_RANGES) {
				fprintf(stderr, "bad --test-inject-rsv spec: %s\n", spec);
				return 2;
			}
			test_rsv[test_rsv_n].base = strtoull(spec, NULL, 0);
			test_rsv[test_rsv_n].size = strtoull(colon + 1, NULL, 0);
			test_rsv_n++;
		} else if (!strcmp(argv[i], "--test-replace-mem") && i + 1 < argc) {
			const char *spec = argv[++i];
			const char *colon = strchr(spec, ':');
			if (!colon || test_mem_n >= OPD_KEXEC_MAX_HARVEST_EXTENTS_V3) {
				fprintf(stderr, "bad --test-replace-mem spec: %s\n", spec);
				return 2;
			}
			ranges[test_mem_n].base = strtoull(spec, NULL, 0);
			ranges[test_mem_n].size = strtoull(colon + 1, NULL, 0);
			test_mem_n++;
		} else if (!strcmp(argv[i], "--dump-patched-dtb") && i + 1 < argc) {
			dump_dtb_path = argv[++i];
		} else if (!strcmp(argv[i], "--unarm")) {
			do_unarm = 1;
		} else if (!strcmp(argv[i], "--reboot-shell")) {
			do_reboot_shell = 1;
		} else {
			fprintf(stderr, "unknown arg: %s\n", argv[i]);
			return 2;
		}
	}

	/* Offline FDT patch test mode (no device open needed if --dump-patched-dtb without --img) */
	if (dump_dtb_path && !img_path && dtb_path) {
		size_t dtb_len = 0;
		uint8_t *dtb = slurp_file(dtb_path, &dtb_len);
		if (!dtb)
			return 1;
		int added = fdt_append_memreserve(&dtb, &dtb_len, test_rsv, test_rsv_n);
		if (added < 0) {
			fprintf(stderr, "OPD-KEXEC-LOAD: fdt_append_memreserve failed\n");
			free(dtb);
			return 1;
		}
		int replaced = 0;
		if (test_mem_n > 0) {
			replaced = fdt_replace_memory_reg(&dtb, &dtb_len, ranges, test_mem_n);
			if (replaced < 0) {
				fprintf(stderr, "OPD-KEXEC-LOAD: fdt_replace_memory_reg failed\n");
				free(dtb);
				return 1;
			}
		}
		int ofd = open(dump_dtb_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (ofd < 0 || write(ofd, dtb, dtb_len) != (ssize_t)dtb_len) {
			perror(dump_dtb_path);
			if (ofd >= 0)
				close(ofd);
			free(dtb);
			return 1;
		}
		close(ofd);
		printf("OPD-KEXEC-LOAD: DTB patched added=%d mem_extents=%d size=%zu -> %s\n",
		       added, replaced, dtb_len, dump_dtb_path);
		free(dtb);
		return 0;
	}

	fd = open(OPD_KEXEC_GKI66_DEV, O_RDWR);
	if (fd < 0) {
		perror(OPD_KEXEC_GKI66_DEV);
		return 1;
	}

	if (do_unarm) {
		if (ioctl(fd, OPD_KEXEC_IOC_UNARM) != 0) {
			perror("OPD_KEXEC_IOC_UNARM");
			close(fd);
			return 1;
		}
		printf("OPD-KEXEC-LOAD: unarmed cleanly\n");
		close(fd);
		return 0;
	}

	if (!img_path || !dtb_path) {
		fprintf(stderr, "usage: %s --img <Image> --dtb <dtb> [--dest-img PA] [--dest-dtb PA] [--arm] [--vm]\n", argv[0]);
		close(fd);
		return 2;
	}

	size_t img_len = 0, dtb_len = 0;
	uint8_t *img = slurp_file(img_path, &img_len);
	uint8_t *dtb = slurp_file(dtb_path, &dtb_len);
	if (!img || !dtb || img_len < 64 || dtb_len < 64) {
		fprintf(stderr, "OPD-KEXEC-LOAD: bad input files\n");
		free(img);
		free(dtb);
		close(fd);
		return 1;
	}

	if (memcmp(img + 0x38, "ARM\x64", 4) != 0) {
		fprintf(stderr, "OPD-KEXEC-LOAD: Image missing ARM64 magic\n");
		free(img);
		free(dtb);
		close(fd);
		return 1;
	}
	if (dtb[0] != 0xd0 || dtb[1] != 0x0d || dtb[2] != 0xfe || dtb[3] != 0xed) {
		fprintf(stderr, "OPD-KEXEC-LOAD: DTB missing FDT magic\n");
		free(img);
		free(dtb);
		close(fd);
		return 1;
	}

	uint64_t hdr_img_sz = read_le64(img + 0x10);
	uint64_t footprint = hdr_img_sz > img_len ? hdr_img_sz : (uint64_t)img_len;
	footprint = (footprint + 0x1fffffULL) & ~0x1fffffULL;

	if (!vm_mode && preserve_gicr_lpi) {
		struct opd_kexec_gicr_lpi_info lpi;
		memset(&lpi, 0, sizeof(lpi));
		if (ioctl(fd, OPD_KEXEC_IOC_GET_GICR_LPI, &lpi) != 0) {
			perror("OPD_KEXEC_IOC_GET_GICR_LPI");
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
		printf("OPD-KEXEC-LOAD: GICR LPI mask=0x%x id_bits=%u ranges=%u\n",
		       lpi.lpis_enabled_mask, lpi.lpi_id_bits, lpi.count);
		for (uint32_t i = 0; i < lpi.count; i++) {
			printf("  LPI[%u]: base=0x%llx size=0x%llx\n",
			       i, (unsigned long long)lpi.ranges[i].base,
			       (unsigned long long)lpi.ranges[i].size);
			if (!auto_alloc &&
			    (ranges_overlap(dest_img, footprint, lpi.ranges[i].base, lpi.ranges[i].size) ||
			     ranges_overlap(dest_dtb, dtb_len + 4096ULL, lpi.ranges[i].base, lpi.ranges[i].size))) {
				fprintf(stderr, "OPD-KEXEC-LOAD: dest overlaps GICR LPI table 0x%llx+0x%llx\n",
					(unsigned long long)lpi.ranges[i].base,
					(unsigned long long)lpi.ranges[i].size);
				free(img);
				free(dtb);
				close(fd);
				return 1;
			}
		}
		if (lpi.count > 0) {
			int added = fdt_append_memreserve(&dtb, &dtb_len, lpi.ranges, lpi.count);
			if (added < 0) {
				fprintf(stderr, "OPD-KEXEC-LOAD: failed to inject GICR LPI /memreserve/ into DTB\n");
				free(img);
				free(dtb);
				close(fd);
				return 1;
			}
			printf("OPD-KEXEC-LOAD: injected %d GICR LPI /memreserve/ entries (dtb=%zu B)\n",
			       added, dtb_len);
		}
	} else if (test_rsv_n > 0) {
		int added = fdt_append_memreserve(&dtb, &dtb_len, test_rsv, test_rsv_n);
		if (added < 0) {
			fprintf(stderr, "OPD-KEXEC-LOAD: test /memreserve/ injection failed\n");
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
		printf("OPD-KEXEC-LOAD: injected %d test /memreserve/ entries (dtb=%zu B)\n",
		       added, dtb_len);
	}

	if (!nonce)
		nonce = pick_fresh_nonce();

	struct opd_kexec_stage_req req;
	memset(&req, 0, sizeof(req));
	/* STAGE and HARVEST use the same original clean banks. The rewritten
	 * memory list describes owned extents, not the allocation policy. */
	if (auto_alloc) {
		req.mem_bank_count = fdt_extract_clean_mem_banks(dtb, dtb_len, req.mem_banks,
								 OPD_KEXEC_MAX_MEM_BANKS);
		if (!req.mem_bank_count) {
			fprintf(stderr, "OPD-KEXEC-LOAD: invalid original DTB banks\n");
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
	}
	if (harvest_ram) {
		struct opd_kexec_harvest_req_v3 hreq;
		uint64_t total_mb = 0, free_mb = 0, avail_mb = 0, budget_mb = 0, headroom_mb;

		memset(&hreq, 0, sizeof(hreq));
		hreq.vm_mode = vm_mode;
		hreq.allowed_bank_count = req.mem_bank_count;
		memcpy(hreq.allowed_banks, req.mem_banks, sizeof(req.mem_banks));
		read_meminfo_mb(&total_mb, &free_mb, &avail_mb);
		budget_mb = avail_mb > free_mb ? avail_mb : free_mb;
		headroom_mb = (vm_mode || total_mb < 2048ULL) ? 256ULL : 640ULL;
		if (budget_mb > headroom_mb + 64ULL)
			hreq.max_blocks = (uint32_t)((budget_mb - headroom_mb) / 4ULL);
		else
			hreq.max_blocks = 128U;
		if (hreq.max_blocks > OPD_KEXEC_MAX_HARVEST_BLOCKS)
			hreq.max_blocks = OPD_KEXEC_MAX_HARVEST_BLOCKS;
		hreq.min_low4g_blocks = (vm_mode || total_mb < 2048ULL) ? 32U : 120U;

		printf("OPD-KEXEC-LOAD: harvesting Stage-2-safe RAM (MemTotal=%lluMiB MemFree=%lluMiB MemAvail=%lluMiB headroom=%lluMiB cap=%u*4M low4g_target=%u*4M allowed_banks=%u)\n",
		       (unsigned long long)total_mb, (unsigned long long)free_mb,
		       (unsigned long long)avail_mb, (unsigned long long)headroom_mb,
		       hreq.max_blocks, hreq.min_low4g_blocks, hreq.allowed_bank_count);
		fflush(stdout);

		p0_sample("before");
		if (ioctl(fd, OPD_KEXEC_IOC_HARVEST_RAM_V3, &hreq) != 0) {
			int saved = errno;
			p0_sample("failed");
			if (saved == ENOTTY) {
				fprintf(stderr, "V13 ABI mismatch: module lacks HARVEST_RAM_V3, no fallback\n");
			} else {
				(void)v13_capture(fd);
				errno = saved;
				perror("OPD_KEXEC_IOC_HARVEST_RAM_V3");
			}
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
		p0_sample("after");
		if (v13_capture(fd) || v13_decode(&hreq, &req, ranges)) {
			fprintf(stderr, "OPD-KEXEC-LOAD: incomplete V13 telemetry or invalid compact extents, aborting\n");
			if (ioctl(fd, OPD_KEXEC_IOC_UNARM) != 0)
				perror("OPD_KEXEC_IOC_UNARM");
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
		uint64_t low4g_mb = hreq.out_low4g_2m * 2ULL, high_mb = hreq.out_high_2m * 2ULL;
		printf("OPD-KEXEC-LOAD: harvested %u extents: low4g=%lluMiB high=%lluMiB total=%lluMiB dropped=%uMiB proof=0x%llx\n",
		       hreq.out_extent_count,
		       (unsigned long long)low4g_mb, (unsigned long long)high_mb,
		       (unsigned long long)(low4g_mb + high_mb),
		       hreq.out_dropped_2m * 2U, (unsigned long long)hreq.out_read_proof);
		for (uint32_t i = 0; i < hreq.out_extent_count; i++) {
			printf("  SAFE[%u]: 0x%llx..0x%llx (%llu MiB)\n",
			       i, (unsigned long long)ranges[i].base,
			       (unsigned long long)(ranges[i].base + ranges[i].size),
			       (unsigned long long)(ranges[i].size >> 20));
		}
		if (fdt_replace_memory_reg(&dtb, &dtb_len, ranges, hreq.out_extent_count) < 0) {
			fprintf(stderr, "OPD-KEXEC-LOAD: failed to rewrite DTB /memory/reg\n");
			(void)ioctl(fd, OPD_KEXEC_IOC_UNARM);
			free(img);
			free(dtb);
			close(fd);
			return 1;
		}
		printf("OPD-KEXEC-LOAD: rewrote DTB /memory/reg with %u Stage-2-verified extents (dtb=%zu B)\n",
		       hreq.out_extent_count, dtb_len);
		fflush(stdout);
	}

	req.img_uaddr = (uint64_t)(uintptr_t)img;
	req.img_size = (uint64_t)img_len;
	req.dtb_uaddr = (uint64_t)(uintptr_t)dtb;
	req.dtb_size = (uint64_t)dtb_len;
	req.dest_img_pa = dest_img;
	req.dest_dtb_pa = dest_dtb;
	req.img_footprint = footprint;
	req.arm_on_reboot = arm;
	req.vm_mode = vm_mode;
	req.nonce = nonce;
	if (auto_alloc) {
		printf("OPD-KEXEC-LOAD: auto-alloc enabled, extracted %u clean DTB /memory banks\n",
		       req.mem_bank_count);
		for (uint32_t i = 0; i < req.mem_bank_count; i++) {
			printf("  MEM[%u]: 0x%llx..0x%llx (%.2f MiB)\n",
			       i, (unsigned long long)req.mem_banks[i].base,
			       (unsigned long long)(req.mem_banks[i].base + req.mem_banks[i].size),
			       (double)req.mem_banks[i].size / (1024.0 * 1024.0));
		}
	}

	if (ioctl(fd, OPD_KEXEC_IOC_STAGE, &req) != 0) {
		perror("OPD_KEXEC_IOC_STAGE");
		free(img);
		free(dtb);
		close(fd);
		return 1;
	}

	printf("OPD-KEXEC-LOAD: OK img=%zu footprint=0x%llx dtb=%zu dest_img=0x%llx dest_dtb=0x%llx arm=%u vm=%u nonce=0x%02x auto=%d\n",
	       img_len, (unsigned long long)footprint, dtb_len,
	       (unsigned long long)req.out_dest_img_pa, (unsigned long long)req.out_dest_dtb_pa,
	       arm, vm_mode, nonce, auto_alloc);
	fflush(stdout);

	free(img);
	free(dtb);
	close(fd);

	if (do_reboot_shell) {
		printf("OPD-KEXEC-LOAD: triggering LINUX_REBOOT_CMD_RESTART2 cmd='shell'\n");
		fflush(stdout);
		sync();
		usleep(50000);
		offline_secondary_cpus_psci();
		syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
			LINUX_REBOOT_CMD_RESTART2, "shell");
		fprintf(stderr, "OPD-KEXEC-LOAD: reboot returned!\n");
		return 3;
	}
	return 0;
}
