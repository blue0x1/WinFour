/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * The virtual disks for Windows: files on the PS4's own (encrypted) drive.
 * ps4-vdisk (Linux) writes this block, ps4-uefi-boot loads it into the crash
 * region, the hypervisor serves the files to the guest as SATA devices of a
 * virtual AHCI controller, reading and writing the drive itself.
 *
 * The drive's UFS2 partition is AES-XTS-128 (dm-crypt aes-xts-plain64, 512-byte
 * sectors): partition sector s is drive sector data_lba + s, tweak s + iv_offset.
 */
#ifndef VDISK_H
#define VDISK_H

#define VD_MAGIC   0x4B534456u     /* "VDSK" */
#define VD_VERSION 1
#define VD_DISK    1               /* a hard disk, 512-byte sectors, read/write */
#define VD_CDROM   2               /* an ATAPI DVD, 2048-byte sectors, read-only */
#define VD_UNITS   2

struct vd_ext {                    /* in 512-byte sectors */
	unsigned long file;        /* first sector in the file */
	unsigned long part;        /* where it is in the partition */
	unsigned long n;           /* sectors */
};

struct vd_unit {
	unsigned int kind;         /* VD_DISK, VD_CDROM, 0 = none */
	unsigned int next;         /* extents */
	unsigned long bytes;       /* the file's size */
	unsigned long ext_off;     /* offset of its first struct vd_ext from the start of this block */
	char name[40];             /* for the IDENTIFY model string */
};

struct vd_cfg {
	unsigned int magic, version;
	unsigned long size;        /* of the whole block */
	unsigned long data_lba;    /* the partition's first sector on the drive (+ the crypt offset) */
	unsigned long iv_offset;
	unsigned long drive_sectors;  /* the whole drive: which AHCI port it is on */
	unsigned char key[32];     /* XTS: data key, tweak key */
	struct vd_unit unit[VD_UNITS];
};

#define VD_CFG_MAX 0x700000        /* at crash region + 16 MB */
#define VD_DMA_OFF 0x700000        /* then 1 MB for the hypervisor's own AHCI DMA */
#define VD_AREA    0x800000

#endif
