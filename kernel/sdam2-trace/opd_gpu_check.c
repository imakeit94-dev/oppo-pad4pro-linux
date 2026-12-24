/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * E349 tiny static ARM64 DRM/MSM Adreno 830 userspace verification helper.
 * Opens /dev/dri/renderD128 (or argv[1]), queries DRM_IOCTL_VERSION and
 * DRM_IOCTL_MSM_GET_PARAM for GPU_ID, CHIP_ID, GMEM_SIZE, MAX_FREQ, NR_RINGS,
 * TIMESTAMP, HIGHEST_BANK_BIT, RAYTRACING, and AQE.
 *
 * Notice: querying MSM_PARAM_TIMESTAMP forces live GMU/GPU register read on
 * Adreno 830, proving real hardware command/GMU responsiveness from userspace!
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define DRM_IOCTL_BASE        'd'
#define DRM_COMMAND_BASE      0x40
#define DRM_IOWR(nr, type)    _IOWR(DRM_IOCTL_BASE, nr, type)

struct opd_drm_version {
	int version_major;
	int version_minor;
	int version_patchlevel;
	size_t name_len;
	char *name;
	size_t date_len;
	char *date;
	size_t desc_len;
	char *desc;
};

#define OPD_DRM_IOCTL_VERSION DRM_IOWR(0x00, struct opd_drm_version)

struct opd_drm_msm_param {
	uint32_t pipe;
	uint32_t param;
	uint64_t value;
	uint32_t len;
	uint32_t pad;
};

#define OPD_MSM_PIPE_3D0              0x10
#define OPD_DRM_IOCTL_MSM_GET_PARAM   DRM_IOWR(DRM_COMMAND_BASE + 0x00, struct opd_drm_msm_param)

static int query_param(int fd, uint32_t id, const char *name, uint64_t *out)
{
	struct opd_drm_msm_param p;
	memset(&p, 0, sizeof(p));
	p.pipe = OPD_MSM_PIPE_3D0;
	p.param = id;
	if (ioctl(fd, OPD_DRM_IOCTL_MSM_GET_PARAM, &p) != 0) {
		printf("  %-18s : ERR errno=%d (%s)\n", name, errno, strerror(errno));
		return -1;
	}
	printf("  %-18s : 0x%llx (%llu)\n", name,
	       (unsigned long long)p.value, (unsigned long long)p.value);
	if (out)
		*out = p.value;
	return 0;
}

int main(int argc, char **argv)
{
	const char *dev = argc >= 2 ? argv[1] : "/dev/dri/renderD128";
	int fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("OPD-GPU-CHECK FAIL open(%s) errno=%d (%s)\n", dev, errno, strerror(errno));
		return 1;
	}

	char name[64] = {0}, date[64] = {0}, desc[128] = {0};
	struct opd_drm_version ver;
	memset(&ver, 0, sizeof(ver));
	ver.name_len = sizeof(name) - 1;
	ver.name = name;
	ver.date_len = sizeof(date) - 1;
	ver.date = date;
	ver.desc_len = sizeof(desc) - 1;
	ver.desc = desc;

	if (ioctl(fd, OPD_DRM_IOCTL_VERSION, &ver) != 0) {
		printf("OPD-GPU-CHECK FAIL DRM_IOCTL_VERSION errno=%d (%s)\n", errno, strerror(errno));
		close(fd);
		return 2;
	}
	printf("OPD-GPU-CHECK dev=%s driver=%s %d.%d.%d (%s)\n",
	       dev, name, ver.version_major, ver.version_minor, ver.version_patchlevel, desc);

	uint64_t chip_id = 0, gmem = 0, ts1 = 0, ts2 = 0, rings = 0;
	int rc = 0;
	rc |= query_param(fd, 0x01, "GPU_ID", NULL);
	rc |= query_param(fd, 0x03, "CHIP_ID", &chip_id);
	rc |= query_param(fd, 0x02, "GMEM_SIZE", &gmem);
	rc |= query_param(fd, 0x04, "MAX_FREQ", NULL);
	rc |= query_param(fd, 0x07, "NR_RINGS", &rings);
	rc |= query_param(fd, 0x10, "HIGHEST_BANK_BIT", NULL);
	(void)query_param(fd, 0x11, "RAYTRACING", NULL);
	(void)query_param(fd, 0x17, "AQE", NULL);
	rc |= query_param(fd, 0x05, "TIMESTAMP_1", &ts1);
	usleep(10000);
	rc |= query_param(fd, 0x05, "TIMESTAMP_2", &ts2);
	(void)query_param(fd, 0x09, "FAULTS", NULL);
	(void)query_param(fd, 0x0a, "SUSPENDS", NULL);

	close(fd);
	if (rc == 0 && chip_id == 0x44050001ULL && gmem >= (12ULL << 20) && ts2 > ts1) {
		printf("OPD-GPU-CHECK PASS chip_id=0x%llx gmem=%llu MiB rings=%llu dt=%llu\n",
		       (unsigned long long)chip_id, (unsigned long long)(gmem >> 20),
		       (unsigned long long)rings, (unsigned long long)(ts2 - ts1));
		return 0;
	}
	printf("OPD-GPU-CHECK INCOMPLETE rc=%d chip_id=0x%llx gmem=%llu dt=%lld\n",
	       rc, (unsigned long long)chip_id, (unsigned long long)gmem,
	       (long long)(ts2 - ts1));
	return 3;
}
