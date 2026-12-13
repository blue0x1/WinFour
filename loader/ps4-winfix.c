/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * ps4-winfix: open Windows' own NTFS volume from Linux, to repair it before
 * Windows starts (for example to put a driver back when Windows freezes).
 *
 *   ps4-winfix DISK.img NAME   map the disk's largest "basic data" (NTFS)
 *                              partition as a device-mapper linear device and
 *                              print its device node (/dev/NAME)
 *   ps4-winfix -r NAME         remove that mapping again
 *
 * DISK.img is on the PS4's UFS2 partition, mounted read-only from a loop device
 * on /dev/mapper/ps4hdd (as for ps4-vdisk). The mapping points at the file's
 * own blocks on ps4hdd (FIBMAP), so writes go only inside the file, never to
 * the PS4's filesystem itself.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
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

static void die(const char *m) { fprintf(stderr, "ps4-winfix: %s (%s)\n", m, strerror(errno)); exit(1); }

static void dm_init(struct dm_ioctl *io, size_t size, const char *name)
{
	memset(io, 0, size);
	io->version[0] = DM_VERSION_MAJOR;
	io->data_size = size;
	io->data_start = sizeof *io;
	snprintf(io->name, sizeof io->name, "%s", name);
}

static int dm_fd(void)
{
	int fd = open("/dev/mapper/control", O_RDWR);
	if (fd < 0)
		die("/dev/mapper/control");
	return fd;
}

static int remove_map(const char *name)
{
	struct dm_ioctl io;
	int fd = dm_fd();
	dm_init(&io, sizeof io, name);
	if (ioctl(fd, DM_DEV_REMOVE, &io))
		die("DM_DEV_REMOVE");
	char p[300];
	snprintf(p, sizeof p, "/dev/%s", name);
	unlink(p);
	return 0;
}

static const uint8_t BASIC_DATA[16] = { 0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
					0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 };

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "-r"))
		return remove_map(argv[2]);
	if (argc != 3) {
		fprintf(stderr, "usage: %s DISK.img NAME | -r NAME\n", argv[0]);
		return 2;
	}
	struct stat crypt;
	if (stat("/dev/mapper/ps4hdd", &crypt) || !S_ISBLK(crypt.st_mode))
		die("no /dev/mapper/ps4hdd");
	int fd = open(argv[1], O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st))
		die(argv[1]);

	/* the GPT: the largest basic data partition */
	uint8_t h[512];
	if (pread(fd, h, 512, 512) != 512 || memcmp(h, "EFI PART", 8))
		die("no GPT on the disk");
	uint64_t ent_lba = *(uint64_t *)(h + 72);
	uint32_t nent = *(uint32_t *)(h + 80), esz = *(uint32_t *)(h + 84);
	if (esz < 128 || esz > 4096 || nent > 1024)
		die("odd GPT");
	uint8_t *ents = malloc((size_t)nent * esz);
	if (pread(fd, ents, (size_t)nent * esz, ent_lba * 512) != (ssize_t)nent * esz)
		die("GPT entries");
	uint64_t first = 0, last = 0;
	for (uint32_t i = 0; i < nent; i++) {
		uint8_t *e = ents + (size_t)i * esz;
		uint64_t f = *(uint64_t *)(e + 32), l = *(uint64_t *)(e + 40);
		if (!memcmp(e, BASIC_DATA, 16) && l > f && l - f > last - first) {
			first = f;
			last = l;
		}
	}
	if (!last)
		die("no basic data partition");
	uint64_t nsec = last - first + 1;
	if ((first + nsec) * 512 > (uint64_t)st.st_size)
		die("partition past the end of the file");
	fprintf(stderr, "ps4-winfix: NTFS partition at sector %llu, %llu MB\n",
		(unsigned long long)first, (unsigned long long)(nsec >> 11));

	/* the file's blocks on ps4hdd, as dm-linear targets for that sector range */
	int bsz;
	if (ioctl(fd, FIGETBSZ, &bsz) || bsz < 512 || bsz % 512)
		die("FIGETBSZ");
	uint64_t spb = bsz / 512;
	size_t cap = 1 << 20, len = sizeof(struct dm_ioctl);
	char *buf = calloc(1, cap);
	unsigned count = 0;
	struct dm_target_spec *t = NULL;
	uint64_t t_part = 0;                          /* t's first sector on ps4hdd */
	for (uint64_t s = first; s < first + nsec;) {
		int blk = (int)(s / spb);
		if (ioctl(fd, FIBMAP, &blk))
			die("FIBMAP");
		if (!blk) {
			errno = 0;
			die("the disk file has a hole");
		}
		uint64_t in = s % spb, n = spb - in;
		if (s + n > first + nsec)
			n = first + nsec - s;
		uint64_t part = (uint64_t)(unsigned)blk * spb + in;
		if (t && t_part + t->length == part) {
			t->length += n;
		} else {
			if (t) {                      /* finish the previous one */
				char *p = (char *)(t + 1);
				snprintf(p, 64, "%u:%u %llu", major(crypt.st_rdev), minor(crypt.st_rdev), (unsigned long long)t_part);
				size_t sz = sizeof *t + ((strlen(p) + 1 + 7) & ~7UL);
				t->next = sz;
				len += sz;
			}
			if (len + sizeof *t + 64 > cap) {    /* t is finished: buf may move */
				cap *= 2;
				if (!(buf = realloc(buf, cap)))
					die("memory");
				memset(buf + len, 0, cap - len);
			}
			t = (struct dm_target_spec *)(buf + len);
			t->sector_start = s - first;
			t->length = n;
			strcpy(t->target_type, "linear");
			t_part = part;
			count++;
		}
		s += n;
	}
	{
		char *p = (char *)(t + 1);
		snprintf(p, 64, "%u:%u %llu", major(crypt.st_rdev), minor(crypt.st_rdev), (unsigned long long)t_part);
		size_t sz = sizeof *t + ((strlen(p) + 1 + 7) & ~7UL);
		t->next = 0;
		len += sz;
	}
	close(fd);
	fprintf(stderr, "ps4-winfix: %u pieces\n", count);

	int c = dm_fd();
	struct dm_ioctl io;
	dm_init(&io, sizeof io, argv[2]);
	if (ioctl(c, DM_DEV_CREATE, &io))
		die("DM_DEV_CREATE");
	dev_t dev = io.dev;
	struct dm_ioctl *lo = (struct dm_ioctl *)buf;
	uint32_t total = len;
	dm_init(lo, sizeof *lo, argv[2]);
	lo->data_size = total;
	lo->target_count = count;
	if (ioctl(c, DM_TABLE_LOAD, lo)) {
		int e = errno;
		dm_init(&io, sizeof io, argv[2]);
		ioctl(c, DM_DEV_REMOVE, &io);
		errno = e;
		die("DM_TABLE_LOAD");
	}
	dm_init(&io, sizeof io, argv[2]);
	if (ioctl(c, DM_DEV_SUSPEND, &io))           /* no SUSPEND flag: resume = go live */
		die("resume");
	char p[300];
	snprintf(p, sizeof p, "/dev/%s", argv[2]);
	unlink(p);
	if (mknod(p, S_IFBLK | 0600, dev))
		die("mknod");
	printf("%s\n", p);
	return 0;
}
