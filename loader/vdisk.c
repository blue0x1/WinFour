/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * Windows' disks: files on the PS4's own drive (included by hv.c).
 *
 * The guest gets a virtual AHCI controller (PCI 00:14.1 on the PS4, in place
 * of the hidden Ethernet function) with up to two devices: a hard disk backed
 * by /user/home/windows-disk.img and an ATAPI DVD backed by the Windows ISO.
 * Its registers are a trapped page (nested paging); a command runs when the
 * guest writes PxCI, at once, before the guest goes on. The hypervisor reads
 * and writes the files' sectors on the drive itself (the southbridge's AHCI,
 * 00:14.7 BAR2, polled) and does the drive's AES-XTS, so the guest sees plain
 * data. Linux (ps4-vdisk) found the sectors and the key; see vdisk.h.
 */
#include "vdisk.h"
#include "aeskey.c"

extern void aes_prepare(u8 *keys);
extern void aes_xts_sectors(u8 *buf, u64 count, u64 sector, u8 *keys, int enc);

#define F_BENCH_DISK 4096       /* bench: the "PS4 drive" is QEMU's -device ahci at 00:09.0 (hidden) */

static struct vd_cfg *vd;       /* 0: no virtual disks */
static u8 *vd_dma;              /* 1 MB below 2 GB: our command list, FIS, table, bounce buffer */
static u8 xts_keys[528] __attribute__((aligned(16)));
static u32 vd_state;            /* row 30: 1 cfg, 2 AES, 4 drive found, 8 port started, 16 mapped, port << 8, errors << 16 */
static u32 vd_cmds, vd_errs, vd_last, vd_npfs, vd_msis, vd_rd_mb, vd_wr_mb;
/* a time budget (TSC, 0 = none) for one vd_work run: how long the worker CPU
   stays away from Windows while the drive works. */
static volatile u64 vd_dl;
/* v68: drive commands run with the global hv lock released. A PxCI write only
   marks the port pending (vd_pend); vd_work() runs it at the end of an exit, and
   only the drive transfer itself (hd_rw/hd_cmd) runs unlocked (vd_off = 1), so
   all of the virtual AHCI's state is still changed under the lock. vd_busy keeps
   it to one worker; va_gen counts resets, so a command whose port was reset
   while its drive transfer ran does not report back. */
static volatile u32 vd_pend, vd_busy, va_gen;
static int vd_off, vd_lost;      /* vd_lost: this command's port was reset mid-transfer */
static u64 vd_rd_sec, vd_wr_sec;
/* rows 36-41: the drive's first error (cmd | TFD << 8 | timed out << 24 | which try << 28), its PxIS, PxSERR,
   LBA; the last error; the slowest command (ms) | commands that needed a retry << 16 */
static u32 hd_e1, hd_e1_is, hd_e1_serr, hd_e1_lba, hd_e2, hd_slow_ms, hd_retried;
static u64 iommu_dt[1024];
static u32 pm_cap, pm_blocks, hd_heals;     /* 00:14.7's power management capability; D3 writes kept from it; repairs */
static u32 pci_rd32(int dev, int fn, int off);
static void pci_wr32(int dev, int fn, int off, u32 v);
static int vd_pm_guard(void) { return vd && !(flags & F_BENCH_DISK) && pm_cap; }

#define BOUNCE_OFF 0x10000
#define BOUNCE_SEC 1024         /* 512 KB */

/* ---- the drive: the southbridge's AHCI, polled ------------------------------ */

static volatile u32 *hp;        /* the drive's port registers */
static u32 hcap;

#define HP(o) hp[(o) / 4]

static int hd_wait(volatile u32 *r, u32 mask, u32 want, u64 us)
{
	u64 t0 = rdtsc(), lim = tsc_hz / 1000000 * us;
	while ((*r & mask) != want)
		if (rdtsc() - t0 > lim)
			return 0;
	return 1;
}

static void hd_delay(u64 us)
{
	u64 t0 = rdtsc(), lim = tsc_hz / 1000000 * us;
	while (rdtsc() - t0 < lim)
		__asm__ volatile("pause");
}

/* stop the port, our command list and FIS area, clear errors, start it */
static int hd_port_start(void)
{
	HP(0x18) &= ~1u;
	hd_wait(&HP(0x18), 1u << 15, 0, 500000);
	HP(0x18) &= ~0x10u;
	hd_wait(&HP(0x18), 1u << 14, 0, 500000);
	u64 d = (u64)vd_dma;
	HP(0x00) = (u32)d;
	HP(0x04) = (u32)(d >> 32);
	HP(0x08) = (u32)(d + 0x400);
	HP(0x0C) = (u32)((d + 0x400) >> 32);
	HP(0x14) = 0;
	HP(0x30) = 0xFFFFFFFF;
	HP(0x10) = 0xFFFFFFFF;
	HP(0x18) |= 0x10u;
	if ((HP(0x20) & 0x88) && HP(0x24) != 0xFFFFFFFF) {      /* busy: command list override */
		if (hcap & (1u << 24)) {
			HP(0x18) |= 8u;
			hd_wait(&HP(0x18), 8u, 0, 500000);
		}
	}
	if ((HP(0x20) & 0x88) || HP(0x24) == 0xFFFFFFFF) {      /* still busy, or no signature yet: COMRESET */
		{
			HP(0x2C) = (HP(0x2C) & ~0xFu) | 1;
			hd_delay(2000);
			HP(0x2C) &= ~0xFu;
			hd_wait(&HP(0x28), 0xF, 3, 1000000);
			hd_wait(&HP(0x20), 0x88, 0, vd_dl ? 2000000 : 10000000);   /* inside vd_work: a short COMRESET wait (the worker CPU is away from Windows) */
			HP(0x30) = 0xFFFFFFFF;
			HP(0x10) = 0xFFFFFFFF;
		}
	}
	if (HP(0x20) & 0x88)
		return 0;
	HP(0x18) |= 1u;
	return 1;
}

/* the southbridge's DMA may not be snooped: write back / drop the CPU's copies of a buffer */
static void hd_flush(const void *p, u64 n)
{
	for (u64 a = (u64)p & ~63UL; a < (u64)p + n; a += 64)
		__asm__ volatile("clflush (%0)" :: "r"(a) : "memory");
	__asm__ volatile("mfence" ::: "memory");
}

/* one command, data to/from the bounce buffer (or the IDENTIFY page) */
static u32 hd_try;
static int hd_cmd(u8 cmd, u64 lba, u32 count, u64 buf, u32 bytes, int write)
{
	u32 *cl = (u32 *)vd_dma;
	u8 *ct = vd_dma + 0x800;
	u64 c = (u64)ct;
	if (!(flags & F_BENCH_DISK)) {          /* the function on, decoding and mastering (Windows owns its config too) */
		/* v68: ports 0xCF8/0xCFC are shared with every other CPU: take the lock
		   for each config access when the drive work runs unlocked */
		if (vd_off) hv_lock();
		u32 pcmd = pci_rd32(0x14, 7, 4), pmcsr = pm_cap ? pci_rd32(0x14, 7, pm_cap + 4) : 0;
		if (vd_off) hv_unlock();
		if ((pcmd & 6) != 6 || (pmcsr & 3)) {
			if (pmcsr & 3) {
				if (vd_off) hv_lock();
				pci_wr32(0x14, 7, pm_cap + 4, pmcsr & ~3u & ~0x8000u);
				if (vd_off) hv_unlock();
				hd_delay(10000);
			}
			if (vd_off) hv_lock();
			pci_wr32(0x14, 7, 4, (pci_rd32(0x14, 7, 4) & 0xFFFF) | 6);
			if (vd_off) hv_unlock();
			hd_heals++;
			hd_port_start();
		}
	}
	for (int i = 0; i < 0x90; i++)
		ct[i] = 0;
	cl[0] = 5 | (write ? 1u << 6 : 0) | (bytes ? 1u << 16 : 0);
	cl[1] = 0;
	cl[2] = (u32)c;
	cl[3] = (u32)(c >> 32);
	ct[0] = 0x27;
	ct[1] = 0x80;
	ct[2] = cmd;
	ct[4] = (u8)lba;
	ct[5] = (u8)(lba >> 8);
	ct[6] = (u8)(lba >> 16);
	ct[7] = 0x40;
	ct[8] = (u8)(lba >> 24);
	ct[9] = (u8)(lba >> 32);
	ct[10] = (u8)(lba >> 40);
	ct[12] = (u8)count;
	ct[13] = (u8)(count >> 8);
	u32 *prd = (u32 *)(ct + 0x80);
	prd[0] = (u32)buf;
	prd[1] = (u32)(buf >> 32);
	prd[3] = bytes - 1;
	hd_flush(vd_dma, 0x900);                 /* command list, FIS area, table */
	if (bytes)
		hd_flush((void *)buf, bytes);    /* written data out, no stale lines for read data */
	HP(0x10) = 0xFFFFFFFF;
	HP(0x38) = 1;
	u64 t0 = rdtsc(), lim = vd_dl ? tsc_hz * 4 : tsc_hz * 20;    /* inside vd_work: cap a command at 4 s, then hd_port_start stops the port and Windows retries */
	while (HP(0x38) & 1) {
		if (HP(0x10) & 0x78000000u)
			break;
		if (rdtsc() - t0 > lim)
			break;
	}
	u32 ms = (u32)((rdtsc() - t0) / (tsc_hz / 1000));
	if (ms > hd_slow_ms)
		hd_slow_ms = ms;
	if (bytes && !write)
		hd_flush((void *)buf, bytes);    /* read what the drive put in memory */
	if ((HP(0x38) & 1) || (HP(0x20) & 0x89) || (HP(0x10) & 0x78000000u)) {
		u32 e = cmd | (HP(0x20) & 0xFFFF) << 8 | ((HP(0x38) & 1) ? 1u << 24 : 0) | (hd_try & 0xF) << 28;
		if (!vd_errs) {
			hd_e1 = e;
			hd_e1_is = HP(0x10);
			hd_e1_serr = HP(0x30);
			hd_e1_lba = (u32)lba;
		}
		hd_e2 = e;
		vd_errs++;
		hd_port_start();
		return 0;
	}
	return 1;
}

/* drive sectors through the bounce buffer, 2 tries */
static int hd_rw(u64 lba, u32 n, int write)
{
	u64 b = (u64)vd_dma + BOUNCE_OFF;
	for (hd_try = 0; hd_try < 5; hd_try++) {
		if (vd_dl && rdtsc() > vd_dl)   /* vd_work's budget spent (nothing in flight here): fail, Windows retries */
			break;
		if (hd_try >= 2) {              /* a full reset of the link, then a short rest */
			HP(0x18) &= ~1u;
			hd_wait(&HP(0x18), 1u << 15, 0, 500000);
			HP(0x2C) = (HP(0x2C) & ~0xFu) | 1;
			hd_delay(2000);
			HP(0x2C) &= ~0xFu;
			hd_wait(&HP(0x28), 0xF, 3, 1000000);
			hd_wait(&HP(0x20), 0x88, 0, vd_dl ? 2000000 : 10000000);   /* inside vd_work: a short reset wait */
			hd_port_start();
			hd_delay(100000 * hd_try);
		}
		if (hd_cmd(write ? 0x35 : 0x25, lba, n, b, n * 512, write)) {
			if (hd_try)
				hd_retried++;
			hd_try = 0;
			return 1;
		}
	}
	hd_try = 0;
	return 0;
}

/* v68: the drive transfer of a Windows command, with the global lock released
   while the drive works (vd_work holds it otherwise). Outside vd_work: as before. */
static int hd_rw_off(u64 lba, u32 n, int write)
{
	if (vd_busy != C->index + 1)    /* not the worker: as before */
		return hd_rw(lba, n, write);
	vd_off = 1;
	hv_unlock();
	int r = hd_rw(lba, n, write);
	hv_lock();
	vd_off = 0;
	return r;
}
static void hd_flush_off(void)
{
	if (vd_busy != C->index + 1) {  /* not the worker: as before */
		hd_cmd(0xEA, 0, 0, 0, 0, 0);
		return;
	}
	vd_off = 1;
	hv_unlock();
	hd_cmd(0xEA, 0, 0, 0, 0, 0);
	hv_lock();
	vd_off = 0;
}

static u64 bar_of(u32 dev, u32 fn, int i);
static u32 pci_rd32(int dev, int fn, int off);
static void pci_wr32(int dev, int fn, int off, u32 v)
{
	outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (off & 0xFC));
	outl(0xCFC, v);
}

/* find the port whose drive has the size Linux saw */
static void hd_init(void)
{
	u32 dv = (flags & F_BENCH_DISK) ? 9 : 0x14, fn = (flags & F_BENCH_DISK) ? 0 : 7;
	u64 abar = bar_of(dv, fn, (flags & F_BENCH_DISK) ? 5 : 2);
	pci_wr32(dv, fn, 4, pci_rd32(dv, fn, 4) | 6);     /* memory decode, bus master */
	if (flags & F_DEBUGCON) {
		dputs("hv: vd abar ");
		dhex(abar);
		dputs(" cmd ");
		dhex(pci_rd32(dv, fn, 4));
		dputs("\n");
	}
	if (!abar)
		return;
	volatile u32 *g = (volatile u32 *)abar;
	if (g[0] == 0xFFFFFFFF)
		return;
	hcap = g[0];
	g[1] |= 1u << 31;               /* AHCI enable */
	g[1] &= ~2u;                    /* no interrupts: we poll */
	u32 pi = g[3];
	for (int p = 0; p < 32; p++) {
		if (!(pi & 1u << p))
			continue;
		hp = (volatile u32 *)(abar + 0x100 + p * 0x80);
		if (flags & F_DEBUGCON) {
			dputs("hv: vd port ");
			dhex((u64)p << 32 | HP(0x28));
			dputs(" sig ");
			dhex(HP(0x24));
			dputs(" tfd ");
			dhex(HP(0x20));
			dputs(" cmd ");
			dhex(HP(0x18));
			dputs("\n");
		}
		if ((HP(0x28) & 0xF) != 3 || HP(0x24) == 0xEB140101)
			continue;
		if (!hd_port_start() || HP(0x24) != 0x101)
			continue;
		u64 id = (u64)vd_dma + 0x1000;
		u16 *w = (u16 *)id;
		for (int i = 0; i < 256; i++)
			w[i] = 0;
		if (!hd_cmd(0xEC, 0, 0, id, 512, 0))
			continue;
		u64 n = (w[83] & (1u << 10)) ? (u64)w[100] | (u64)w[101] << 16 | (u64)w[102] << 32 | (u64)w[103] << 48
					      : (u64)w[60] | (u64)w[61] << 16;
		if (flags & F_DEBUGCON) {
			dputs("hv: vd identify sectors ");
			dhex(n);
			dputs("\n");
		}
		if (vd->drive_sectors && n != vd->drive_sectors)
			continue;
		vd_state |= 4 | 8 | (u32)p << 8;
		return;
	}
	hp = 0;
}

/* ---- file sectors -> drive sectors, AES-XTS ---------------------------------- */

static struct vd_ext *vd_find(int u, u64 s)
{
	struct vd_ext *e = (struct vd_ext *)((u8 *)vd + vd->unit[u].ext_off);
	u32 lo = 0, hi = vd->unit[u].next;
	while (lo < hi) {
		u32 m = (lo + hi) / 2;
		if (s < e[m].file)
			hi = m;
		else if (s >= e[m].file + e[m].n)
			lo = m + 1;
		else
			return &e[m];
	}
	return 0;
}

/* the guest's scatter list (AHCI PRDT): copy len bytes at offset off */
static void prd_xfer(u32 *prd, u32 n, u64 off, u8 *buf, u64 len, int to_guest)
{
	for (u32 i = 0; i < n && len; i++) {
		u64 a = (u64)prd[i * 4] | (u64)prd[i * 4 + 1] << 32;
		u64 sz = (prd[i * 4 + 3] & 0x3FFFFF) + 1;
		if (off >= sz) {
			off -= sz;
			continue;
		}
		a += off;
		sz -= off;
		off = 0;
		if (sz > len)
			sz = len;
		if (to_guest)
			memcpy((void *)a, buf, sz);
		else
			memcpy(buf, (void *)a, sz);
		buf += sz;
		len -= sz;
	}
}

static u64 prd_total(u32 *prd, u32 n)
{
	u64 t = 0;
	for (u32 i = 0; i < n; i++)
		t += (prd[i * 4 + 3] & 0x3FFFFF) + 1;
	return t;
}

/* n file sectors (512 bytes) from sector s of unit u, to or from the guest's buffers at byte off */
static int vd_io(int u, u64 s, u64 n, u32 *prd, u32 nprd, u64 off, int write)
{
	u8 *b = vd_dma + BOUNCE_OFF;
	u32 g = va_gen;
	while (n) {
		struct vd_ext *e = vd_find(u, s);
		if (!e)
			return 0;
		u64 k = e->file + e->n - s, p = e->part + (s - e->file);
		if (k > n)
			k = n;
		if (k > BOUNCE_SEC)
			k = BOUNCE_SEC;
		if (write) {
			prd_xfer(prd, nprd, off, b, k * 512, 0);
			aes_xts_sectors(b, k, p + vd->iv_offset, xts_keys, 1);
			int ok = hd_rw_off(vd->data_lba + p, (u32)k, 1);
			if (va_gen != g) {      /* v68: reset while the drive worked */
				vd_lost = 1;
				return 0;
			}
			if (!ok)
				return 0;
			vd_wr_sec += k;
		} else {
			int ok = hd_rw_off(vd->data_lba + p, (u32)k, 0);
			if (va_gen != g) {      /* v68: reset while the drive worked: nothing into Windows' buffers */
				vd_lost = 1;
				return 0;
			}
			if (!ok)
				return 0;
			aes_xts_sectors(b, k, p + vd->iv_offset, xts_keys, 0);
			prd_xfer(prd, nprd, off, b, k * 512, 1);
			vd_rd_sec += k;
		}
		s += k;
		n -= k;
		off += k * 512;
	}
	return 1;
}

/* ---- the virtual AHCI controller ----------------------------------------------- */

struct vport {
	u32 clb, clbu, fb, fbu, is, ie, cmd, tfd, sig, ssts, sctl, serr, sact, ci;
	int kind;               /* VD_DISK, VD_CDROM, 0 none */
	u8 sk, asc, ascq;       /* ATAPI sense */
	u8 ua;                  /* ATAPI: unit attention once (medium present) */
};
static struct vport vp[2];
static u32 va_ghc = 1u << 31, va_is;
static u32 va_cmd = 6, va_bar5, va_line = 0xFF, va_msi_ctl, va_msi_lo, va_msi_hi, va_msi_data;
static u64 va_gpa;
static u32 vd_dev, vd_fn;
static u32 vd_retry;            /* an MSI vector that did not latch: sent again on the next exit */

static u64 fis_base(struct vport *v) { return ((u64)v->fbu << 32 | v->fb) & ~0xFFUL; }

static void vp_d2h(struct vport *v, u8 status, u8 err, u64 lba, u16 count)
{
	v->tfd = status | (u32)err << 8;
	if ((v->cmd & 0x10) && fis_base(v)) {
		u8 *f = (u8 *)(fis_base(v) + 0x40);
		for (int i = 0; i < 20; i++)
			f[i] = 0;
		f[0] = 0x34;
		f[1] = 0x40;
		f[2] = status;
		f[3] = err;
		f[4] = (u8)lba;
		f[5] = (u8)(lba >> 8);
		f[6] = (u8)(lba >> 16);
		f[8] = (u8)(lba >> 24);
		f[9] = (u8)(lba >> 32);
		f[10] = (u8)(lba >> 40);
		f[12] = (u8)count;
		f[13] = (u8)(count >> 8);
	}
	v->is |= 1;                     /* DHRS */
}

static void vp_pio_setup(struct vport *v, u32 bytes)
{
	if ((v->cmd & 0x10) && fis_base(v)) {
		u8 *f = (u8 *)(fis_base(v) + 0x20);
		for (int i = 0; i < 20; i++)
			f[i] = 0;
		f[0] = 0x5F;
		f[1] = 0x60;            /* I, device to host */
		f[2] = 0x58;
		f[15] = 0x50;
		f[16] = (u8)bytes;
		f[17] = (u8)(bytes >> 8);
	}
	v->is |= 2;                     /* PSS */
}

static void vp_signature(struct vport *v)
{
	if (!v->kind) {
		v->ssts = 0;
		v->sig = 0xFFFFFFFF;
		v->tfd = 0x7F;
		return;
	}
	v->ssts = 0x123;
	v->sig = v->kind == VD_CDROM ? 0xEB140101 : 0x101;
	v->serr |= 1u << 26 | 1u << 16;         /* DIAG.X, DIAG.N */
	v->is |= 1u << 6 | 1u << 22;            /* PCS, PRCS */
	vp_d2h(v, v->kind == VD_CDROM ? 0 : 0x50, 1, v->kind == VD_CDROM ? 0xEB1401 : 1, 1);
	v->is &= ~1u;
}

static void va_reset(void)
{
	va_gen++;                       /* v68: a command still at the drive must not report back */
	va_ghc = 1u << 31;
	va_is = 0;
	for (int p = 0; p < 2; p++) {
		struct vport *v = &vp[p];
		v->is = v->ie = v->cmd = v->sctl = v->serr = v->sact = v->ci = 0;
		v->kind = (int)vd->unit[p].kind;
		v->ua = v->kind == VD_CDROM;
		vp_signature(v);
	}
}

static void vd_send_msi(void)
{
	u32 v = va_msi_data & 0xFF;
	if (v < 0x10 || ((va_msi_data >> 8) & 6))
		return;
	vd_msis++;
	if (ncpu > 1 && !dest_is_self((va_msi_lo >> 2) & 1, (va_msi_lo >> 12) & 0xFF)) {  /* another CPU's */
		send_vec(v, (va_msi_data >> 8) & 7, (va_msi_lo >> 2) & 1, (va_msi_lo >> 12) & 0xFF);
		return;
	}
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0x44000 | v);
	u32 bit = 1u << (v & 31);
	for (int i = 0; i < 100; i++)
		if (lapic_rd(0x200 + (v >> 5) * 0x10) & bit)
			return;
	vd_retry = v;
}

static void va_irq(int p)
{
	if (!(vp[p].is & vp[p].ie))
		return;
	va_is |= 1u << p;
	if ((va_ghc & 2) && (va_msi_ctl & 1))
		vd_send_msi();
}

static void str_ata(u16 *w, int words, const char *s)
{
	char b[80];
	int i = 0;
	for (; i < words * 2 && s[i]; i++)
		b[i] = s[i];
	for (; i < words * 2; i++)
		b[i] = ' ';
	for (i = 0; i < words; i++)
		w[i] = (u16)((u8)b[2 * i] << 8 | (u8)b[2 * i + 1]);
}

static void ident(int p, u16 *w)
{
	for (int i = 0; i < 256; i++)
		w[i] = 0;
	struct vd_unit *u = &vd->unit[p];
	str_ata(w + 10, 10, p ? "PS4VDVD0001" : "PS4VHDD0001");
	str_ata(w + 23, 4, "1.0");
	str_ata(w + 27, 20, u->name[0] ? u->name : p ? "PS4 Windows DVD" : "PS4 Windows Disk");
	if (vp[p].kind == VD_CDROM) {
		w[0] = 0x85C0;
		w[49] = 0x0300;
		w[53] = 0x0006;
		w[63] = 0x0007;
		w[64] = 0x0003;
		w[65] = w[66] = w[67] = w[68] = 120;
		w[80] = 0x00F0;
		w[82] = 0x0210;
		w[83] = 0x4000;
		w[84] = 0x4000;
		w[85] = 0x0210;
		w[87] = 0x4000;
		w[88] = 0x203F;
	} else {
		u64 n = u->bytes / 512;
		w[0] = 0x0040;
		w[1] = 16383;
		w[3] = 16;
		w[6] = 63;
		w[47] = 0x8010;
		w[49] = 0x0300;
		w[50] = 0x4000;
		w[53] = 0x0006;
		w[54] = 16383;
		w[55] = 16;
		w[56] = 63;
		w[57] = (u16)(16383 * 16 * 63);
		w[58] = (u16)((16383 * 16 * 63) >> 16);
		w[59] = 0x0110;
		u64 n28 = n > 0x0FFFFFFF ? 0x0FFFFFFF : n;
		w[60] = (u16)n28;
		w[61] = (u16)(n28 >> 16);
		w[63] = 0x0007;
		w[64] = 0x0003;
		w[65] = w[66] = w[67] = w[68] = 120;
		w[76] = 0x0006;         /* SATA 1.5 / 3 Gb/s, no NCQ */
		w[80] = 0x00F0;
		w[82] = 0x0020;         /* write cache */
		w[83] = 0x7400;         /* LBA48, FLUSH CACHE (EXT) */
		w[84] = 0x4000;
		w[85] = 0x0020;
		w[86] = 0x3400;
		w[87] = 0x4000;
		w[88] = 0x203F;
		w[100] = (u16)n;
		w[101] = (u16)(n >> 16);
		w[102] = (u16)(n >> 32);
		w[103] = (u16)(n >> 48);
		w[106] = 0x4000;
	}
	u8 *b = (u8 *)w, sum = 0;
	w[255] = 0x00A5;
	for (int i = 0; i < 511; i++)
		sum += b[i];
	b[511] = (u8)-sum;
}

static void be16(u8 *b, u32 v) { b[0] = (u8)(v >> 8); b[1] = (u8)v; }
static void be32(u8 *b, u32 v) { b[0] = (u8)(v >> 24); b[1] = (u8)(v >> 16); b[2] = (u8)(v >> 8); b[3] = (u8)v; }
static u32 rd_be32(const u8 *b) { return (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3]; }

static void lba_msf(u8 *b, u32 lba)
{
	lba += 150;
	b[0] = 0;
	b[1] = (u8)(lba / 4500);
	b[2] = (u8)(lba / 75 % 60);
	b[3] = (u8)(lba % 75);
}

/* SCSI (MMC) command for the DVD: >= 0 bytes of reply in r (or moved by vd_io), < 0 check condition */
static int atapi(int p, const u8 *c, u8 *r, u32 *prd, u32 nprd, u64 room, int *moved)
{
	struct vport *v = &vp[p];
	u64 blocks = (vd->unit[p].bytes + 2047) / 2048;
	u32 alloc;
	*moved = 0;
#define SENSE(k, a, q) do { v->sk = (k); v->asc = (a); v->ascq = (q); return -1; } while (0)
	if (v->ua && c[0] != 0x03 && c[0] != 0x12 && c[0] != 0x4A && c[0] != 0x46) {
		v->ua = 0;
		SENSE(6, 0x28, 0);      /* medium may have changed */
	}
	switch (c[0]) {
	case 0x00:                      /* TEST UNIT READY */
	case 0x1B:                      /* START STOP UNIT */
	case 0x1E:                      /* PREVENT ALLOW MEDIUM REMOVAL */
	case 0x2B:                      /* SEEK */
	case 0x35:                      /* SYNCHRONIZE CACHE */
	case 0xBB:                      /* SET CD SPEED */
	case 0x55:                      /* MODE SELECT (10) */
		return 0;
	case 0x03:                      /* REQUEST SENSE */
		r[0] = 0x70;
		r[2] = v->sk;
		r[7] = 10;
		r[12] = v->asc;
		r[13] = v->ascq;
		v->sk = v->asc = v->ascq = 0;
		return c[4] < 18 ? c[4] : 18;
	case 0x12:                      /* INQUIRY */
		if (c[1] & 1)
			SENSE(5, 0x24, 0);
		r[0] = 0x05;
		r[1] = 0x80;
		r[2] = 0x05;
		r[3] = 0x32;
		r[4] = 31;
		memcpy(r + 8, "PS4     ", 8);
		memcpy(r + 16, "Windows DVD     ", 16);
		memcpy(r + 32, "1.0 ", 4);
		alloc = (u32)c[3] << 8 | c[4];
		return alloc < 36 ? (int)alloc : 36;
	case 0x25:                      /* READ CAPACITY */
		be32(r, (u32)blocks - 1);
		be32(r + 4, 2048);
		return 8;
	case 0x28:                      /* READ (10) */
	case 0xA8: {                    /* READ (12) */
		u64 lba = rd_be32(c + 2);
		u64 n = c[0] == 0x28 ? (u32)c[7] << 8 | c[8] : rd_be32(c + 6);
		if (lba + n > blocks)
			SENSE(5, 0x21, 0);
		if (n * 2048 > room)
			n = room / 2048;
		if (n && !vd_io(p, lba * 4, n * 4, prd, nprd, 0, 0)) {
			if (vd_lost)
				return -1;
			SENSE(3, 0x11, 0);      /* unrecovered read error */
		}
		*moved = 1;
		return (int)(n * 2048);
	}
	case 0x43: {                    /* READ TOC */
		int msf = c[1] & 2, fmt = c[2] & 0xF;
		alloc = (u32)c[7] << 8 | c[8];
		if (!fmt && c[9] >> 6)
			fmt = c[9] >> 6;
		int n;
		if (fmt == 0) {
			r[2] = r[3] = 1;
			r[5] = 0x14;
			r[6] = 1;
			if (msf) lba_msf(r + 8, 0);
			r[13] = 0x14;
			r[14] = 0xAA;
			if (msf) lba_msf(r + 16, (u32)blocks); else be32(r + 16, (u32)blocks);
			n = 20;
		} else if (fmt == 1) {
			r[2] = r[3] = 1;
			r[5] = 0x14;
			r[6] = 1;
			if (msf) lba_msf(r + 8, 0);
			n = 12;
		} else
			SENSE(5, 0x24, 0);
		be16(r, (u32)n - 2);
		return n < (int)alloc ? n : (int)alloc;
	}
	case 0x46: {                    /* GET CONFIGURATION: DVD-ROM */
		alloc = (u32)c[7] << 8 | c[8];
		be32(r, 4 + 8);
		be16(r + 6, 0x0010);
		be16(r + 8, 0x0000);    /* feature 0: profile list */
		r[10] = 0x03;
		r[11] = 4;
		be16(r + 12, 0x0010);
		r[14] = 1;
		return 16 < (int)alloc ? 16 : (int)alloc;
	}
	case 0x4A:                      /* GET EVENT STATUS NOTIFICATION */
		alloc = (u32)c[7] << 8 | c[8];
		be16(r, 6);
		r[2] = 0x04;            /* media class */
		r[3] = 0x10;
		r[4] = 0;               /* no change */
		r[5] = 0x02;            /* media present */
		return 8 < (int)alloc ? 8 : (int)alloc;
	case 0x51:                      /* READ DISC INFORMATION */
		alloc = (u32)c[7] << 8 | c[8];
		be16(r, 32);
		r[2] = 0x0E;
		r[3] = r[4] = r[5] = r[6] = 1;
		r[7] = 0x20;
		return 34 < (int)alloc ? 34 : (int)alloc;
	case 0x1A:                      /* MODE SENSE (6) */
	case 0x5A: {                    /* MODE SENSE (10) */
		int ten = c[0] == 0x5A, h = ten ? 8 : 4, pc = c[2] & 0x3F;
		alloc = ten ? (u32)c[7] << 8 | c[8] : c[4];
		int n = h;
		if (pc == 0x2A || pc == 0x3F) {
			u8 *q = r + h;
			q[0] = 0x2A;
			q[1] = 0x14;
			q[2] = 0x3B;    /* reads CD-R/RW, DVD-ROM/R */
			q[4] = 0x71;
			q[5] = 0x03;
			q[6] = 0x29;    /* tray, lock */
			be16(q + 8, 5644);
			be16(q + 10, 2);
			be16(q + 12, 2048);
			be16(q + 14, 5644);
			n += 22;
		} else if (pc != 0x01 && pc != 0x0D && pc != 0x1A && pc != 0x1D)
			SENSE(5, 0x24, 0);
		if (ten)
			be16(r, (u32)n - 2);
		else
			r[0] = (u8)(n - 1);
		return n < (int)alloc ? n : (int)alloc;
	}
	case 0xBD:                      /* MECHANISM STATUS */
		alloc = (u32)c[8] << 8 | c[9];
		return 8 < (int)alloc ? 8 : (int)alloc;
	default:
		SENSE(5, 0x20, 0);      /* invalid command */
	}
#undef SENSE
}

static u8 va_reply[2048] __attribute__((aligned(16)));

/* one command slot: 1 done, 0 error (stays in PxCI) */
static int vp_exec1(int p, int slot)
{
	struct vport *v = &vp[p];
	u64 clb = ((u64)v->clbu << 32 | v->clb) & ~0x3FFUL;
	u32 *h = (u32 *)(clb + slot * 32);
	u32 nprd = h[0] >> 16;
	u8 *cf = (u8 *)(((u64)h[3] << 32 | h[2]) & ~0x7FUL);
	u32 *prd = (u32 *)(cf + 0x80);
	u64 room = prd_total(prd, nprd);
	h[1] = 0;
	vd_cmds++;
	if (cf[0] != 0x27)
		return 1;
	if (!(cf[1] & 0x80)) {          /* device control: soft reset */
		if (!(cf[15] & 4))
			vp_signature(v);
		return 1;
	}
	u8 cmd = cf[2];
	vd_last = cmd;
	int cd = v->kind == VD_CDROM;
	int ext = cmd == 0x24 || cmd == 0x25 || cmd == 0x29 || cmd == 0x34 || cmd == 0x35 || cmd == 0x39 || cmd == 0x3D;
	u64 lba = ext ? (u64)cf[4] | (u64)cf[5] << 8 | (u64)cf[6] << 16 | (u64)cf[8] << 24 | (u64)cf[9] << 32 | (u64)cf[10] << 40
		      : (u64)cf[4] | (u64)cf[5] << 8 | (u64)cf[6] << 16 | (u64)(cf[7] & 0xF) << 24;
	u64 n = ext ? ((u32)cf[12] | (u32)cf[13] << 8) : cf[12];
	if (!n)
		n = ext ? 65536 : 256;
	u64 cap = vd->unit[p].bytes / 512;
	switch (cd ? (cmd == 0xA0 || cmd == 0xA1 || cmd == 0x08 || cmd == 0xEF ? cmd : 0xEC) : cmd) {
	case 0xEC:                      /* IDENTIFY DEVICE (on the DVD: abort, with its signature) */
		if (cd)
			goto abort_sig;
		/* fall through */
	case 0xA1:                      /* IDENTIFY PACKET DEVICE */
		if (!cd && cmd == 0xA1)
			goto abort;
		ident(p, (u16 *)va_reply);
		prd_xfer(prd, nprd, 0, va_reply, 512, 1);
		h[1] = 512;
		vp_pio_setup(v, 512);
		vp_d2h(v, 0x50, 0, 0, 0);
		return 1;
	case 0x08:                      /* DEVICE RESET */
		vp_signature(v);
		v->is |= 1;
		return 1;
	case 0xA0: {                    /* PACKET */
		int moved, r;
		for (int i = 0; i < 64; i++)
			va_reply[i] = 0;
		r = atapi(p, cf + 0x40, va_reply, prd, nprd, room, &moved);
		if (r < 0) {
			if (vd_lost)             /* v68: its port was reset: report nothing */
				return 0;
			vp_d2h(v, 0x51, (u8)(v->sk << 4 | 4), 0, 3);
			v->is |= 1u << 30;
			return 0;
		}
		if (!moved && r)
			prd_xfer(prd, nprd, 0, va_reply, (u64)r < room ? (u64)r : room, 1);
		h[1] = (u32)r;
		vp_d2h(v, 0x50, 0, (u64)r << 8, 3);
		return 1;
	}
	case 0x20: case 0x24: case 0x25: case 0x29: case 0xC4: case 0xC8:      /* reads */
	case 0x30: case 0x34: case 0x35: case 0x39: case 0x3D: case 0xC5: case 0xCA: {    /* writes */
		int wr = cmd == 0x30 || cmd == 0x34 || cmd == 0x35 || cmd == 0x39 || cmd == 0x3D || cmd == 0xC5 || cmd == 0xCA;
		if (lba + n > cap || n * 512 > room)
			goto abort_idnf;
		if (!vd_io(p, lba, n, prd, nprd, 0, wr)) {
			if (vd_lost)             /* v68: its port was reset: report nothing */
				return 0;
			vp_d2h(v, 0x51, 0x40, lba, 0);  /* UNC */
			v->is |= 1u << 30;
			return 0;
		}
		h[1] = (u32)(n * 512);
		if (cmd == 0x20 || cmd == 0x24 || cmd == 0x29 || cmd == 0xC4)
			vp_pio_setup(v, 512);
		vp_d2h(v, 0x50, 0, lba + n - 1, 0);
		return 1;
	}
	case 0xE7: case 0xEA:           /* FLUSH CACHE (EXT): the drive's too */
		hd_flush_off();
		vp_d2h(v, 0x50, 0, 0, 0);
		return 1;
	case 0xE5:                      /* CHECK POWER MODE: active */
		vp_d2h(v, 0x50, 0, 0, 0xFF);
		return 1;
	case 0xF8: case 0x27:           /* READ NATIVE MAX ADDRESS (EXT) */
		vp_d2h(v, 0x50, 0, cap - 1, 0);
		return 1;
	case 0x90:                      /* EXECUTE DEVICE DIAGNOSTIC */
		vp_signature(v);
		v->is |= 1;
		return 1;
	case 0xEF: case 0xC6: case 0x91: case 0x10: case 0x40: case 0x42:
	case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE6: case 0xF5:
		vp_d2h(v, 0x50, 0, 0, 0);
		return 1;
	default:
		goto abort;
	}
abort_sig:
	vp_d2h(v, 0x51, 4, 0xEB1401, 1);
	v->is |= 1u << 30;
	return 0;
abort_idnf:
	vp_d2h(v, 0x51, 0x10, 0, 0);
	v->is |= 1u << 30;
	return 0;
abort:
	vp_d2h(v, 0x51, 4, 0, 0);
	v->is |= 1u << 30;
	return 0;
}

static u32 vd_aerrs, vd_cdb, vd_sense, vd_alba;  /* rows 34-35: DVD errors, last CDB op, last sense, last DVD LBA */

/* every command, logged on the bench (debugcon) */
static int vp_exec(int p, int slot)
{
	struct vport *v = &vp[p];
	u64 clb = ((u64)v->clbu << 32 | v->clb) & ~0x3FFUL;
	u32 *h = (u32 *)(clb + slot * 32);
	u8 *cf = (u8 *)(((u64)h[3] << 32 | h[2]) & ~0x7FUL);
	u8 *c = cf + 0x40;
	int pk = cf[0] == 0x27 && (cf[1] & 0x80) && cf[2] == 0xA0;
	if (pk) {
		vd_cdb = c[0];
		if (c[0] == 0x28 || c[0] == 0xA8)
			vd_alba = (u32)c[2] << 24 | (u32)c[3] << 16 | (u32)c[4] << 8 | c[5];
	}
	int r = vp_exec1(p, slot);
	if (pk && r == 0) {
		vd_aerrs++;
		vd_sense = (u32)v->sk << 16 | (u32)v->asc << 8 | v->ascq;
	}
	if (flags & F_DEBUGCON) {
		dputs("vd ");
		dhex((u64)p << 60 | (u64)slot << 52 | (u64)cf[2] << 40 | (u64)(pk ? c[0] : 0xFF) << 32 | (u64)(r & 1) << 28 | (h[1] & 0xFFFFFFF));
		dputs(" ");
		if (pk)
			dhex((u64)c[0] << 56 | (u64)c[1] << 48 | (u64)c[2] << 40 | (u64)c[3] << 32 | (u64)c[4] << 24 | (u64)c[5] << 16 | (u64)c[7] << 8 | c[8]);
		else
			dhex((u64)cf[4] | (u64)cf[5] << 8 | (u64)cf[6] << 16 | (u64)cf[8] << 24 | (u64)cf[9] << 32 | (u64)cf[12] << 48 | (u64)cf[13] << 56);
		if (!r) {
			dputs(" err tfd ");
			dhex(v->tfd | (u64)v->sk << 32 | (u64)v->asc << 40 | (u64)v->ascq << 48);
		}
		dputs("\n");
	}
	return r;
}

static void vp_run(int p)
{
	struct vport *v = &vp[p];
	if (!(v->cmd & 1) || !v->kind)
		return;
	u32 g = va_gen;
	for (int s = 0; s < 32; s++) {
		if (!(v->ci & 1u << s))
			continue;
		vd_lost = 0;
		int r = vp_exec(p, s);
		if (va_gen != g)                /* v68: the port was reset while the drive worked: drop it */
			return;
		if (!r) {
			v->cmd = (v->cmd & ~(0x1Fu << 8)) | (u32)s << 8;   /* CCS */
			break;
		}
		v->ci &= ~(1u << s);
	}
	va_irq(p);
}

/* v68: run the commands Windows issued, called at the end of an exit with the
   global lock held. The lock is released only while the drive transfers
   (hd_rw_off/hd_flush_off), so a slow or stuck drive can no longer hold every
   CPU behind the lock; the 3 s budget (vd_dl) still bounds how long this one CPU
   is away from Windows. */
static void vd_work(void)
{
	if (!vd_pend || vd_busy)
		return;
	vd_busy = C->index + 1;         /* this CPU is the worker */
	vd_dl = rdtsc() + tsc_hz * 3;
	u32 pend = vd_pend;
	vd_pend = 0;
	for (int p = 0; p < 2; p++)
		if (pend & 1u << p)
			vp_run(p);
	vd_dl = 0;
	vd_busy = 0;
}

static u32 va_read(u32 off)
{
	if (off < 0x100) {
		switch (off) {
		case 0x00: return 1u << 31 | 1u << 24 | 2u << 20 | 1u << 18 | 31u << 8 | 1;   /* 64-bit, CLO, 3 Gb/s, AHCI only, 32 slots, 2 ports */
		case 0x04: return va_ghc;
		case 0x08: return va_is;
		case 0x0C: return 3;
		case 0x10: return 0x00010300;
		default: return 0;
		}
	}
	u32 p = (off - 0x100) / 0x80, o = (off - 0x100) % 0x80;
	if (p >= 2)
		return 0;
	struct vport *v = &vp[p];
	switch (o) {
	case 0x00: return v->clb;
	case 0x04: return v->clbu;
	case 0x08: return v->fb;
	case 0x0C: return v->fbu;
	case 0x10: return v->is;
	case 0x14: return v->ie;
	case 0x18: return v->cmd | (v->cmd & 1) << 15 | (v->cmd & 0x10) << 10 | (v->kind == VD_CDROM) << 24;
	case 0x20: return v->tfd;
	case 0x24: return v->sig;
	case 0x28: return v->ssts;
	case 0x2C: return v->sctl;
	case 0x30: return v->serr;
	case 0x34: return v->sact;
	case 0x38: return v->ci;
	default: return 0;
	}
}

static void va_write(u32 off, u32 val)
{
	if (off < 0x100) {
		if (off == 0x04) {
			if (val & 1)
				va_reset();
			else
				va_ghc = 1u << 31 | (val & 2);
		} else if (off == 0x08)
			va_is &= ~val;
		return;
	}
	u32 p = (off - 0x100) / 0x80, o = (off - 0x100) % 0x80;
	if (p >= 2)
		return;
	struct vport *v = &vp[p];
	switch (o) {
	case 0x00: v->clb = val & ~0x3FFu; break;
	case 0x04: v->clbu = val; break;
	case 0x08: v->fb = val & ~0xFFu; break;
	case 0x0C: v->fbu = val; break;
	case 0x10:
		v->is &= ~val;
		break;
	case 0x14: v->ie = val; break;
	case 0x18: {
		u32 was = v->cmd;
		v->cmd = (val & (0x17u | 0xFu << 24)) | (was & (0x1Fu << 8));
		if (val & 8)            /* CLO */
			v->tfd &= ~0x88u;
		if ((was & 1) && !(val & 1)) {
			va_gen++;               /* v68: as in va_reset */
			v->ci = v->sact = 0;
			v->cmd &= ~(0x1Fu << 8);
		}
		break;
	}
	case 0x2C: {
		u32 was = v->sctl & 0xF;
		v->sctl = val;
		if ((val & 0xF) == 1) {
			v->ssts = 0;
			v->tfd = 0x80;
		} else if (was == 1 && !(val & 0xF))
			vp_signature(v);
		break;
	}
	case 0x30:
		v->serr &= ~val;
		if (!(v->serr & 1u << 26))
			v->is &= ~(1u << 6);
		if (!(v->serr & 1u << 16))
			v->is &= ~(1u << 22);
		break;
	case 0x34:
		if (v->cmd & 1)
			v->sact |= val;
		break;
	case 0x38:
		if (v->cmd & 1) {
			v->ci |= val;
			vd_pend |= 1u << p;     /* v68: vd_work runs it at the end of this exit */
		}
		break;
	}
}

/* the trapped register page: sized access, no read-modify-write side effects on reads */
static u64 va_mmio(u32 off, int w, int store, u64 val)
{
	vd_npfs++;
	if (w == 8) {
		if (store) {
			va_write(off, (u32)val);
			va_write(off + 4, (u32)(val >> 32));
			return 0;
		}
		return va_read(off) | (u64)va_read(off + 4) << 32;
	}
	u32 o = off & ~3u, sh = (off & 3) * 8;
	if (!store)
		return (va_read(o) >> sh) & (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu);
	if (w == 4) {
		va_write(o, (u32)val);
		return 0;
	}
	u32 m = (w == 1 ? 0xFFu : 0xFFFFu) << sh;
	u32 cur = va_read(o);
	/* only bits written: RW1C registers get zeros elsewhere */
	if (o >= 0x100 && ((o - 0x100) % 0x80 == 0x10 || (o - 0x100) % 0x80 == 0x30 || (o - 0x100) % 0x80 == 0x38 || (o - 0x100) % 0x80 == 0x34))
		cur = 0;
	if (o == 0x08)
		cur = 0;
	va_write(o, (cur & ~m) | ((u32)val << sh & m));
	return 0;
}

/* ---- its PCI function ---------------------------------------------------- */

static u64 *npt_pd_for(u64 g);
static u64 npt_pt_vd[2][512] __attribute__((aligned(4096)));
static int vd_pt_used;

static u64 *npt_pte(u64 g)
{
	u64 *pd = npt_pd_for(g);
	if (!pd)
		return 0;
	u64 *e = &pd[(g >> 21) & 511];
	if (*e & 0x80) {
		if (vd_pt_used == 2)
			return 0;
		u64 *pt = npt_pt_vd[vd_pt_used++], base = *e & ~0x1FFFFFUL;
		for (u64 i = 0; i < 512; i++)
			pt[i] = (base + (i << 12)) | 7;
		*e = (u64)pt | 7;
	}
	return &((u64 *)(*e & ~0xFFFUL))[(g >> 12) & 511];
}

/* the registers' page follows BAR5 */
static void va_move(u64 g)
{
	if (va_gpa) {
		u64 *e = npt_pte(va_gpa);
		if (e)
			*e = va_gpa | 7;
	}
	va_gpa = 0;
	if (g && g < (1UL << 32)) {
		u64 *e = npt_pte(g);
		if (e) {
			*e = 0;
			va_gpa = g;
			vd_state |= 16;
		}
	}
	__asm__ volatile("mfence" ::: "memory");
	npt_gen++;
	if (npt_gen < 20) { dputs("hv: va move "); dhex(g); dputs("\n"); }
	V8(V_TLB_CTL) = 1;
}

static void va_retrap(void)     /* after other nested-table changes */
{
	if (va_gpa) {
		u64 *e = npt_pte(va_gpa);
		if (e)
			*e = 0;
	}
}

static u32 va_cfg_dword(u32 o)
{
	switch (o) {
	case 0x00: return 0x90F0104D;
	case 0x04: return 0x00100000 | va_cmd;
	case 0x08: return 0x01060100;           /* SATA, AHCI 1.0 */
	case 0x24: return va_bar5;
	case 0x2C: return 0x90F0104D;
	case 0x34: return 0x80;
	case 0x3C: return va_line & 0xFF;
	case 0x80: return 0x00800005 | (va_msi_ctl & 1) << 16;   /* MSI, 64-bit address */
	case 0x84: return va_msi_lo;
	case 0x88: return va_msi_hi;
	case 0x8C: return va_msi_data;
	default: return 0;
	}
}

static u32 va_cfg_read(u32 off, int w)
{
	u32 d = va_cfg_dword(off & ~3u) >> (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void va_cfg_write(u32 off, int w, u32 v)
{
	u32 o = off & ~3u, sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
	u32 d = (va_cfg_dword(o) & ~m) | (v << sh & m);
	switch (o) {
	case 0x04: va_cmd = d & 0x0406; break;
	case 0x24:
		va_bar5 = d & 0xFFFFF000u;
		if (va_bar5 && va_bar5 != 0xFFFFF000u)
			va_move(va_bar5);
		break;
	case 0x3C: va_line = d & 0xFF; break;
	case 0x80: va_msi_ctl = (d >> 16) & 1; break;
	case 0x84: va_msi_lo = d & ~3u; break;
	case 0x88: va_msi_hi = d; break;
	case 0x8C: va_msi_data = d & 0xFFFF; break;
	}
}

/* ---- start ------------------------------------------------------------- */

static void vd_setup(void)
{
	struct vd_cfg *c = (struct vd_cfg *)P->vd_cfg;
	if (!c || c->magic != VD_MAGIC || c->version != VD_VERSION || !P->vd_dma)
		return;
	vd = c;
	vd_dma = (u8 *)P->vd_dma;
	vd_state |= 1;
	u32 a, b, cc, d;
	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(cc), "=d"(d) : "a"(1), "c"(0));
	if (!(cc & (1u << 25)) || !(cc & (1u << 19))) {         /* AES-NI, SSE4.1 */
		dputs("hv: vd no AES-NI\n");
		vd = 0;
		return;
	}
	u64 cr4;
	__asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
	if (!(cr4 & (1u << 9)))
		__asm__ volatile("mov %0, %%cr4" ::"r"(cr4 | 1u << 9));
	u64 cr0;
	__asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
	if (cr0 & 8)
		__asm__ volatile("clts");
	aes_sbox_init();
	aes128_expand(vd->key, xts_keys);
	aes128_expand(vd->key + 16, xts_keys + 352);
	aes_prepare(xts_keys);
	vd_state |= 2;
	hd_init();
	if (flags & F_DEBUGCON) {
		dputs("hv: vd state ");
		dhex(vd_state | (u64)vd_errs << 32);
		dputs(" last ");
		dhex(vd_last);
		dputs("\n");
	}
	if (!hp) {
		vd = 0;
		return;
	}
	if (flags & F_BENCH_DISK) {
		vd_dev = 0x0A;
		vd_fn = 0;
		va_bar5 = 0xFEA00000u;
	} else {
		vd_dev = 0x14;
		vd_fn = 1;
		va_bar5 = 0xC4100000u;  /* 00:14.1's own window (the Ethernet BAR is at 0xC4000000) */
	}
	va_reset();
}

static void vd_poll(void)
{
	if (!vd)
		return;
	if (vd_retry) {
		u32 v = vd_retry, bit = 1u << (v & 31);
		vd_retry = 0;
		if (!(lapic_rd(0x200 + (v >> 5) * 0x10) & bit) && !(lapic_rd(0x100 + (v >> 5) * 0x10) & bit)) {
			lapic_wr(0x310, 0);
			lapic_wr(0x300, 0x44000 | v);
		}
	}
}

static void vd_dstat(void)
{
	if (!(flags & F_DEBUGCON) || !vd_state)
		return;
	dputs("hv: vd cmds ");
	dhex(vd_cmds);
	dputs(" last ");
	dhex(vd_last);
	dputs(" errs ");
	dhex(vd_errs);
	dputs(" rd ");
	dhex(vd_rd_sec);
	dputs(" msis ");
	dhex(vd_msis);
	dputs(" msi ");
	dhex((u64)va_msi_ctl << 48 | (u64)va_msi_data << 32 | va_msi_lo);
	dputs(" ghc ");
	dhex((u64)va_ghc << 32 | va_is);
	for (int p = 0; p < 2; p++) {
		dputs(" p");
		dhex((u64)vp[p].ci << 32 | vp[p].is);
		dputs("/");
		dhex((u64)vp[p].ie << 32 | vp[p].cmd);
		dputs("/");
		dhex(vp[p].tfd);
	}
	dputs(" irr ");
	dhex(vd_retry);
	dputs("\n");
}

static void vd_show(void)
{
	vd_rd_mb = (u32)(vd_rd_sec >> 11);
	vd_wr_mb = (u32)(vd_wr_sec >> 11);
	mark_bits(30, vd_state | (vd_errs & 0xFFFF) << 16);
	mark_bits(31, (vd_cmds & 0xFFFFF) | (vd_last & 0xFF) << 24);
	mark_bits(32, (vd_rd_mb & 0xFFFF) | vd_wr_mb << 16);
	mark_bits(33, (vd_npfs & 0xFFFF) | (vd_msis & 0xFFFF) << 16);
	mark_bits(34, (vd_aerrs & 0xFF) | (vd_cdb & 0xFF) << 8 | (vd_sense & 0xFFFF00) << 8);
	mark_bits(35, vd_alba);
	mark_bits(36, hd_e1);
	mark_bits(37, hd_e1_is);
	mark_bits(38, hd_e1_serr);
	mark_bits(39, hd_e1_lba);
	mark_bits(40, hd_e2);
	mark_bits(41, (hd_slow_ms & 0xFFFF) | hd_retried << 16);
	mark_bits(43, (pm_blocks & 0xFFFF) | hd_heals << 16);
	mark_bits(42, (iommu_base ? (u32)*(volatile u64 *)(iommu_base + 0x18) & 0xFFFF : 0xFFFF) | (u32)(iommu_dt[0xA7 * 4] & 0xFFF) << 16 | (vd_errs > 0xF ? 0xF : vd_errs) << 28);
}
