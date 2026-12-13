/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * ps4-vdisk: the map of Windows' disk files on the PS4 drive, for the hypervisor.
 *
 *   ps4-vdisk OUT.bin DISK.img [WINDOWS.iso]
 *
 * Both files are on the PS4's UFS2 partition, mounted (read-only is enough)
 * from a loop device on /dev/mapper/ps4hdd, Multiboot's dm-crypt mapping of it.
 * Writes a struct vd_cfg (vdisk.h): the mapping's AES-XTS key and IV offset
 * (from the kernel's dm table), where the partition starts on the drive, the
 * drive's size, and each file's extents in partition sectors (FIBMAP; every
 * block must be allocated). Needs CAP_SYS_ADMIN and CAP_SYS_RAWIO.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include "vdisk.h"

static void die(const char *m) { fprintf(stderr, "ps4-vdisk: %s\n", m); exit(1); }

static unsigned long read_ul(const char *path)
{
	FILE *f = fopen(path, "r");
	unsigned long v;
	if (!f || fscanf(f, "%lu", &v) != 1) { fprintf(stderr, "ps4-vdisk: %s\n", path); exit(1); }
	fclose(f);
	return v;
}

static uint8_t *blob;
static size_t blob_len, blob_cap = VD_CFG_MAX;

/* the dm-crypt table of /dev/mapper/ps4hdd */
static void crypt_table(struct vd_cfg *c, dev_t *backing)
{
	struct stat st;
	if (stat("/dev/mapper/ps4hdd", &st) || !S_ISBLK(st.st_mode))
		die("no /dev/mapper/ps4hdd (the PS4 drive is not unlocked)");
	int fd = open("/dev/mapper/control", O_RDWR);
	if (fd < 0)
		die("/dev/mapper/control");
	static union { struct dm_ioctl io; char b[16384]; } u;
	memset(&u, 0, sizeof u);
	u.io.version[0] = DM_VERSION_MAJOR;
	u.io.version[1] = 0;
	u.io.version[2] = 0;
	u.io.data_size = sizeof u;
	u.io.data_start = sizeof u.io;
	u.io.dev = st.st_rdev;
	u.io.flags = DM_STATUS_TABLE_FLAG;
	if (ioctl(fd, DM_TABLE_STATUS, &u.io))
		die("DM_TABLE_STATUS failed");
	close(fd);
	if (u.io.target_count != 1)
		die("ps4hdd is not one dm-crypt target");
	struct dm_target_spec *t = (struct dm_target_spec *)(u.b + u.io.data_start);
	if (strcmp(t->target_type, "crypt"))
		die("ps4hdd is not dm-crypt");
	char cipher[64], key[160], devs[64];
	unsigned long long iv, off;
	if (sscanf((char *)(t + 1), "%63s %159s %llu %63s %llu", cipher, key, &iv, devs, &off) != 5)
		die("could not read the dm-crypt table");
	if (strcmp(cipher, "aes-xts-plain64") || strlen(key) != 64)
		die("ps4hdd is not aes-xts-plain64 with a 256-bit key");
	for (int i = 0; i < 32; i++) {
		unsigned v;
		if (sscanf(key + 2 * i, "%2x", &v) != 1)
			die("odd key");
		c->key[i] = (unsigned char)v;
	}
	memset(key, 0, sizeof key);
	memset(&u, 0, sizeof u);
	unsigned ma, mi;
	if (sscanf(devs, "%u:%u", &ma, &mi) != 2) {     /* a path */
		struct stat sd;
		if (stat(devs, &sd))
			die("crypt device");
		ma = major(sd.st_rdev);
		mi = minor(sd.st_rdev);
	}
	*backing = makedev(ma, mi);
	c->iv_offset = iv;
	char p[PATH_MAX], q[PATH_MAX];
	snprintf(p, sizeof p, "/sys/dev/block/%u:%u/start", ma, mi);
	c->data_lba = read_ul(p) + off;
	snprintf(p, sizeof p, "/sys/dev/block/%u:%u", ma, mi);
	if (!realpath(p, q))
		die("sysfs");
	snprintf(p, sizeof p, "%s/size", dirname(q));
	c->drive_sectors = read_ul(p);
}

/* the filesystem holding f must be ps4hdd itself, or a loop device on it at offset 0 */
static void check_fs(int fd, dev_t crypt)
{
	struct stat st, sd;
	fstat(fd, &st);
	if (st.st_dev == crypt)
		return;
	char p[PATH_MAX], b[PATH_MAX];
	snprintf(p, sizeof p, "/sys/dev/block/%u:%u/loop/backing_file", major(st.st_dev), minor(st.st_dev));
	FILE *f = fopen(p, "r");
	if (!f || !fgets(b, sizeof b, f))
		die("the file is not on the PS4 drive (no loop device on ps4hdd)");
	fclose(f);
	b[strcspn(b, "\n")] = 0;
	snprintf(p, sizeof p, "/sys/dev/block/%u:%u/loop/offset", major(st.st_dev), minor(st.st_dev));
	if (stat(b, &sd) || !S_ISBLK(sd.st_mode) || sd.st_rdev != crypt || read_ul(p))
		die("the file is not on the PS4 drive (loop device not on ps4hdd at 0)");
}

static void map_file(struct vd_cfg *c, int u, const char *path, unsigned kind, dev_t crypt)
{
	int fd = open(path, O_RDONLY);
	struct stat st;
	int bsz;
	if (fd < 0 || fstat(fd, &st)) { perror(path); exit(1); }
	check_fs(fd, crypt);
	if (ioctl(fd, FIGETBSZ, &bsz) || bsz < 512 || bsz % 512)
		die("FIGETBSZ");
	unsigned long spb = bsz / 512, nb = (st.st_size + bsz - 1) / bsz;
	struct vd_unit *vu = &c->unit[u];
	vu->kind = kind;
	vu->bytes = st.st_size;
	vu->ext_off = blob_len;
	snprintf(vu->name, sizeof vu->name, "%s", kind == VD_CDROM ? "PS4 Windows DVD" : "PS4 Windows Disk");
	struct vd_ext *e = NULL;
	for (unsigned long i = 0; i < nb; i++) {
		int blk = (int)i;
		if (ioctl(fd, FIBMAP, &blk)) { fprintf(stderr, "ps4-vdisk: FIBMAP %s: %s\n", path, strerror(errno)); exit(1); }
		if (!blk) { fprintf(stderr, "ps4-vdisk: %s has a hole at block %lu\n", path, i); exit(1); }
		unsigned long part = (unsigned long)(unsigned)blk * spb;
		if (e && e->part + e->n == part) {
			e->n += spb;
			continue;
		}
		if (blob_len + sizeof *e > blob_cap)
			die("too many pieces (the file is too fragmented)");
		e = (struct vd_ext *)(blob + blob_len);
		blob_len += sizeof *e;
		e->file = i * spb;
		e->part = part;
		e->n = spb;
		vu->next++;
	}
	close(fd);
	fprintf(stderr, "%s: %lu MB, %u pieces\n", path, (unsigned long)(st.st_size >> 20), vu->next);
}

int main(int argc, char **argv)
{
	if (argc != 3 && argc != 4) {
		fprintf(stderr, "usage: %s OUT.bin DISK.img [WINDOWS.iso]\n", argv[0]);
		return 2;
	}
	blob = calloc(1, blob_cap);
	struct vd_cfg *c = (struct vd_cfg *)blob;
	blob_len = sizeof *c;
	c->magic = VD_MAGIC;
	c->version = VD_VERSION;
	dev_t backing, crypt;
	struct stat st;
	crypt_table(c, &backing);
	stat("/dev/mapper/ps4hdd", &st);
	crypt = st.st_rdev;
	map_file(c, 0, argv[2], VD_DISK, crypt);
	if (argc == 4)
		map_file(c, 1, argv[3], VD_CDROM, crypt);
	c->size = blob_len;
	fprintf(stderr, "partition at sector %lu, drive %lu sectors, IV offset %lu\n", c->data_lba, c->drive_sectors, c->iv_offset);
	char tmp[PATH_MAX];
	snprintf(tmp, sizeof tmp, "%s.tmp", argv[1]);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, blob, blob_len) != (ssize_t)blob_len || close(fd) || rename(tmp, argv[1]))
		die("could not write the map");
	memset(blob, 0, blob_len);
	return 0;
}
