/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * PS4 thin hypervisor (AMD-V), freestanding C, position independent.
 *
 * UEFI and then Windows run as the only guest. Everything runs on the hardware
 * except what the PS4 lacks and Windows needs:
 *   - ACPI PM timer, port 0x1008 (from the TSC)
 *   - CMOS RTC, ports 0x70/0x71, with its periodic interrupt: Windows ticks
 *     its clock from RTC IRQ 8 (seen on a QEMU bench: no other clock is used
 *     when there is no HPET/PIT)
 *   - an I/O APIC at 0xFEC00000 (nested paging hides that page; accesses are
 *     decoded and emulated). It only ever raises pin 8 (the RTC).
 * Periodic exits come from a core performance counter that overflows into an
 * NMI (intercepted), plus every HLT, port and MSR exit.
 *
 * Built with stub.asm into stub.bin (see Makefile). No SSE (guest state).
 */
#pragma GCC visibility push(hidden)

typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define F_NO_PMC    1       /* no performance counter timer (QEMU TCG) */
#define F_NO_MARKS  2       /* no screen marks (not a PS4) */
#define F_NO_ACPI   4       /* leave the ACPI tables alone */
#define F_DEBUGCON  8       /* log lines to port 0x402 */
#define F_DEAD_PM   32      /* bench: ACPI PM1/GPE ports read 0, as on a bare PS4 */
#define F_FIX_DSDT  64      /* bench: swap the PS4 DSDT even with F_NO_ACPI */
#define F_BENCH_USB 128     /* bench: treat QEMU's xHCI at 00:05.0 like the PS4's */
#define F_KEEP_SB   256     /* leave the IOMMU and the southbridge MSIs as Linux left them */
#define F_BENCH_IOMMU 512   /* bench: our IOMMU table on QEMU's amd-iommu (00:06.0 blocked) */
#define F_BENCH_NOMSI 1024  /* bench: the xHCI's MSI never reaches the CPU (as on the PS4): only usb_poll() delivers */
#define F_NO_VINTR  2048    /* bench: no VINTR intercept (QEMU TCG asserts on it) */
#define F_ONE_CPU   8192    /* Windows gets only the boot CPU (builds up to v32) */
#define F_SD_WIN    16384   /* 00:14.3 (SD host, internal WiFi) shown to Windows as a standard SD host */
#define F_SD_PROBE  32768   /* talk to the WiFi chip at start (v36-v38 did always; 22H2 Setup froze) */
#define F_SB_SHOW   65536   /* do not hide the southbridge's alias functions (as before v32) */
#define F_NO_DRAW   262144  /* v64: PS4, but the squares, the RAM-watch screen and their text are not drawn at all */
#define F_SPLIT_GPU 524288  /* v58: AMD GPU 00:01.0 shown as class 0380 (3D only); fake VGA 00:03.0 (1234:1111) owns the screen */
#define F_GPU_IH_OFF 1048576 /* dma-test3: switch the GPU interrupt ring Linux left running off (Windows Setup from the RAM disk only) */
#define F_WATCHDOG  131072  /* v54: Windows has not idled (HLT/MWAIT) for 10 s, 4+ min after start: NMI it (bug check 0x80 + crash dump) */

struct params {             /* stub.asm offset 0 */
	u64 jmp;
	u64 hob_list, upl_entry, fill, copy_list, copy_count;
	u8 rtc[8];          /* +48 sec min hour day month year century weekday (BCD) */
	u64 tsc_hz;         /* +56 */
	u64 flags;          /* +64 */
	u64 enter_off;      /* +72 */
	u64 stats;          /* +80 offset of struct stats, for tests */
	u64 rsdp;           /* +88 0 = search 0xE0000-0xFFFFF */
	u64 vd_cfg;         /* +96 struct vd_cfg (vdisk.h), 0 = none */
	u64 vd_dma;         /* +104 1 MB below 2 GB for the drive's DMA */
	u8 wifi[128];       /* +112 v43: SSID length, SSID[32], password length, password[64] */
};

struct gregs {              /* pushed by hv_loop */
	u64 rbx, rcx, rdx, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
};

struct stats {
	u64 exits, nmis, hlts, ios, msrs, npfs, ticks, injected, gp_injected, lvtpc_fixes;
	u64 lapic_npfs, lvtpc_writes, svr_fixes, apicbase_fixes;
	u64 mwaits, monitors, icr_writes, pauses, pmc_stalls;
};

/* VMCB */
#define V_CR_INTERCEPTS 0x000
#define V_MISC1     0x00C
#define V_MISC2     0x010
#define V_PAUSE_FILTER 0x03E
#define V_IOPM      0x040
#define V_MSRPM     0x048
#define V_ASID      0x058
#define V_TLB_CTL   0x05C
#define V_INTR      0x060
#define V_SHADOW    0x068
#define V_EXITCODE  0x070
#define V_EXITINFO1 0x078
#define V_EXITINFO2 0x080
#define V_EXITINTINFO 0x088
#define V_NP_ENABLE 0x090
#define V_EVENTINJ  0x0A8
#define V_NCR3      0x0B0
#define S_ES   0x400
#define S_CS   0x410
#define S_SS   0x420
#define S_DS   0x430
#define S_FS   0x440
#define S_GS   0x450
#define S_GDTR 0x460
#define S_IDTR 0x480
#define S_TR   0x490
#define S_CPL  0x4CB
#define S_EFER 0x4D0
#define S_CR4  0x548
#define S_CR3  0x550
#define S_CR0  0x558
#define S_DR7  0x560
#define S_DR6  0x568
#define S_RFLAGS 0x570
#define S_RIP  0x578
#define S_RSP  0x5D8
#define S_RAX  0x5F8
#define S_GPAT 0x668

#define LAPIC   0xFEE00000UL
#define IOAPIC  0xFEC00000UL
#define FB      0xE1000000UL
#define PM_HZ   3579545UL
#define PM_PORT 0x1008
#define PS4_TSC 1593917440UL
#define IOAPIC_PINS 24

/* data shared with stub.asm */
extern u8 vmcb[4096], hsave[4096], msrpm[8192], iopm[12288];
extern void hv_nmi_entry(void), hv_gp_entry(void), hv_fault_entry(void);
extern volatile u8 msr_probe, msr_fault;
extern u8 gdt[], tss[];

static struct params *P;
static struct stats st;
static u64 tsc_hz;
static u32 flags;

static u64 npt_pml4[512] __attribute__((aligned(4096)));
static u64 npt_pdpt[512] __attribute__((aligned(4096)));
static u64 npt_pdpt_hi[512] __attribute__((aligned(4096)));   /* 512 GB - 1 TB (64-bit BARs) */
static u64 npt_pd[512] __attribute__((aligned(4096)));
static u64 npt_pt[512] __attribute__((aligned(4096)));
static u64 npt_pt_lapic[512] __attribute__((aligned(4096)));
static u64 npt_pt_cfg[512] __attribute__((aligned(4096)));     /* the USB function's config page */
static u64 npt_pd_cfg[512] __attribute__((aligned(4096)));     /* its 1 GB, when that is not 3-4 GB */
static u64 host_pml4[512] __attribute__((aligned(4096)));   /* the host's own: */
static u64 host_pdpt[512] __attribute__((aligned(4096)));   /* identity with   */
static u64 host_pd[512] __attribute__((aligned(4096)));     /* both APICs      */
static u64 host_pdpt_hi[512] __attribute__((aligned(4096)));  /* the host's 512 GB - 1 TB (the guest's may get a hole) */
static u64 idt[512] __attribute__((aligned(16)));
static u8 madt_copy[2048] __attribute__((aligned(16)));

/*
 * Per CPU (v33): a 32 KB block, 32 KB aligned: VMCB, host save area, struct
 * pcpu, then the host stack up to the block's end. The host code always runs
 * on its CPU's block stack, so the block is rsp rounded down.
 */
#define MAX_CPUS 8
#define BLK 0x8000UL
struct pcpu {
	u32 index, apic_id;
	volatile u32 state;             /* 0 none, 1 parked in the hypervisor, 2 running the guest */
	volatile u32 sipi;              /* 0x100 | vector: Windows started it */
	volatile u32 init_seen, reinit, our_nmi;
	struct gregs *g;
	u64 deferred_ev;
	u32 lvtpc_s, last_icr_s;
	u64 exits, nmis;
	u32 npt_seen;                   /* npt_gen at its last VMRUN */
};
u8 pcpu_raw[(MAX_CPUS + 1) * BLK] __attribute__((aligned(4096)));    /* stub.asm aligns CPU 0's */
static u32 ncpu = 1;                    /* CPUs the hypervisor runs on */
/* the nested tables changed (a BAR moved): every CPU flushes its nested TLB at
   its next exit, not only the one that changed them (stale 2 MB entries on the
   others sent Windows' MMIO to the wrong place: IRQL_NOT_LESS_OR_EQUAL, v37) */
static volatile u32 npt_gen;
static inline u8 *cur_blk(void)
{
	u64 sp;
	__asm__ volatile("mov %%rsp, %0" : "=r"(sp));
	return (u8 *)(sp & ~(BLK - 1));
}
static inline u8 *blk_of(u32 i)
{
	return (u8 *)((((u64)pcpu_raw + BLK - 1) & ~(BLK - 1)) + i * BLK);
}
#define PC(i) ((struct pcpu *)(blk_of(i) + 0x2000))
#define C ((struct pcpu *)(cur_blk() + 0x2000))

#define V8(o)  (*(volatile u8 *)(cur_blk() + (o)))
#define V16(o) (*(volatile u16 *)(cur_blk() + (o)))
#define V32(o) (*(volatile u32 *)(cur_blk() + (o)))
#define V64(o) (*(volatile u64 *)(cur_blk() + (o)))

/* one lock for the emulated devices shared by all CPUs */
static volatile u32 hv_lock_v;
static volatile u32 hv_lock_who;        /* CPU + 1 | source line << 8 */
static volatile u64 lk_code, lk_i1, lk_i2;      /* v66: the owner's exit (code, info 1/2) when it took the lock */
static void hv_lock_stuck(u32 line);
static void hv_lock_at(u32 line)
{
	u64 t0 = 0;
	while (__atomic_exchange_n(&hv_lock_v, 1, __ATOMIC_ACQUIRE))
		while (hv_lock_v) {
			__asm__ volatile("pause");
			u64 t = __builtin_ia32_rdtsc();
			if (!t0)
				t0 = t;
			else if (t - t0 > 30UL * 1000 * 1000 * 1000)  /* ~20 s at 1.6 GHz */
				hv_lock_stuck(line);
		}
	hv_lock_who = (C->index + 1) | line << 8;
	lk_code = *(volatile u64 *)(cur_blk() + 0x070);
	lk_i1 = *(volatile u64 *)(cur_blk() + 0x078);
	lk_i2 = *(volatile u64 *)(cur_blk() + 0x080);
}
#define hv_lock() hv_lock_at(__LINE__)
static void hv_unlock(void)
{
	hv_lock_who = 0;
	__atomic_store_n(&hv_lock_v, 0, __ATOMIC_RELEASE);
}

void *memset(void *d, int c, unsigned long n)
{
	u8 *p = d;
	while (n--)
		*p++ = (u8)c;
	return d;
}

void *memcpy(void *d, const void *s, unsigned long n)
{
	u8 *p = d;
	const u8 *q = s;
	while (n--)
		*p++ = *q++;
	return d;
}

static inline u64 rdtsc(void)
{
	u32 lo, hi;
	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return ((u64)hi << 32) | lo;
}

static inline u64 rdmsr(u32 m)
{
	u32 lo, hi;
	__asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(m) : "memory");
	return ((u64)hi << 32) | lo;
}

static inline void wrmsr(u32 m, u64 v)
{
	__asm__ volatile("wrmsr" ::"c"(m), "a"((u32)v), "d"((u32)(v >> 32)) : "memory");
}

static inline void outb(u16 port, u8 v)
{
	__asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port));
}
static inline void outw(u16 port, u16 v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline void outl(u16 port, u32 v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline u8 inb(u16 port) { u8 v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline u16 inw(u16 port) { u16 v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline u32 inl(u16 port) { u32 v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }

/* a * b / c without 128-bit library calls */
static inline u64 muldiv(u64 a, u64 b, u64 c)
{
	u64 q, r;
	__asm__("mulq %3\n\tdivq %4" : "=a"(q), "=&d"(r) : "a"(a), "r"(b), "r"(c) : "cc");
	return q;
}

static inline u32 lapic_rd(u32 off) { return *(volatile u32 *)(LAPIC + off); }
static inline void lapic_wr(u32 off, u32 v) { *(volatile u32 *)(LAPIC + off) = v; }

/* ---- debug output -------------------------------------------------------- */

static void mark(int slot, u32 colour)
{
	/* v64: quiet boot draws nothing. v63 wrote every pixel back with its own
	   colour, but reading the framebuffer (GPU BAR, uncached) about a million
	   times a second starved Windows: every such boot stayed grey. */
	if (flags & (F_NO_MARKS | F_NO_DRAW))
		return;
	volatile u32 *p = (volatile u32 *)(FB + (8 * 1920 + 1920 - 40 - slot * 40) * 4UL);
	for (int y = 0; y < 32; y++)
		for (int x = 0; x < 32; x++)
			p[y * 1920 + x] = colour;
}

/* a row of 32 small squares (white = 1) under the marks: a value for photos */
static void mark_bits(int row, u32 v)
{
	if (flags & (F_NO_MARKS | F_NO_DRAW))     /* v64: see mark() */
		return;
	for (int b = 0; b < 32; b++) {
		volatile u32 *p = (volatile u32 *)(FB + ((48 + row * 16) * 1920 + 1920 - 16 - b * 16) * 4UL);
		u32 c = (v >> b) & 1 ? 0x00FFFFFF : 0x00202020;
		for (int y = 0; y < 12; y++)
			for (int x = 0; x < 12; x++)
				p[y * 1920 + x] = c;
	}
}

static void dputs(const char *s)
{
	if (!(flags & F_DEBUGCON))
		return;
	while (*s)
		outb(0x402, (u8)*s++);
}

static void dhex(u64 v)
{
	char b[17];
	for (int i = 15; i >= 0; i--, v >>= 4)
		b[i] = "0123456789abcdef"[v & 15];
	b[16] = 0;
	dputs(b);
}

static void dstat(const char *what)
{
	dputs("hv: ");
	dputs(what);
	dputs(" exits ");
	dhex(st.exits);
	dputs(" nmi ");
	dhex(st.nmis);
	dputs(" hlt ");
	dhex(st.hlts);
	dputs(" npf ");
	dhex(st.npfs);
	dputs(" ticks ");
	dhex(st.ticks);
	dputs(" inj ");
	dhex(st.injected);
	dputs(" lapic ");
	dhex(st.lapic_npfs);
	dputs(" lvtpc ");
	dhex(st.lvtpc_writes);
	dputs(" svr ");
	dhex(st.svr_fixes);
	dputs(" base ");
	dhex(st.apicbase_fixes);
	dputs(" mwait ");
	dhex(st.mwaits);
	dputs(" icr ");
	dhex(st.icr_writes);
	dputs(" pause ");
	dhex(st.pauses);
	dputs(" stalls ");
	dhex(st.pmc_stalls);
	dputs("\n");
}

static void __attribute__((noreturn)) stop(u32 colour, u64 why)
{
	flags &= ~F_NO_DRAW;    /* v65: a stop always shows its bar and reason, squares hidden or not */
	dputs("hv: STOP ");
	dhex(why);
	dputs(" rip ");
	dhex(V64(S_RIP));
	dputs(" cpu ");
	dhex(C->index);
	dputs("\n");
	if (!(flags & F_NO_MARKS)) {
		volatile u32 *p = (volatile u32 *)FB;
		for (int i = 0; i < 1920 * 40; i++)
			p[i] = colour;
		mark_bits(0, (u32)why);
		mark_bits(1, (u32)V64(S_RIP));
		mark_bits(2, (u32)(V64(S_RIP) >> 32));
	}
	for (;;)
		__asm__ volatile("cli; hlt");
}

/*
 * Windows restarts or turns off: the PS4 cannot be reset from here, so say
 * what to do on the screen (a small built-in font) and stop the CPU.
 */
static const u8 font5x7[][7] = {
	{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
	{0x1E,0x11,0x11,0x11,0x11,0x11,0x1E},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
	{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},{0x11,0x11,0x11,0x1F,0x11,0x11,0x11},{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E},
	{0x07,0x02,0x02,0x02,0x02,0x12,0x0C},{0x11,0x12,0x14,0x18,0x14,0x12,0x11},{0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
	{0x11,0x1B,0x15,0x15,0x11,0x11,0x11},{0x11,0x11,0x19,0x15,0x13,0x11,0x11},{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E},
	{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D},{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
	{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E},{0x1F,0x04,0x04,0x04,0x04,0x04,0x04},{0x11,0x11,0x11,0x11,0x11,0x11,0x0E},
	{0x11,0x11,0x11,0x11,0x11,0x0A,0x04},{0x11,0x11,0x11,0x15,0x15,0x15,0x0A},{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
	{0x11,0x11,0x0A,0x04,0x04,0x04,0x04},{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
	{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},
	{0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
	{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},{0x1F,0x01,0x02,0x04,0x08,0x08,0x08},{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
	{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
	{0,0,0,0,0,0x0C,0x0C},{0,0,0,0,0x0C,0x04,0x08},
	{0,0x04,0x04,0x1F,0x04,0x04,0},{0,0x0C,0x0C,0,0x0C,0x0C,0},{0,0,0,0,0,0,0x1F},{0,0,0,0x1F,0,0,0},
};

#define FB_KEEP 0x02000000u     /* fb_text_s colour: every pixel keeps its own colour */
static void fb_text_s(int y0, const char *s, u32 colour, int S, u32 bg)
{
	const int W = 6 * S;
	int n = 0;
	while (s[n])
		n++;
	int x0 = (1920 - n * W) / 2;
	if (colour == FB_KEEP)          /* v64: quiet boot, nothing drawn (see mark()) */
		return;
	for (int i = 0; i < n; i++) {
		char ch = s[i];
		if (ch >= 'a' && ch <= 'z')
			ch -= 32;
		int g = ch >= 'A' && ch <= 'Z' ? ch - 'A' : ch >= '0' && ch <= '9' ? 26 + ch - '0' : ch == '.' ? 36 : ch == ',' ? 37 :
			ch == '+' ? 38 : ch == ':' ? 39 : ch == '_' ? 40 : ch == '-' ? 41 : -1;
		for (int r = -S; r < 8 * S; r++) {
			volatile u32 *p = (volatile u32 *)(FB + ((u64)(y0 + r) * 1920 + x0 + i * W) * 4);
			for (int c = 0; c < W; c++) {
				int on = g >= 0 && r >= 0 && r < 7 * S && c < 5 * S && (font5x7[g][r / S] & (0x10 >> (c / S)));
				if (on)
					p[c] = colour;
				else if (bg)
					p[c] = bg & 0xFFFFFF;
			}
		}
	}
}
static void fb_text(int y0, const char *s, u32 colour) { fb_text_s(y0, s, colour, 5, 0); }

static u32 off_why, lapic_ppr0, lapic_drained, lapic_stuck_eois;
static u64 rw_pages[2], rw_first[2][4], rw_val[2], rw_mb;
/* Linux's IOMMU device table entries for 14.7 (DMA word) and 14.4 (interrupt word), read before the RAM fill */
static u64 linux_dtb, linux_a7, linux_a4i;
static u64 bar_of(u32 dev, u32 fn, int i);
static void udelay(u64 us);
/* v60: really turn the PS4 off / restart it, as Linux does (drivers/ps4/ps4-apcie-icc.c
 * icc_shutdown/icc_reboot): ICC message major 4 minor 1 to the EMC through the SPM
 * mailbox (00:14.6 BAR5 + 0x2C000), doorbell in the glue (00:14.4 BAR4 + 0x184804).
 * Windows never sees 14.4-14.6, so their BARs are still where Linux put them. */
static u32 icc_sent;
/* v71: Baikal southbridge (later Slims and Pros, CUH-21xx+/71xx+): its glue is 14.4 BAR2
 * (BAR4 is the chip ID), its ICC and MSI registers sit elsewhere, and each MSI needs an ack.
 * So no glue, ICC or real xHCI MSI there: usb_poll() delivers the interrupts (as F_BENCH_NOMSI). */
static int baikal;
static u32 sb_ids;              /* row 59: 14.7's device ID | 14.4's << 16 */
#define NOMSI ((flags & F_BENCH_NOMSI) || baikal)
static void icc_power(int restart)
{
	if (baikal)
		return;
	u64 spm = bar_of(0x14, 6, 5), g = bar_of(0x14, 4, 4);
	if (!spm || !g)
		return;
	volatile u8 *req = (volatile u8 *)(spm + 0x2C000);
	u8 m[0x20] = {0};
	m[0] = 0x42;                    /* from the SoC */
	m[1] = 4;                       /* major 4 */
	m[2] = 1;                       /* minor 1 */
	m[6] = 0x34; m[7] = 0x12;       /* cookie */
	m[8] = 0x20;                    /* length: the minimum message */
	m[12 + 0] = 0; m[12 + 1] = restart ? 1 : 0; m[12 + 2] = 2; m[12 + 3] = 0; m[12 + 4] = 1; m[12 + 5] = 0;
	u16 sum = 0;
	for (int i = 0; i < 0x20; i++)
		sum += m[i];
	m[10] = (u8)sum; m[11] = (u8)(sum >> 8);
	for (int w = 0; w < 1000 && *(volatile u32 *)(req + 0x7F0); w++)   /* BUF_FULL: wait for a free buffer */
		udelay(1000);
	*(volatile u32 *)(req + 0x7F4) = 0;     /* BUF_EMPTY */
	for (int i = 0; i < 0x20; i++)
		req[i] = m[i];
	*(volatile u32 *)(req + 0x7F0) = 1;     /* BUF_FULL */
	__asm__ volatile("mfence" ::: "memory");
	*(volatile u32 *)(g + 0x184000 + 0x804) = 1;    /* doorbell: SEND */
	icc_sent = 1;
	udelay(5000000);                /* Linux waits 3 s; the power goes before that */
}

/* v69: bring the Slim/Pro HDMI output back after display sleep or a TV
 * switch. The MN864729 bridge (DP in, HDMI out) turns its output off
 * (0x1e00 bit 0) or mutes (0x705f bit 7) when the TV goes away or the DP link
 * drops. Under Linux, amdgpu's ps4_bridge.c re-runs the bridge's whole enable
 * sequence on every modeset, and Multiboot's ps4hdmi keeps it on; under Windows
 * nothing did, so the screen stayed black. Every 2 s: read the TV's hot-plug
 * (0x7008 bit 3) and both registers through the EMC's I2C service (ICC major
 * 0x10); if a TV is there and the output is off, replay ps4_bridge.c's
 * pre_enable + MN864729 enable (1080p60, VIC 16) + audio sequences, at most
 * every 5 s. A polled state machine, one step per call, no waiting under the
 * lock; replies come from the SPM reply buffer as in Linux's ICC interrupt
 * handler (the glue's MSIs are masked under Windows), and events are drained.
 * Fat PS4s (1002:9920, MN86471A) are skipped. */
static u32 pci_rd32(int dev, int fn, int off);
static u8 hm_st, hm_skip, hm_hpd, hm_en;
static u16 hm_cookie;
static u64 hm_t, hm_sent, hm_last_fix, hm_gate;
static u8 hm_link, hm_vic, hm_light, hm_v70;
static u32 hm_reads, hm_fixes, hm_errs;
static u32 hm_dev;
static volatile u8 *hm_spm;
static u64 hm_g;
/* a command queue, as cq_* in ps4_bridge.c */
static u8 hm_q[0x400];
static int hm_n, hm_cmd;
static void cq_init(void) { hm_q[0] = 4; hm_q[3] = 0; hm_n = 4; hm_cmd = -1; }
static void cq_cmd(u8 major, u8 minor)
{
	if (hm_cmd < 0 || hm_q[hm_cmd] != major || hm_q[hm_cmd + 2] != minor) {
		if (hm_cmd >= 0)
			hm_q[hm_cmd + 1] = (u8)(hm_n - hm_cmd);
		hm_cmd = hm_n;
		hm_q[hm_n++] = major; hm_q[hm_n++] = 0; hm_q[hm_n++] = minor; hm_q[hm_n++] = 1;
		hm_q[3]++;
	} else
		hm_q[hm_cmd + 3]++;
}
static void cq_read(u16 a) { cq_cmd(1, 1); hm_q[hm_n++] = 1; hm_q[hm_n++] = (u8)(a >> 8); hm_q[hm_n++] = (u8)a; hm_q[hm_n++] = 0; }
static void cq_w(u16 a, u8 v) { cq_cmd(2, 2); hm_q[hm_n++] = 1; hm_q[hm_n++] = (u8)(a >> 8); hm_q[hm_n++] = (u8)a; hm_q[hm_n++] = v; }
static void cq_m(u16 a, u8 v, u8 m) { cq_cmd(2, 3); hm_q[hm_n++] = 1; hm_q[hm_n++] = (u8)(a >> 8); hm_q[hm_n++] = (u8)a; hm_q[hm_n++] = v; hm_q[hm_n++] = m; }
static void cq_ws(u16 a, u8 m) { cq_cmd(3, 2); hm_q[hm_n++] = 0; hm_q[hm_n++] = (u8)(a >> 8); hm_q[hm_n++] = (u8)a; hm_q[hm_n++] = m; }
static void cq_wc(u16 a, u8 m) { cq_cmd(3, 3); hm_q[hm_n++] = 0; hm_q[hm_n++] = (u8)(a >> 8); hm_q[hm_n++] = (u8)a; hm_q[hm_n++] = m; }
static void cq_send(void)
{
	hm_q[hm_cmd + 1] = (u8)(hm_n - hm_cmd);
	hm_q[1] = (u8)hm_n; hm_q[2] = (u8)(hm_n >> 8);
	volatile u8 *req = hm_spm;
	int len = 12 + hm_n < 0x20 ? 0x20 : 12 + hm_n;
	u8 h[12] = {0};
	h[0] = 0x42;                    /* from the SoC */
	h[1] = 0x10;                    /* the EMC's I2C service, minor 0 */
	hm_cookie++;
	h[6] = (u8)hm_cookie; h[7] = (u8)(hm_cookie >> 8);
	h[8] = (u8)len; h[9] = (u8)(len >> 8);
	u16 sum = 0;
	for (int i = 0; i < 12; i++)
		sum += h[i];
	for (int i = 0; i < hm_n; i++)
		sum += hm_q[i];
	h[10] = (u8)sum; h[11] = (u8)(sum >> 8);
	*(volatile u32 *)(req + 0x7F4) = 0;     /* BUF_EMPTY */
	for (int i = 0; i < 12; i++)
		req[i] = h[i];
	for (int i = 12; i < len; i++)
		req[i] = i - 12 < hm_n ? hm_q[i - 12] : 0;
	*(volatile u32 *)(req + 0x7F0) = 1;     /* BUF_FULL */
	__asm__ volatile("mfence" ::: "memory");
	*(volatile u32 *)(hm_g + 0x184804) = 1; /* doorbell: SEND */
	hm_sent = rdtsc();
}
static void hm_read(u16 a) { cq_init(); cq_read(a); cq_send(); }
/* ps4hdmi's light fix: the output enables and unmute only */
static void hm_light_fix(void)
{
	cq_init();
	cq_m(0x1e02, 0x70, 0x70);
	cq_m(0x1e00, 0x01, 0x01);
	cq_w(0x705f, 0x10);
	cq_send();
}
/* ps4_bridge.c ps4_bridge_pre_enable */
static void hm_pre_enable(void)
{
	cq_init();
	cq_w(0x7203, 0x00);             /* InfoFrames off */
	cq_w(0x7006, 0x12);             /* reset HDCP */
	cq_w(0x7006, 0x05);
	cq_w(0x7a88, 0xff);             /* HDCP AKE reset */
	cq_wc(0x7a84, 0x01);
	cq_send();
}
/* ps4_bridge.c ps4_bridge_enable, Panasonic MN864729, mode = VIC 16 (1080p60) */
static void hm_enable(void)
{
	const u8 mode = hm_vic ? hm_vic : 16;     /* the mode Linux set up (4, 16 or 63) */
	cq_init();
	cq_m(0x6005, 0x01, 0x01);
	cq_w(0x6a03, 0x47);
	cq_ws(0x60f8, 0xff);            /* DP lane status */
	cq_ws(0x60f9, 0x01);
	cq_w(0x6a01, 0x4d);
	cq_ws(0x60f9, 0x1a);
	cq_m(0x1e00, 0x00, 0x21);
	cq_m(0x1e02, 0x00, 0x70);
	cq_w(0x6020, 0x00);
	cq_w(0x7402, 0x1c);
	cq_w(0x6020, 0x04);
	cq_w(0x7005, 0x80);             /* TSYSCTRL: HDMI */
	cq_w(0x10c7, 0x38);
	cq_w(0x1e02, 0x88);
	cq_w(0x1e00, 0x66);
	cq_w(0x100c, 0x01);
	cq_w(0x7005, 0x80);
	cq_w(0x7009, 0x00);
	cq_w(0x7040, 0x42);
	cq_w(0x7225, 0x28);
	cq_w(0x7227, mode);
	cq_w(0x7228, 0x00);
	cq_w(0x7070, mode);
	cq_w(0x7071, mode | 0x80);
	cq_w(0x7072, 0x00);
	cq_w(0x7073, 0x00);
	cq_w(0x7074, 0x00);
	cq_w(0x7075, 0x00);
	cq_w(0x70c4, 0x0a);
	cq_w(0x70c5, 0x0a);
	cq_w(0x70c2, 0x00);
	cq_w(0x70fe, 0x12);
	cq_w(0x70c3, 0x10);
	cq_w(0x10c5, hm_dev == 0x9922 ? 0x03 : 0x00);
	cq_w(0x10f6, 0xff);
	cq_w(0x7202, 0x20);
	cq_w(0x7203, 0x60);
	cq_w(0x7011, 0xd5);
	cq_ws(0x10f6, 0x80);
	cq_m(0x7226, 0x00, 0x80);
	cq_m(0x7228, 0x00, 0xff);
	cq_w(0x7204, 0x40);
	cq_wc(0x7204, 0x40);
	cq_w(0x7a8b, 0x05);
	cq_m(0x1e02, 0x70, 0x70);
	cq_m(0x1034, 0x02, 0x02);
	cq_m(0x1e00, 0x01, 0x01);
	cq_w(0x705f, 0x10);             /* VMUTECNT: line width 90, no mute */
	cq_w(0x7a8b, 0x00);             /* HDCPEN */
	cq_send();
}
/* ps4_bridge.c: the two HDMI audio sequences after the enable */
static void hm_audio(int part)
{
	cq_init();
	if (!part) {
		cq_w(0x70aa, 0x00);
		cq_w(0x70af, 0x07);
		cq_w(0x70a9, 0x5a);
		cq_m(0x70af, 0x06, 0x06);
		cq_m(0x70af, 0x02, 0x0f);
		cq_m(0x70b3, 0x02, 0x0f);
		cq_m(0x70ae, 0x80, 0xe0);
		cq_m(0x70ae, 0x01, 0x07);
		cq_m(0x70ac, 0x01, 0x21);
		cq_m(0x70ab, 0x80, 0x88);
		cq_m(0x70a9, 0x01, 0x01);
	} else {
		cq_w(0x70b0, 0x01);
		cq_m(0x70b0, 0x00, 0xff);
		cq_m(0x70b1, 0x79, 0xff);
		cq_m(0x70b2, 0x00, 0xff);
		cq_m(0x70b3, 0x02, 0xff);
		cq_m(0x70b4, 0x0b, 0x0f);
		cq_m(0x70b5, 0x00, 0xff);
		cq_m(0x70b6, 0x00, 0xff);
		cq_w(0x10f6, 0xff);
		cq_w(0x7011, 0xa2);
		cq_ws(0x10f6, 0xa2);
		cq_m(0x7267, 0x00, 0xff);
		cq_w(0x7204, 0x10);
		cq_wc(0x7204, 0x10);
		cq_w(0x10f6, 0xff);
		cq_m(0x7203, 0x10, 0x10);
		cq_w(0x70a8, 0xc0);
	}
	cq_send();
}
/* a message in the reply buffer: -1 none yet, 0 not ours (drained), 1 ours (*v: read value, -1 error) */
static int hm_take(int *v)
{
	volatile u8 *rep = hm_spm + 0x800;
	volatile u32 *st = (volatile u32 *)(hm_g + 0x184814);
	u32 s = *st;
	if (s & 2)
		*st = 2;                        /* the EMC took our request */
	if (!(s & 1))
		return -1;
	*st = 1;
	int ours = 0;
	if (*(volatile u32 *)(rep + 0x7F0) == 1) {
		u16 minor = rep[2] | rep[3] << 8, cookie = rep[6] | rep[7] << 8;
		if (rep[0] == 0x42 && rep[1] == 0x10 && (minor & 0x4000) && cookie == hm_cookie) {
			ours = 1;
			*v = rep[12] || rep[13] ? -1 : rep[12 + 8];
		}
	}
	*(volatile u32 *)(rep + 0x7F0) = 0;     /* BUF_FULL */
	*(volatile u32 *)(rep + 0x7F4) = 1;     /* BUF_EMPTY */
	*(volatile u32 *)(hm_g + 0x184804) = 2; /* doorbell: ACK */
	return ours;
}
static void hdmi_poll(void)
{
	if (hm_skip || baikal || (flags & F_NO_MARKS) || icc_sent)
		return;
	u64 now = rdtsc();
	if (now - hm_gate < tsc_hz / 100)       /* at most every 10 ms: this runs on every BSP exit */
		return;
	hm_gate = now;
	u64 spm = bar_of(0x14, 6, 5);
	hm_g = bar_of(0x14, 4, 4);
	if (!spm || !hm_g)
		return;
	hm_spm = (volatile u8 *)(spm + 0x2C000);
	if (!hm_dev) {
		hm_dev = pci_rd32(1, 0, 0) >> 16;
		if (hm_dev == 0x9920) {         /* fat CUH-10xx/11xx: MN86471A */
			hm_skip = 1;
			return;
		}
		hm_t = rdtsc();
	}
	int v = -1;
	if (hm_st == 0) {
		hm_take(&v);                    /* drain an event, if one is there */
		if (now - hm_t < tsc_hz * 2)
			return;
		hm_t = now;
		if (*(volatile u32 *)(hm_spm + 0x7F0))   /* request buffer still busy */
			return;
		hm_read(0x7008);                /* TMONREG: the TV's hot-plug */
		hm_st = 1;
		return;
	}
	int r = hm_take(&v);
	if (r <= 0) {
		if (now - hm_sent > tsc_hz * 5) {       /* no reply: start over */
			hm_errs++;
			hm_st = 0;
		}
		return;
	}
	int wr = hm_st == 4 || hm_st >= 8;      /* the reply to a write sequence */
	if (v < 0) {
		hm_errs++;
		if (!wr) {                      /* a read failed: start over */
			hm_st = 0;
			return;
		}                               /* a write failed: go on, as Linux does */
	}
	switch (hm_st) {
	case 1:
		hm_reads++;
		hm_hpd = (u8)v;
		if (!(hm_hpd & 8)) {            /* no TV: nothing to do */
			hm_st = 0;
			return;
		}
		hm_read(0x1e00);
		hm_st = 2;
		return;
	case 2:
		hm_en = (u8)v;
		hm_read(0x705f);
		hm_st = 3;
		return;
	case 3:
		if ((hm_en & 1) && !(v & 0x80)) {       /* on and not muted: learn the mode */
			hm_light = 0;
			hm_read(0x7070);
			hm_st = 6;
			return;
		}
		hm_read(0x60f9);                /* is the DP link from the GPU up? */
		hm_st = 5;
		return;
	case 4:                         /* reply to a write sequence */
		hm_st = 0;
		return;
	case 5:
		hm_link = (u8)v;
		/* Windows turned the DP output off (display sleep): leave the TV asleep.
		   Linux only enables after the link trained (its wait for 0x60f9 bit 0). */
		if (!(hm_link & 1) || now - hm_last_fix < tsc_hz * 5) {
			hm_st = 0;
			return;
		}
		hm_last_fix = now;
		hm_fixes++;
		if (!hm_light) {                /* first try ps4hdmi's light fix */
			hm_light = 1;
			hm_light_fix();
			hm_st = 4;
			return;
		}
		hm_light = 0;                   /* still off: the full sequence */
		hm_pre_enable();
		hm_st = 8;
		return;
	case 6:
		hm_v70 = (u8)v;
		hm_read(0x7227);
		hm_st = 7;
		return;
	case 7:
		if (v == hm_v70 && (v == 4 || v == 16 || v == 63))
			hm_vic = (u8)v;
		hm_st = 0;
		return;
	case 8: hm_enable(); hm_st = 9; return;
	case 9: hm_audio(0); hm_st = 10; return;
	case 10: hm_audio(1); hm_st = 4; return;
	default:
		hm_st = 0;
	}
}

static void __attribute__((noreturn)) power_off_screen(u32 why)
{
	if (!(flags & F_NO_MARKS))      /* a PS4 */
		icc_power(why == 1);
	dputs("hv: Windows off ");
	dhex(why);
	dputs("\n");
	off_why = why;
	volatile u32 *p = (volatile u32 *)FB;
	for (int i = 0; i < 1920 * 1080; i++)
		p[i] = 0x00101018;
	fb_text(400, why == 1 ? "WINDOWS WANTS TO RESTART." : "WINDOWS HAS TURNED OFF.", 0x00FFFFFF);
	fb_text(500, "HOLD THE PS4 POWER BUTTON TO TURN IT OFF,", 0x00C0C0C0);
	fb_text(570, "THEN TURN IT ON AND SEND THE PAYLOAD AGAIN.", 0x00C0C0C0);
	for (;;)
		__asm__ volatile("cli; hlt");
}

/* called from hv_fault_entry with the vector */
extern u8 start[];
void hv_host_fault(u64 vec, u64 rip)
{
	u64 cr2;
	__asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
	dputs("hv: host fault at ");
	dhex(rip);
	dputs(" cr2 ");
	dhex(cr2);
	dputs(" off ");
	dhex(rip - (u64)start);
	dputs(" cpu ");
	dhex(C->index);
	dputs("\n");
	mark_bits(3, (u32)rip);
	stop(0x00FF0000, 0xF000 | vec);
}

/* ---- guest memory -------------------------------------------------------- */

#define PA_MASK 0x000FFFFFFFFFF000UL

/* guest linear -> physical (= host physical: nested paging is an identity map) */
static u64 gva2pa(u64 va)
{
	if (!(V64(S_CR0) & 0x80000000UL))
		return va & 0xFFFFFFFFUL;
	u64 t = V64(S_CR3) & PA_MASK;
	if (!(V64(S_EFER) & 0x400)) {               /* not long mode: not expected */
		return (u64)-1;
	}
	for (int level = (V64(S_CR4) & (1UL << 12)) ? 4 : 3; level >= 0; level--) {    /* LA57: 5 levels */
		int shift = 12 + 9 * level;
		u64 e = ((volatile u64 *)t)[(va >> shift) & 511];
		if (!(e & 1))
			return (u64)-1;
		if (level == 0)
			return (e & PA_MASK) | (va & 0xFFF);
		if ((level == 1 || level == 2) && (e & 0x80)) {
			u64 size = 1UL << shift;
			return (e & PA_MASK & ~(size - 1)) | (va & (size - 1));
		}
		t = e & PA_MASK;
	}
	return (u64)-1;
}

static int read_guest(u64 va, u8 *buf, int n)
{
	for (int i = 0; i < n; i++) {
		u64 pa = gva2pa(va + i);
		if (pa == (u64)-1)
			return i;
		buf[i] = *(volatile u8 *)pa;
	}
	return n;
}

/* ---- guest registers ----------------------------------------------------- */

#define G (C->g)

static u64 *greg(int n)
{
	switch (n) {
	case 0: return (u64 *)(cur_blk() + S_RAX);
	case 1: return &G->rcx;
	case 2: return &G->rdx;
	case 3: return &G->rbx;
	case 4: return (u64 *)(cur_blk() + S_RSP);
	case 5: return &G->rbp;
	case 6: return &G->rsi;
	case 7: return &G->rdi;
	default: return &G->r8 + (n - 8);
	}
}

/* the guest's instruction is done: move on, its STI/MOV SS shadow is over */
static void skip(u64 next)
{
	V64(S_RIP) = next;
	V64(V_SHADOW) &= ~1UL;
}

static void inject_exc(int vec, int has_err, u32 err)
{
	u64 ev = (u64)vec | (3UL << 8) | (1UL << 31);
	if (has_err)
		ev |= (1UL << 11) | ((u64)err << 32);
	V64(V_EVENTINJ) = ev;
}

/*
 * Blue screen DRIVER_IRQL_NOT_LESS_OR_EQUAL (PS4 v25 at restart, v26 at boot):
 * a page fault in kernel mode at IRQL 2 or more (CR8 = the real TPR here).
 * Every guest #PF comes here and goes back in; the first one at a high IRQL
 * is kept with its driver's name (from the driver's PE header in memory) and
 * written on the screen.
 */
#define S_CR2 0x640
static u64 pf_count, hp_count, hp_rip, hp_cr2, hp_base;
#define deferred_ev (C->deferred_ev)
static u32 hp_err, hp_irql, hp_named;
static char hp_name[40];

static u64 gpa_of(u64 va)        /* guest virtual -> physical (4-level), 0 if not present */
{
	u64 t = V64(S_CR3) & 0x000FFFFFFFFFF000UL;
	for (int lvl = 3; lvl >= 0; lvl--) {
		u64 e = ((volatile u64 *)t)[(va >> (12 + 9 * lvl)) & 511];
		if (!(e & 1))
			return 0;
		if (lvl && lvl < 3 && (e & 0x80)) {
			u64 sz = 1UL << (12 + 9 * lvl);
			return (e & 0x000FFFFFFFFFF000UL & ~(sz - 1)) | (va & (sz - 1));
		}
		t = e & 0x000FFFFFFFFFF000UL;
	}
	return t | (va & 0xFFF);
}

static int gread(u64 va, void *out, u32 n)
{
	u8 *o = out;
	for (u32 i = 0; i < n; i++) {
		u64 pa = gpa_of(va + i);
		if (!pa || pa >= (1UL << 40))
			return 0;
		o[i] = *(volatile u8 *)pa;
	}
	return 1;
}

static void hp_find_driver(u64 rip)
{
	hp_name[0] = '?';
	hp_name[1] = 0;
	for (u64 pg = rip & ~0xFFFUL, n = 0; n < 8192; n++, pg -= 0x1000) {
		u16 mz;
		u32 lfa, pe;
		if (!gread(pg, &mz, 2) || mz != 0x5A4D || !gread(pg + 0x3C, &lfa, 4) || lfa > 0x800 || !gread(pg + lfa, &pe, 4) || pe != 0x4550)
			continue;
		hp_base = pg;
		u32 dbg[2], exp[2];
		u64 opt = pg + lfa + 24;
		if (gread(opt + 112 + 6 * 8, dbg, 8) && dbg[0] && dbg[1])
			for (u32 off = 0; off + 28 <= dbg[1] && off < 28 * 8; off += 28) {
				u32 type, raw;
				if (!gread(pg + dbg[0] + off + 12, &type, 4) || type != 2 || !gread(pg + dbg[0] + off + 20, &raw, 4))
					continue;
				char path[128];
				u32 sig;
				if (!gread(pg + raw, &sig, 4) || sig != 0x53445352)        /* RSDS */
					continue;
				int k = 0;
				for (; k < 127 && gread(pg + raw + 24 + k, &path[k], 1) && path[k]; k++)
					;
				path[k] = 0;
				int b = 0;
				for (int j = 0; j < k; j++)
					if (path[j] == '\\' || path[j] == '/')
						b = j + 1;
				int m = 0;
				for (; path[b + m] && m < 39; m++)
					hp_name[m] = path[b + m];
				hp_name[m] = 0;
				return;
			}
		if (gread(opt + 112, exp, 8) && exp[0]) {
			u32 nm;
			if (gread(pg + exp[0] + 12, &nm, 4)) {
				int m = 0;
				for (; m < 39 && gread(pg + nm + m, &hp_name[m], 1) && hp_name[m]; m++)
					;
				hp_name[m] = 0;
			}
		}
		return;
	}
}

/* inside Windows' page-table self-map (its PML4 entry pointing at itself)? */
static int in_selfmap(u64 va)
{
	if (!(va >> 63))
		return 0;
	u64 cr3 = V64(S_CR3) & 0x000FFFFFFFFFF000UL;
	u64 e = ((volatile u64 *)cr3)[(va >> 39) & 511];
	return (e & 1) && (e & 0x000FFFFFFFFFF000UL) == cr3;
}

static void page_fault(void)
{
	u32 err = (u32)V64(V_EXITINFO1);
	u64 cr2 = V64(V_EXITINFO2), rip = V64(S_RIP);
	u32 irql = (lapic_rd(0x80) >> 4) & 15;
	pf_count++;
#ifdef PF_TEST
	if (V8(S_CPL) == 0 && (rip >> 63) && pf_count > 20000) {
#else
	if (V8(S_CPL) == 0 && irql >= 2 && irql < 15 && !in_selfmap(cr2)) {
#endif
		/* Windows fixes some of these itself (a stale TLB entry): the last
		 * one before a blue screen is the one that matters */
		hp_count++;
		if (rip != hp_rip || cr2 != hp_cr2) {
			hp_rip = rip;
			hp_cr2 = cr2;
			hp_err = err;
			hp_irql = irql;
			hp_named = 0;
			if (hp_count < 50) {
				dputs("hv: #PF at IRQL ");
				dhex(irql);
				dputs(" rip ");
				dhex(rip);
				dputs(" cr2 ");
				dhex(cr2);
				dputs(" err ");
				dhex(err);
				dputs("\n");
			}
		}
	}
	if (V32(V_EVENTINJ) & 0x80000000u)      /* it hit while an event was going in: that one later */
		deferred_ev = V64(V_EVENTINJ);
	V64(S_CR2) = cr2;
	inject_exc(14, 1, err);
}

static void hex_to(char *o, u64 v, int n)
{
	for (int i = n - 1; i >= 0; i--, v >>= 4)
		o[i] = "0123456789ABCDEF"[v & 15];
}

static void hp_show(void)
{
	if (!hp_count)
		return;
	if (!hp_named) {
		hp_named = 1;
		hp_base = 0;
		hp_find_driver(hp_rip);
		dputs("hv: driver ");
		dputs(hp_name);
		dputs("\n");
	}
	char l1[110], l2[110];
	int k = 0;
	const char *a = "DRIVER FAULT AT IRQL ";
	while (*a) l1[k++] = *a++;
	l1[k++] = "0123456789ABCDEF"[hp_irql & 15];
	l1[k++] = ':';
	l1[k++] = ' ';
	for (const char *q = hp_name; *q && k < 80; ) l1[k++] = *q++;
	l1[k++] = '+';
	hex_to(l1 + k, hp_rip - hp_base, 6); k += 6;
	l1[k] = 0;
	k = 0;
	a = "RIP ";
	while (*a) l2[k++] = *a++;
	hex_to(l2 + k, hp_rip, 16); k += 16;
	a = "  ADDR ";
	while (*a) l2[k++] = *a++;
	hex_to(l2 + k, hp_cr2, 16); k += 16;
	a = "  ERR ";
	while (*a) l2[k++] = *a++;
	hex_to(l2 + k, hp_err, 2); k += 2;
	a = "  N ";
	while (*a) l2[k++] = *a++;
	hex_to(l2 + k, hp_count > 0xFFFF ? 0xFFFF : hp_count, 4); k += 4;
	l2[k] = 0;
	fb_text_s(950, l1, 0x00FFFF40, 3, 0x01000000);
	fb_text_s(1000, l2, 0x00FFFF40, 3, 0x01000000);
}

/*
 * v54 watchdog (F_WATCHDOG): a driver that hangs the only CPU (the AMD
 * driver test) leaves no log. 4 minutes or more after the start, a hang (see
 * below) is answered with an NMI: the
 * guest gets an NMI: Windows stops with NMI_HARDWARE_FAILURE (0x80) and
 * writes its crash dump, which has the hung thread's stack. The guest RIP
 * and its driver go on the screen too. Runs on the PMC NMI exits, which
 * come whatever the guest does.
 */
static u64 wd_start, wd_last, wd_idle, wd_quiet, wd_rip;
static int wd_fired;
static u32 wd_at;      /* v55: flags bits 32-63 = NMI this many seconds after the start, whatever Windows does */
static void watchdog(void)
{
	if (!(flags & F_WATCHDOG) || wd_fired > 1)
		return;
	u64 now = rdtsc();
	if (!wd_start) {
		wd_start = wd_last = now;
		return;
	}
	if (wd_fired == 1) {            /* NMI in: name the driver, once */
		wd_fired = 2;
		hp_base = 0;
		hp_find_driver(wd_rip);
		char l[110];
		int k = 0;
		const char *a = "WATCHDOG NMI: ";
		while (*a) l[k++] = *a++;
		for (const char *q = hp_name; *q && k < 80; ) l[k++] = *q++;
		l[k++] = '+';
		hex_to(l + k, wd_rip - hp_base, 6); k += 6;
		l[k++] = ' ';
		hex_to(l + k, wd_rip, 16); k += 16;
		l[k] = 0;
		dputs("hv: ");
		dputs(l);
		dputs("\n");
		fb_text_s(900, l, 0x00FF8040, 3, 0x01000000);
		return;
	}
	/* looked at on every exit: a hang at DISPATCH level or above keeps every
	 * sample in the kernel at IRQL 2+ (10 s); a storm keeps them all in the
	 * kernel with no idle at all (45 s). A busy but healthy Windows drops to
	 * IRQL 0 or user mode many times a second. */
	if (wd_at) {                    /* timed NMI: a hang that leaves the CPU idle */
		if (now - wd_start < (u64)wd_at * tsc_hz || (V32(V_EVENTINJ) & 0x80000000u))
			return;
		wd_rip = V64(S_RIP);
		wd_fired = 1;
		V64(V_EVENTINJ) = 2 | (2UL << 8) | (1UL << 31);  /* NMI */
		return;
	}
	u64 idle = st.hlts + st.mwaits;
	u32 irql = (lapic_rd(0x80) >> 4) & 15;
	if (now - wd_start < 240 * tsc_hz || V8(S_CPL) != 0 || idle != wd_idle) {
		wd_idle = idle;
		wd_last = wd_quiet = now;
		return;
	}
	if (irql < 2)
		wd_last = now;
	if ((now - wd_last < 10 * tsc_hz && now - wd_quiet < 45 * tsc_hz) || (V32(V_EVENTINJ) & 0x80000000u))
		return;
	wd_rip = V64(S_RIP);
	wd_fired = 1;
	V64(V_EVENTINJ) = 2 | (2UL << 8) | (1UL << 31);        /* NMI */
}

/* ---- CMOS RTC ------------------------------------------------------------ */

static u8 cmos_idx, cmos_ram[128];

/*
 * ACPI fixed registers at the PS4 FADT's addresses: PM1a event 0x1000
 * (status, enable), PM1a control 0x1004, GPE0 0x1014 (4 status, 4 enable).
 * Nothing answers there on a PS4 (reads 0), so SCI_EN never shows and
 * Windows stops with ACPI_BIOS_ERROR. Here SCI_EN is always on: no SMI
 * handler exists to switch modes.
 */
#define PM1_EVT 0x1000
#define PM1_CNT 0x1004
#define GPE0    0x1014
#define C2_PORT 0x1771          /* SSDT _CST: reading it enters C2 */
static u8 acpi_regs[0x1C];      /* 0x1000..0x101B */

static u64 acpi_read(u32 port, int sz)
{
	u64 v = 0;
	if (flags & F_DEAD_PM)
		return 0;
	for (int i = sz - 1; i >= 0; i--) {
		u32 p = port + i;
		u8 b = (p >= PM1_EVT && p < PM1_EVT + sizeof acpi_regs) ? acpi_regs[p - PM1_EVT] : 0;
		if (p == PM1_CNT)
			b |= 1;         /* SCI_EN */
		v = v << 8 | b;
	}
	return v;
}

static void acpi_write(u32 port, int sz, u64 v)
{
	for (int i = 0; i < sz; i++, v >>= 8) {
		u32 p = port + i;
		u8 b = (u8)v;
		if (p < PM1_EVT || p >= PM1_EVT + sizeof acpi_regs)
			continue;
		u8 *r = &acpi_regs[p - PM1_EVT];
		if (p < PM1_EVT + 2 || (p >= GPE0 && p < GPE0 + 4))
			*r &= ~b;       /* status: write 1 to clear */
		else if (p == PM1_CNT + 1 && (b & 0x20))
			power_off_screen(2 | ((b >> 2) & 7) << 4);     /* SLP_EN: shut down (or sleep) */
		else if (p == PM1_CNT + 1)
			*r = b;
		else
			*r = b;
	}
}
static u8 rtc_a = 0x26, rtc_b = 0x02, rtc_c;
static u64 rtc_base, rtc_tsc0;           /* seconds since 2000-01-01 at rtc_tsc0 */
static u64 next_tick;
static int irq8_high;

static u32 bcd2bin(u8 v) { return (v >> 4) * 10 + (v & 15); }
static u8 bin2bcd(u32 v) { return (u8)(((v / 10) << 4) | (v % 10)); }

static long days_from_civil(long y, u32 m, u32 d)
{
	y -= m <= 2;
	long era = (y >= 0 ? y : y - 399) / 400;
	u32 yoe = (u32)(y - era * 400);
	u32 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (long)doe - 719468;
}

static void civil_from_days(long z, long *y, u32 *m, u32 *d)
{
	z += 719468;
	long era = (z >= 0 ? z : z - 146096) / 146097;
	u32 doe = (u32)(z - era * 146097);
	u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	long yy = (long)yoe + era * 400;
	u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	u32 mp = (5 * doy + 2) / 153;
	*d = doy - (153 * mp + 2) / 5 + 1;
	*m = mp + (mp < 10 ? 3 : -9);
	*y = yy + (*m <= 2);
}

static const long EPOCH2000 = 10957;    /* days_from_civil(2000, 1, 1) */

struct tm6 { u32 sec, min, hour, day, mon, year, wday; };

static void rtc_now(struct tm6 *t)
{
	u64 s = rtc_base + (rdtsc() - rtc_tsc0) / tsc_hz;
	long days = (long)(s / 86400) + EPOCH2000;
	u32 r = (u32)(s % 86400);
	long y;
	civil_from_days(days, &y, &t->mon, &t->day);
	t->year = (u32)y;
	t->hour = r / 3600;
	t->min = r / 60 % 60;
	t->sec = r % 60;
	t->wday = (u32)((days + 4) % 7) + 1;    /* 1970-01-01 was a Thursday; 1 = Sunday */
}

static void rtc_set(const struct tm6 *t)
{
	long days = days_from_civil(t->year, t->mon, t->day) - EPOCH2000;
	if (days < 0)
		days = 0;
	rtc_base = (u64)days * 86400 + t->hour * 3600 + t->min * 60 + t->sec;
	rtc_tsc0 = rdtsc();
}

static u8 rtc_enc(u32 v)
{
	return (rtc_b & 4) ? (u8)v : bin2bcd(v);
}

static u32 rtc_dec(u8 v)
{
	return (rtc_b & 4) ? v : bcd2bin(v);
}

static u8 rtc_hour_enc(u32 h)
{
	if (rtc_b & 2)
		return rtc_enc(h);
	u32 h12 = h % 12 ? h % 12 : 12;
	return rtc_enc(h12) | (h >= 12 ? 0x80 : 0);
}

static u32 rtc_hour_dec(u8 v)
{
	if (rtc_b & 2)
		return rtc_dec(v);
	u32 h = rtc_dec(v & 0x7F) % 12;
	return h + (v & 0x80 ? 12 : 0);
}

static void ioapic_raise(int pin);

static u64 rtc_period(void)
{
	u32 rs = rtc_a & 15;
	if (!rs)
		return 0;
	if (rs < 3)
		rs += 7;
	u64 hz = 32768UL >> (rs - 1);
	return tsc_hz / hz;
}

static void rtc_poll(void)
{
	u64 per = (rtc_b & 0x40) ? rtc_period() : 0;
	if (!per) {
		next_tick = 0;
		return;
	}
	u64 now = rdtsc();
	if (!next_tick) {
		next_tick = now + per;
		return;
	}
	if (now < next_tick)
		return;
	next_tick += per;
	if (now >= next_tick)           /* far behind: drop the lost ticks */
		next_tick = now + per;
	rtc_c |= 0xC0;                  /* IRQF | PF */
	st.ticks++;
	if (!irq8_high) {
		irq8_high = 1;          /* stays high until register C is read */
		ioapic_raise(8);
	}
	if ((st.ticks & 255) == 0)
		mark(2, (st.ticks & 256) ? 0x002060FF : 0x0000C0C0);
}

static u8 cmos_read(u8 i)
{
	struct tm6 t;
	switch (i) {
	case 0x00: rtc_now(&t); return rtc_enc(t.sec);
	case 0x02: rtc_now(&t); return rtc_enc(t.min);
	case 0x04: rtc_now(&t); return rtc_hour_enc(t.hour);
	case 0x06: rtc_now(&t); return (u8)t.wday;
	case 0x07: rtc_now(&t); return rtc_enc(t.day);
	case 0x08: rtc_now(&t); return rtc_enc(t.mon);
	case 0x09: rtc_now(&t); return rtc_enc(t.year % 100);
	case 0x32: rtc_now(&t); return rtc_enc(t.year / 100);
	case 0x0A: return rtc_a & 0x7F;             /* never "update in progress" */
	case 0x0B: return rtc_b;
	case 0x0C: {
		rtc_poll();
		u8 v = rtc_c;
		rtc_c = 0;
		irq8_high = 0;
		return v;
	}
	case 0x0D: return 0x80;
	default: return cmos_ram[i & 127];
	}
}

static void cmos_write(u8 i, u8 v)
{
	struct tm6 t;
	switch (i) {
	case 0x00: case 0x02: case 0x04: case 0x07: case 0x08: case 0x09: case 0x32:
		rtc_now(&t);
		if (i == 0x00) t.sec = rtc_dec(v);
		if (i == 0x02) t.min = rtc_dec(v);
		if (i == 0x04) t.hour = rtc_hour_dec(v);
		if (i == 0x07) t.day = rtc_dec(v);
		if (i == 0x08) t.mon = rtc_dec(v);
		if (i == 0x09) t.year = t.year / 100 * 100 + rtc_dec(v);
		if (i == 0x32) t.year = rtc_dec(v) * 100 + t.year % 100;
		if (t.sec < 60 && t.min < 60 && t.hour < 24 && t.day >= 1 && t.day <= 31 && t.mon >= 1 && t.mon <= 12)
			rtc_set(&t);
		return;
	case 0x0A:
		rtc_a = v & 0x7F;
		next_tick = 0;
		return;
	case 0x0B:
		rtc_b = v;
		next_tick = 0;
		return;
	case 0x0C: case 0x0D:
		return;
	default:
		cmos_ram[i & 127] = v;
	}
}

/* ---- I/O APIC ------------------------------------------------------------ */

static u32 ioregsel, ioapic_id = 0x08000000;
static u64 redir[IOAPIC_PINS];
static u32 pending;                             /* latched edges */

static void ioapic_raise(int pin)
{
	if (!(redir[pin] & 0x10000))
		pending |= 1u << pin;
}

static u32 ioapic_reg_read(u32 r)
{
	if (r == 0)
		return ioapic_id;
	if (r == 1)
		return 0x00170020 | ((IOAPIC_PINS - 1) << 16 & 0xFF0000);
	if (r == 2)
		return ioapic_id;
	if (r >= 0x10 && r < 0x10 + 2 * IOAPIC_PINS) {
		u64 e = redir[(r - 0x10) / 2];
		return (r & 1) ? (u32)(e >> 32) : (u32)e & ~0x5000u;   /* no delivery status, remote IRR */
	}
	return 0;
}

static void ioapic_reg_write(u32 r, u32 v)
{
	if (r == 0) {
		ioapic_id = v & 0x0F000000;
		return;
	}
	if (r >= 0x10 && r < 0x10 + 2 * IOAPIC_PINS) {
		u64 *e = &redir[(r - 0x10) / 2];
		if (r & 1)
			*e = (*e & 0xFFFFFFFFUL) | ((u64)v << 32);
		else
			*e = (*e & ~0xFFFFFFFFUL) | (v & ~0x5000u);
		if (*e & 0x10000)
			pending &= ~(1u << ((r - 0x10) / 2));
	}
}

static u32 ioapic_mmio_read(u32 off)
{
	if (off == 0x00)
		return ioregsel;
	if (off == 0x10)
		return ioapic_reg_read(ioregsel & 0xFF);
	return 0;
}

static void ioapic_mmio_write(u32 off, u32 v)
{
	if (off == 0x00)
		ioregsel = v & 0xFF;
	else if (off == 0x10)
		ioapic_reg_write(ioregsel & 0xFF, v);
	/* 0x40 EOI and the rest: nothing to do */
}

/*
 * Local APIC: the page is hidden too, so the guest cannot take LVTPC (our
 * performance counter NMI, the only thing that brings us back while the
 * guest runs) or soft-disable the APIC. Everything else goes to the real one.
 */
#define lvtpc_shadow (C->lvtpc_s)
#define last_icr (C->last_icr_s)

/*
 * Other CPUs (v33): the hypervisor started them before UEFI and parks them in
 * its own code. When the guest sends one INIT then STARTUP (the ICR write is
 * trapped here, as every local APIC access is), that CPU leaves its park and
 * runs the guest from the STARTUP vector in real mode, as it would on bare
 * hardware. INIT to a CPU already running the guest: an NMI brings it back
 * to its park. Nothing of this reaches the real local APIC.
 */
static u32 smp_inits, smp_sipis, smp_reinits, smp_ap_nmis, smp_ipis, smp_failed;
static u32 smp_icr_busy, smp_bad_pages, smp_prog;   /* row 54 */
static u32 smp_bc_count, smp_bc_id;
static u8 apic_ids[16];         /* the MADT's enabled local APICs */
static u64 tramp_pa;                /* the AP trampoline page */

/* a fixed/lowest-priority interrupt through the real local APIC, any CPU; the guest's ICR high kept */
static void send_vec(u32 vec, u32 dm, u32 logical, u32 dest)
{
	u32 hi = lapic_rd(0x310);
	lapic_wr(0x310, dest << 24);
	lapic_wr(0x300, (vec & 0xFF) | (dm & 7) << 8 | (logical & 1) << 11 | 1u << 14);
	for (int i = 0; i < 1000 && (lapic_rd(0x300) & 0x1000); i++)
		__asm__ volatile("pause");
	lapic_wr(0x310, hi);
	smp_ipis++;
}

/* does an MSI / redirection destination include this CPU? */
static int dest_is_self(u32 logical, u32 dest)
{
	if (!logical)
		return dest == (lapic_rd(0x20) >> 24);
	return (dest & (lapic_rd(0xD0) >> 24)) != 0;
}

static void smp_icr(u32 v)
{
	u32 dm = (v >> 8) & 7, sh = (v >> 18) & 3, dest = lapic_rd(0x310) >> 24;
	if (dm == 5 && (v & 0xC000) == 0x8000)  /* INIT level de-assert: nothing */
		return;
	for (u32 i = 1; i < ncpu; i++) {
		struct pcpu *c = PC(i);
		int hit = sh == 2 || sh == 3 || (sh == 0 && !(v & 0x800) && (c->apic_id == dest || dest == 0xFF));
		if (!hit || !c->state)
			continue;
		if (dm == 5) {
			smp_inits++;
			c->init_seen = 1;
			if (c->state == 2 && !c->reinit) {
				c->reinit = 1;
				c->our_nmi = 1;
				smp_reinits++;
				u32 hi = lapic_rd(0x310);
				lapic_wr(0x310, c->apic_id << 24);
				lapic_wr(0x300, 0x4400);        /* NMI: it goes back to its park */
				lapic_wr(0x310, hi);
			}
		} else if (c->init_seen) {
			smp_sipis++;
			c->init_seen = 0;
			c->sipi = 0x100 | (v & 0xFF);
		}
	}
}

static u32 lapic_mmio_read(u32 off)
{
	if (off == 0x340 && !(flags & F_NO_PMC))
		return lvtpc_shadow;
	return lapic_rd(off);
}

static void lapic_mmio_write(u32 off, u32 v)
{
	if (off == 0x340 && !(flags & F_NO_PMC)) {
		if (st.lvtpc_writes++ < 8 && (flags & F_DEBUGCON)) {
			dputs("hv: guest LVTPC ");
			dhex(v);
			dputs("\n");
		}
		lvtpc_shadow = v;
		return;
	}
	if (off == 0x300) {
		st.icr_writes++;
		last_icr = v;
		u32 dm = (v >> 8) & 7;
		if (ncpu > 1 && (dm == 5 || dm == 6)) {
			smp_icr(v);
			return;
		}
	}
	if (off == 0xF0 && !(v & 0x100)) {
		st.svr_fixes++;
		v |= 0x100;
	}
	lapic_wr(off, v);
}

static u32 mmio_read(u64 page, u32 off)
{
	return page == LAPIC ? lapic_mmio_read(off) : ioapic_mmio_read(off);
}

static void mmio_write(u64 page, u32 off, u32 v)
{
	if (page == LAPIC)
		lapic_mmio_write(off, v);
	else
		ioapic_mmio_write(off, v);
}

/* nested page fault: only the I/O APIC and local APIC pages are not present */
static u64 cfg_page, mcfg_base, iommu_base;
static u64 xbar, xpage;                 /* the xHCI's real registers; where the guest sees their first page (trapped: AC64 hidden) */
static u32 xhci_npfs;
static u32 cfg_npfs;
static u32 cfg_read(u32 off, int w);
static void cfg_write(u32 off, int w, u32 v);
static int cfg_kind(u32 dev, u32 fn);
static int e1k_page(u64 page);
static u64 e1k_mmio(u32 off, int w, int store, u64 val);
static u32 e1k_bar;
static u32 cfg_any_read(u32 dev, u32 fn, u32 off, int w);
static void cfg_any_write(u32 dev, u32 fn, u32 off, int w, u32 v);
static int sb_hide;             /* PS4: 00:14.0-6 and the IOMMU kept away from Windows */
/*
 * v31 on the PS4: Windows listed ~240 "Base System Device"s, 104D:90C8-90CF at
 * every empty device number of bus 0 (and dev 0/1 functions 3-7): the
 * southbridge answers config cycles there as aliases of 00:14.x. A BAR write to
 * one would move the real 14.x BAR. Bit f of sb_alias[d]: d.f reads absent.
 */
static u8 sb_alias[32];
static u32 sb_aliases;

#include "vdisk.c"

static void npf(void)
{
	u64 gpa = V64(V_EXITINFO2);
	u64 rip = V64(S_RIP);
	u8 b[16];
	st.npfs++;
	u64 page = gpa & ~0xFFFUL;
	if (page == LAPIC)
		st.lapic_npfs++;
	else if (mcfg_base && page >= mcfg_base && page < mcfg_base + (1UL << 20) &&
		 cfg_kind((page - mcfg_base) >> 15, (page >> 12) & 7))
		cfg_npfs++;
	else if (page == xpage && xpage)
		xhci_npfs++;
	else if (page == IOAPIC)
		mark(3, (st.npfs & 1) ? 0x00A040FF : 0x00602090);
	else if (va_gpa && page == va_gpa)
		;
	else if (e1k_page(page))
		;
	else
		stop(0x00FF8000, gpa);
	int n = read_guest(rip, b, 15);
	int i = 0, rex = 0, o16 = 0, a32 = 0;
	while (i < n) {
		u8 c = b[i];
		if (c == 0x66) { o16 = 1; i++; continue; }
		if (c == 0x67) { a32 = 1; i++; continue; }
		if ( c == 0xF0 || c == 0x2E || c == 0x36 || c == 0x3E || c == 0x26 || c == 0x64 || c == 0x65) { i++; continue; }
		break;
	}
	if (i < n && (b[i] & 0xF0) == 0x40)
		rex = b[i++];
	if (i + 2 > n)
		stop(0x00FF8000, 0xDEC0);
	u8 op = b[i++], op2 = 0;
	if (op == 0x0F)
		op2 = b[i++];
	int reg = 0;
	if (op == 0xA1 || op == 0xA3) {         /* mov eax/rax <-> [absolute address] (Windows HAL reads the APIC so) */
		int l64 = (V64(S_EFER) & 0x400) && (V16(S_CS + 2) & 0x200);
		i += l64 ? (a32 ? 4 : 8) : 4;
	} else {
	u8 modrm = b[i++];
	int mod = modrm >> 6, rm = modrm & 7;
	reg = ((modrm >> 3) & 7) | ((rex & 4) << 1);
	if (mod != 3 && rm == 4) {
		u8 sib = b[i++];
		if (mod == 0 && (sib & 7) == 5)
			i += 4;
	}
	if (mod == 0 && rm == 5)
		i += 4;
	else if (mod == 1)
		i += 1;
	else if (mod == 2)
		i += 4;
	}
	int width = (rex & 8) ? 8 : o16 ? 2 : 4;
	u32 off = (u32)(gpa & 0xFFF);
	int store;
	u64 val = 0;
	switch (op) {
	case 0x88: store = 1; width = 1; break;
	case 0x89: store = 1; break;
	case 0x8A: store = 0; width = 1; break;
	case 0x8B: store = 0; break;
	case 0xA1: store = 0; break;
	case 0xA3: store = 1; val = *greg(0); break;
	case 0xC6: store = 1; width = 1; val = b[i]; i += 1; break;
	case 0xC7: store = 1; val = o16 ? (u64)(b[i] | b[i + 1] << 8) : (u64)(b[i] | b[i + 1] << 8 | b[i + 2] << 16 | (u32)b[i + 3] << 24); i += o16 ? 2 : 4; break;
	case 0x0F:
		if (op2 != 0xB6 && op2 != 0xB7)
			stop(0x00FF8000, 0x0F00 | op2);
		store = 0;
		break;
	default:
		if (flags & F_DEBUGCON) {
			dputs("hv: npf decode gpa ");
			dhex(gpa);
			dputs(" bytes ");
			dhex(b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24 | (u64)b[4] << 32 | (u64)b[5] << 40);
			dputs(" xpage ");
			dhex(xpage);
			dputs("\n");
		}
		mark_bits(3, b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24);
		stop(0x00FF8000, 0xDE00 | op);
	}
	if (i > n)
		stop(0x00FF8000, 0xDEC1);
	if (mcfg_base && page >= mcfg_base && page < mcfg_base + (1UL << 20)) {    /* PCI config (bus 0): sized, no read-modify-write */
		int w = (op == 0x0F) ? (op2 == 0xB6 ? 1 : 2) : width;
		u32 dv = (page - mcfg_base) >> 15, fn = (page >> 12) & 7;
#define cfg_read(o, w) cfg_any_read(dv, fn, o, w)
#define cfg_write(o, w, v) cfg_any_write(dv, fn, o, w, v)
		if (store) {
			if (op == 0x88 || op == 0x89)
				val = (op == 0x88 && !rex && reg >= 4 && reg < 8) ? (*greg(reg - 4) >> 8) & 0xFF : *greg(reg);
			if (w == 8) {
				cfg_write(off, 4, (u32)val);
				cfg_write(off + 4, 4, (u32)(val >> 32));
			} else
				cfg_write(off, w, (u32)val);
		} else {
			u64 v = w == 8 ? (cfg_read(off, 4) | (u64)cfg_read(off + 4, 4) << 32) : cfg_read(off, w);
			u64 *r = greg(reg);
			if (op == 0x0F || w == 4 || w == 8)
				*r = v;
			else if (w == 1 && !rex && reg >= 4 && reg < 8) {
				r = greg(reg - 4);
				*r = (*r & ~0xFF00UL) | (v & 0xFF) << 8;
			} else if (w == 1)
				*r = (*r & ~0xFFUL) | (v & 0xFF);
			else
				*r = (*r & ~0xFFFFUL) | (v & 0xFFFF);
		}
		skip(rip + i);
		return;
#undef cfg_read
#undef cfg_write
	}
	if (va_gpa && page == va_gpa) {         /* the virtual AHCI's registers */
		int w = (op == 0x0F) ? (op2 == 0xB6 ? 1 : 2) : width;
		if (store) {
			if (op == 0x88 || op == 0x89)
				val = (op == 0x88 && !rex && reg >= 4 && reg < 8) ? (*greg(reg - 4) >> 8) & 0xFF : *greg(reg);
			va_mmio(off, w, 1, val);
		} else {
			u64 v = va_mmio(off, w, 0, 0);
			u64 *r = greg(reg);
			if (op == 0x0F || w == 4 || w == 8)
				*r = v;
			else if (w == 1 && !rex && reg >= 4 && reg < 8) {
				r = greg(reg - 4);
				*r = (*r & ~0xFF00UL) | (v & 0xFF) << 8;
			} else if (w == 1)
				*r = (*r & ~0xFFUL) | (v & 0xFF);
			else
				*r = (*r & ~0xFFFFUL) | (v & 0xFFFF);
		}
		skip(rip + i);
		return;
	}
	if (e1k_page(page)) {                   /* v43: the emulated e1000 (WiFi) */
		int w = (op == 0x0F) ? (op2 == 0xB6 ? 1 : 2) : width;
		if (store) {
			if (op == 0x88 || op == 0x89)
				val = (op == 0x88 && !rex && reg >= 4 && reg < 8) ? (*greg(reg - 4) >> 8) & 0xFF : *greg(reg);
			e1k_mmio((u32)(gpa - e1k_bar), w, 1, val);
		} else {
			u64 v = e1k_mmio((u32)(gpa - e1k_bar), w, 0, 0);
			u64 *r = greg(reg);
			if (op == 0x0F || w == 4 || w == 8)
				*r = v;
			else if (w == 1 && !rex && reg >= 4 && reg < 8) {
				r = greg(reg - 4);
				*r = (*r & ~0xFF00UL) | (v & 0xFF) << 8;
			} else if (w == 1)
				*r = (*r & ~0xFFUL) | (v & 0xFF);
			else
				*r = (*r & ~0xFFFFUL) | (v & 0xFFFF);
		}
		skip(rip + i);
		return;
	}
	if (page == xpage) {            /* xHCI registers: real access, sized; AC64 (byte 0x10 bit 0) reads 0 */
		int w = (op == 0x0F) ? (op2 == 0xB6 ? 1 : 2) : width;
		u64 a = xbar + (gpa - xpage);
		if (store) {
			if (op == 0x88 || op == 0x89)
				val = (op == 0x88 && !rex && reg >= 4 && reg < 8) ? (*greg(reg - 4) >> 8) & 0xFF : *greg(reg);
			if (w == 1) *(volatile u8 *)a = (u8)val;
			else if (w == 2) *(volatile u16 *)a = (u16)val;
			else if (w == 4) *(volatile u32 *)a = (u32)val;
			else *(volatile u64 *)a = val;
		} else {
			u64 v = w == 1 ? *(volatile u8 *)a : w == 2 ? *(volatile u16 *)a : w == 4 ? *(volatile u32 *)a : *(volatile u64 *)a;
			if (off <= 0x10 && off + w > 0x10)
				v &= ~(1UL << ((0x10 - off) * 8));
			u64 *r = greg(reg);
			if (op == 0x0F || w == 4 || w == 8)
				*r = v;
			else if (w == 1 && !rex && reg >= 4 && reg < 8) {
				r = greg(reg - 4);
				*r = (*r & ~0xFF00UL) | (v & 0xFF) << 8;
			} else if (w == 1)
				*r = (*r & ~0xFFUL) | (v & 0xFF);
			else
				*r = (*r & ~0xFFFFUL) | (v & 0xFFFF);
		}
		skip(rip + i);
		return;
	}
	if (store) {
		if (op == 0x88 || op == 0x89) {
			if (op == 0x88 && !rex && reg >= 4 && reg < 8)
				val = (*greg(reg - 4) >> 8) & 0xFF;
			else
				val = *greg(reg);
		}
		u32 v = (u32)val;
		if (width == 1) {
			u32 cur = mmio_read(page, off & ~3u);
			int sh = (off & 3) * 8;
			v = (cur & ~(0xFFu << sh)) | ((v & 0xFF) << sh);
			off &= ~3u;
		} else if (width == 2) {
			v &= 0xFFFF;
		}
		mmio_write(page, off, v);
	} else {
		u32 v = mmio_read(page, off & ~3u) >> ((off & 3) * 8);
		u64 *r = greg(reg);
		if (op == 0x0F)
			*r = op2 == 0xB6 ? (v & 0xFF) : (v & 0xFFFF);
		else if (width == 1) {
			if (!rex && reg >= 4 && reg < 8) {
				r = greg(reg - 4);
				*r = (*r & ~0xFF00UL) | ((u64)(v & 0xFF) << 8);
			} else
				*r = (*r & ~0xFFUL) | (v & 0xFF);
		} else if (width == 2)
			*r = (*r & ~0xFFFFUL) | (v & 0xFFFF);
		else
			*r = v;         /* 32-bit loads zero the top; 64-bit: high dword 0 */
	}
	skip(rip + i);
}

/* ---- interrupt injection ------------------------------------------------- */

/*
 * A tick that cannot go in now (guest IF = 0 or in an interrupt shadow) waits
 * for the next exit, and Windows often runs with IF = 0 when exits happen
 * (PS4 run v20: 12% of the RTC ticks reached it, its clock ran slow, the boot
 * dots stalled). So: a virtual interrupt request with the VINTR intercept,
 * which exits the moment the guest can take an interrupt.
 */
static u32 vintr_exits;
static void vintr_arm(int on)
{
	if (on) {
		V64(V_INTR) = (V64(V_INTR) & ~(0xFFUL << 8 | 0xFUL << 16 | 1UL << 20)) | 1UL << 8 | 0xFUL << 16 | 1UL << 20;   /* V_IRQ, prio 15, ignore V_TPR */
		V32(V_MISC1) |= 1u << 4;        /* intercept VINTR */
	} else {
		V64(V_INTR) &= ~(1UL << 8);
		V32(V_MISC1) &= ~(1u << 4);
	}
}

static void try_inject(void)
{
	if (pending && ncpu > 1)        /* pins aimed at another CPU: through the real local APICs */
		for (int p = 0; p < IOAPIC_PINS; p++)
			if ((pending >> p) & 1) {
				u64 e = redir[p];
				u32 vec = (u32)e & 0xFF;
				if (vec >= 0x10 && !dest_is_self((e >> 11) & 1, (u32)(e >> 56))) {
					send_vec(vec, (e >> 8) & 7, (e >> 11) & 1, (u32)(e >> 56));
					pending &= ~(1u << p);
					st.injected++;
				}
			}
	if (!pending || (V32(V_EVENTINJ) & 0x80000000u)) {
		if (!pending)
			vintr_arm(0);
		return;
	}
	if (!(V64(S_RFLAGS) & 0x200) || (V64(V_SHADOW) & 1)) {
		if (!(flags & F_NO_VINTR))
			vintr_arm(1);
		return;
	}
	vintr_arm(0);
	int best = -1, bv = -1;
	for (int p = 0; p < IOAPIC_PINS; p++)
		if ((pending >> p) & 1) {
			int v = (int)(redir[p] & 0xFF);
			if (v > bv)
				bv = v, best = p;
		}
	if (bv < 0x10)  {               /* not a usable vector: drop */
		pending = 0;
		return;
	}
	u32 ppr = lapic_rd(0xA0);       /* guest TPR (CR8) and real in-service level */
	if ((u32)(bv & 0xF0) <= (ppr & 0xF0))
		return;
	V64(V_EVENTINJ) = (u64)bv | (1UL << 31);
	pending &= ~(1u << best);
	st.injected++;
}

/* ---- PS4 USB: the southbridge's xHCI as a plain PCI xHCI ------------------
 *
 * The PS4 southbridge (Aeolia/Belize, 104d:90xx) puts its USB controllers in
 * function 00:14.7, class 0x088007, so Windows loads no driver for it. Its
 * interrupts leave through the southbridge's own MSI unit (the "glue" in
 * 00:14.4 BAR4), not the function's MSI capability, and Linux runs all of it
 * behind the AMD IOMMU with interrupt remapping, which a crash kexec leaves on
 * with Linux's (soon overwritten) tables.
 *
 * So, before UEFI: the IOMMU off, every glue MSI masked (as the Linux driver
 * does at probe). Then the hypervisor hides 00:14.7's config page (MMCONFIG
 * and ports 0xCF8/0xCFC) and passes accesses through, but reads the class as
 * xHCI (0x0C0330), and copies what Windows writes to the MSI capability into
 * the glue for xHCI controller 0 (BAR0; the keyboard ports). Rest of the
 * function (BAR2: the HDD's AHCI on Belize, BAR4: controller 2) stays idle.
 */
static u64 glue;
static u32 boot_bars[9][6], glue_moves;      /* 00:14.0-7 and the GPU 00:01.0 at boot; row 27-28 */
static u64 bar_of(u32 dev, u32 fn, int i);
static int usb_dev = -1, usb_fn;        /* bus 0 */
static u32 cf8;
static u32 usb_flags;                   /* 1 glue, 2 IOMMU: our table, 4 MSI set, 8 target */
static u32 sb_quiet;                    /* row 19: xHCI 0 / 2 halted, AHCI ports stopped, IOMMU control */
static u32 cfg_ios, msi_sets, msi_data, msi_lo, msi_en_sh, usb_kicks, usb_ipseen, ipi_irr, ipi_inj, erdp_moves, lat_last, lat_max, blk_last, blk_polls, force_inj;
static u32 usb_ctl;                     /* the xHCI Windows gets: controller 0, 1 or 2 (BAR 0, 2, 4), shown as BAR0 */
static u32 bar_sh[2], bar_size, bar_fl;  /* the BAR0 the guest sees; the hardware BAR never moves */
static u32 usb_boot_ports, usb_misc, usb_moves;    /* row 22: connected ports at boot (0 | 2 << 16); row 24 bits */

static u32 pci_rd32(int dev, int fn, int off)
{
	outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (off & 0xFC));
	return inl(0xCFC);
}

static volatile u8 *cfg_ptr(u32 off)
{
	return (volatile u8 *)(mcfg_base + ((u64)usb_dev << 15) + ((u64)usb_fn << 12) + off);
}

/* the real config space of the USB function, sized */
static u32 cfg_real_rd(u32 off, int w)
{
	if (mcfg_base) {
		volatile u8 *a = cfg_ptr(off);
		return w == 1 ? *a : w == 2 ? *(volatile u16 *)a : *(volatile u32 *)a;
	}
	outl(0xCF8, 0x80000000u | usb_dev << 11 | usb_fn << 8 | (off & 0xFC));
	return w == 1 ? inb(0xCFC + (off & 3)) : w == 2 ? inw(0xCFC + (off & 2)) : inl(0xCFC);
}

static void cfg_real_wr(u32 off, int w, u32 v)
{
	if (mcfg_base) {
		volatile u8 *a = cfg_ptr(off);
		if (w == 1) *a = (u8)v;
		else if (w == 2) *(volatile u16 *)a = (u16)v;
		else *(volatile u32 *)a = v;
		return;
	}
	outl(0xCF8, 0x80000000u | usb_dev << 11 | usb_fn << 8 | (off & 0xFC));
	if (w == 1) outb(0xCFC + (off & 3), (u8)v);
	else if (w == 2) outw(0xCFC + (off & 2), (u16)v);
	else outl(0xCFC, v);
}

#define GLUE_MSI(x) (*(volatile u32 *)(glue + 0x1C8000 + 0x400 + (x)))

/* aeolia_config_msi() of the PS4 Linux driver, for one function and subfunction */
static void glue_msi(u32 func, u32 sub, u32 addr, u32 data)
{
	GLUE_MSI(0) &= ~5u;
	GLUE_MSI(0x8) = 0xFFFFFFFF;
	GLUE_MSI(0xC + (func << 2)) = 0xB7FFFF00 + func * 16;
	GLUE_MSI(0xAC + (func << 2)) = addr;
	GLUE_MSI(0xCC + (func << 2)) = 0;
	GLUE_MSI(0x8C + (func << 2)) = data & 0xFFE0;
	u32 off = func < 4 ? (func << 4 | sub << 2) : func == 4 ? 0x40 + (sub << 2) : 0xA0 + ((func - 5) << 4) + (sub << 2);
	GLUE_MSI(0x100 + off) = data & 0x1F;
	GLUE_MSI(0x4C + (func << 2)) |= (func == 4 ? 0x80000000u : 0x01000000u) | 1u << sub;   /* function, then subfunction (Linux: unmask) */
	GLUE_MSI(0) |= 5;
}

/* Windows wrote the MSI capability (0x50 on the PS4): follow it in the glue */
static u32 msi_cap, pcie_cap, nosnoop_fixes, pm_shadow;
static void msi_sync(void)
{
	if (!msi_cap)
		return;
	u32 ctl = cfg_real_rd(msi_cap + 2, 2);
	u32 lo = cfg_real_rd(msi_cap + 4, 4);
	u32 data = cfg_real_rd(msi_cap + ((ctl & 0x80) ? 12 : 8), 2);
	if (!(usb_flags & 1) && NOMSI) {     /* bench: Windows' enable kept in msi_en_sh, the real one off */
		if (ctl & 1)
			cfg_real_wr(msi_cap + 2, 2, ctl & ~1u);
		if (msi_en_sh && lo) {
			msi_sets++;
			msi_data = data;
			msi_lo = lo;
		}
		return;
	}
	if ((ctl & 1) && lo && !(usb_flags & 1)) {      /* bench: no glue, just count */
		msi_sets++;
		msi_data = data;
		msi_lo = lo;
		return;
	}
	if (!(usb_flags & 1))
		return;
	if ((ctl & 1) && lo) {
		u64 g = bar_of(0x14, 4, 4);     /* Windows may have moved the glue's BAR: write it where it is now */
		if (g && g != glue) {
			glue = g;
			glue_moves++;
		}
		glue_msi(7, usb_ctl, lo, data);  /* subfunction = controller (Belize: 1 is the AHCI) */
		msi_sets++;
		msi_data = data;
		msi_lo = lo;
		usb_flags |= 4;
	} else {
		GLUE_MSI(0x4C + (7 << 2)) &= ~(1u << usb_ctl);
	}
}

static void bar_update(void);

static u32 cfg_read(u32 off, int w)
{
	u32 o = off & ~3u, d;
	if (xbar && o >= 0x10 && o < 0x28)     /* BARs: ours (BAR0/1), the rest hidden */
		d = o == 0x10 ? (bar_sh[0] & ~(bar_size - 1) & ~0xFu) | bar_fl : o == 0x14 && (bar_fl & 4) ? bar_sh[1] : 0;
	else
		d = cfg_real_rd(o, 4);
	if (msi_cap && msi_en_sh && o == ((msi_cap + 2) & ~3u))
		d |= 1u << (((msi_cap + 2) & 3) * 8);
	if ((off & ~3u) == 8)
		d = (d & 0xFF) | 0x0C033000;    /* class: USB xHCI */
	if (pm_cap) {                           /* v50: the power management capability left out of the list:
						   Windows keeps the controller in D0, so a dongle plugged in later is seen */
		u32 nx = (cfg_real_rd(pm_cap, 4) >> 8) & 0xFC;
		if (o == 0x34 && (d & 0xFF) == pm_cap)
			d = (d & ~0xFFu) | nx;
		for (u32 p = cfg_real_rd(0x34, 4) & 0xFC, i = 0; p && p != pm_cap && i < 16; i++) {
			u32 next = (cfg_real_rd(p, 4) >> 8) & 0xFC;
			if (next == pm_cap && o == (p & ~3u)) {
				u32 sh = ((p + 1) & 3) * 8;
				d = (d & ~(0xFFu << sh)) | nx << sh;
			}
			p = next;
		}
	}
	if (vd_pm_guard() && o == ((pm_cap + 4) & ~3u)) {      /* PMCSR: the power state Windows asked for */
		u32 sh = ((pm_cap + 4) & 3) * 8;
		d = (d & ~(3u << sh)) | pm_shadow << sh;
	}
	d >>= (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void cfg_write(u32 off, int w, u32 v)
{
	u32 o = off & ~3u;
	if (xbar && o >= 0x10 && o < 0x28) {
		if (o < 0x18) {
			u32 sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
			u32 *b = &bar_sh[(o - 0x10) >> 2];
			*b = (*b & ~m) | ((v << sh) & m);
			bar_update();
		}
		return;
	}
	if (NOMSI && msi_cap && off <= msi_cap + 2 && off + w > msi_cap + 2)
		msi_en_sh = (v >> ((msi_cap + 2 - off) * 8)) & 1;
	if (vd_pm_guard() && off <= pm_cap + 4 && off + w > pm_cap + 4) {
		/* D3 would switch off the whole function, the drive's AHCI (BAR2) too:
		   Windows sees the state it wrote, the device stays in D0 */
		u32 sh = (pm_cap + 4 - off) * 8;
		pm_shadow = (v >> sh) & 3;
		if (pm_shadow)
			pm_blocks++;
		v &= ~(3u << sh);
	}
	cfg_real_wr(off, w, v);
	if (pcie_cap && off <= pcie_cap + 9 && off + w > pcie_cap + 8) {
		u32 dc = cfg_real_rd(pcie_cap + 8, 2);
		if (dc & 0x800) {               /* Enable No Snoop: off */
			cfg_real_wr(pcie_cap + 8, 2, dc & ~0x800u);
			nosnoop_fixes++;
		}
	}
	if (xbar && o == 4)
		bar_update();
	if (vd && !(flags & F_BENCH_DISK) && o == 4 && (cfg_real_rd(4, 2) & 6) != 6)
		cfg_real_wr(4, 2, cfg_real_rd(4, 2) | 6);       /* BAR2 is the drive we serve: decode and bus master stay on */
	if (msi_cap && off < msi_cap + 16 && off + w > msi_cap)
		msi_sync();
}

/*
 * 00:14.3, the southbridge's SD host (the internal WiFi, Marvell 88W8897 on
 * SDIO): a standard SDHCI with one slot at BAR0 (PS4 Linux: sdhci-pci with
 * class 08 05 01 forced, MSI through the glue, DMA below 2 GB). Windows sees
 * it as "SD host, DMA": class 0x080501, slot register 0x40 = 0 (one slot,
 * BAR0), BAR0 only, no INTx, our own MSI capability at 0xC0, which goes into
 * the glue for function 3. sd_poll() sends the vector itself when an
 * interrupt waits (as usb_poll() does for the xHCI). Row 55.
 */
static int sd_on;
static u32 sd_bar, sd_sizing, sd_moves, sd_msi_ctl, sd_msi_lo, sd_msi_hi, sd_msi_data, sd_msi_sets, sd_kicks;
static void sd_msi_sync(void)
{
	if (!glue)
		return;
	if ((sd_msi_ctl & 1) && sd_msi_lo) {
		glue_msi(3, 0, sd_msi_lo, sd_msi_data);
		sd_msi_sets++;
	} else
		GLUE_MSI(0x4C + (3 << 2)) &= ~1u;
}

static u32 sd_cfg_dword(u32 o)
{
	switch (o) {
	case 0x00: case 0x2C: return pci_rd32(0x14, 3, o);
	case 0x04: return (pci_rd32(0x14, 3, 4) & 0xFFFF) | 0x00100000;        /* status: capability list */
	case 0x08: return (pci_rd32(0x14, 3, 8) & 0xFF) | 0x08050100;          /* SD host, standard, DMA */
	case 0x0C: return pci_rd32(0x14, 3, 0x0C) & 0x00FFFFFF;
	case 0x10: return sd_sizing ? 0xFFFFF000u : sd_bar;
	case 0x34: return 0xC0;
	case 0x3C: return 0xFF;                 /* no INTx pin */
	case 0x40: return 0;                    /* one slot, BAR0 */
	case 0xC0: return 0x00800005 | (sd_msi_ctl & 1) << 16;   /* MSI, 64-bit address */
	case 0xC4: return sd_msi_lo;
	case 0xC8: return sd_msi_hi;
	case 0xCC: return sd_msi_data;
	default: return 0;
	}
}

static u32 sd_cfg_read(u32 off, int w)
{
	u32 d = sd_cfg_dword(off & ~3u) >> (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void sd_cfg_write(u32 off, int w, u32 v)
{
	u32 o = off & ~3u, sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
	u32 d = (sd_cfg_dword(o) & ~m) | (v << sh & m);
	switch (o) {
	case 0x04:
		if (m & 0xFFFF)
		{
			outl(0xCF8, 0x80000000u | 0x14 << 11 | 3 << 8 | 4);
			outw(0xCFC, (u16)(d & 0x0406));
		}
		break;
	case 0x10:      /* sizing reads back 4 KB; the real BAR does not move */
		if ((d & 0xFFFFF000u) == 0xFFFFF000u)
			sd_sizing = 1;
		else {
			sd_sizing = 0;
			if ((d & 0xFFFFF000u) != sd_bar)
				sd_moves++;
		}
		break;
	case 0xC0: sd_msi_ctl = (d >> 16) & 1; sd_msi_sync(); break;
	case 0xC4: sd_msi_lo = d & ~3u; sd_msi_sync(); break;
	case 0xC8: sd_msi_hi = d; break;
	case 0xCC: sd_msi_data = d & 0xFFFF; sd_msi_sync(); break;
	}
}

/*
 * The WiFi chip on the SD bus (00:14.3, SDHCI): PIO commands, no interrupts.
 * Linux (mwifiex_sdio) left it selected with its firmware running, so CMD52
 * may work at once; otherwise the SDIO start: CMD0, CMD5, CMD3, CMD7.
 * Row 56: stage (1 host on, 2 CMD52 at once, 3 after init, 4 CIS read, 5
 * firmware status read) | errors << 4 | the last error status << 8 (8 bits)
 * | firmware status << 16 (0xFEDC: running). Row 57: vendor << 16 | device
 * (02DF:912D for the 88W8897).
 */
static void udelay(u64 us);
static u32 sdp_stage, sdp_errs, sdp_lasterr, sdp_fw, sdp_id;
#define SDR8(o) (*(volatile u8 *)(sd_bar + (u64)(o)))
#define SDR16(o) (*(volatile u16 *)(sd_bar + (u64)(o)))
#define SDR32(o) (*(volatile u32 *)(sd_bar + (u64)(o)))
static int sd_cmd(u32 idx, u32 arg, u32 fl, u32 *resp)
{
	u64 t0 = rdtsc();
	while (SDR32(0x24) & 1)                 /* command inhibit */
		if (rdtsc() - t0 > tsc_hz / 10)
			return -1;
	SDR32(0x30) = 0xFFFFFFFF;               /* status: all clear */
	SDR32(0x08) = arg;
	SDR16(0x0C) = 0;                        /* transfer mode: no data */
	SDR16(0x0E) = (u16)(idx << 8 | fl);
	t0 = rdtsc();
	for (;;) {
		u32 st = SDR32(0x30);
		if (st & 0x8000) {              /* error */
			sdp_errs++;
			sdp_lasterr = st >> 16;
			SDR32(0x30) = st;
			SDR8(0x2F) = 2;         /* reset the command line */
			for (int i = 0; i < 100000 && (SDR8(0x2F) & 2); i++)
				__asm__ volatile("pause");
			return -2;
		}
		if (st & 1)
			break;
		if (rdtsc() - t0 > tsc_hz / 10)
			return -3;
	}
	SDR32(0x30) = 1;
	if (resp)
		*resp = SDR32(0x10);
	return 0;
}

static int sd_rd52(u32 fn, u32 addr, u32 *v)    /* CMD52 read, R5 */
{
	u32 r;
	if (sd_cmd(52, fn << 28 | addr << 9, 0x1A, &r))
		return -1;
	if (r & 0xCB00)                         /* R5 flags: CRC, illegal, error, function, range */
		return -2;
	*v = r & 0xFF;
	return 0;
}

static void sd_probe(void)
{
	if (SDR32(0x24) == 0xFFFFFFFFu)
		return;
	SDR16(0x34) = 0xFEFF;                   /* status bits latch (not the card interrupt) */
	SDR16(0x36) = 0xFFFF;
	SDR32(0x38) = 0;                        /* but nothing is signalled */
	if (!(SDR8(0x29) & 1))
		SDR8(0x29) = 0x0F;              /* 3.3 V, on */
	if ((SDR16(0x2C) & 5) != 5) {           /* clocks: internal on, stable, then the card's (400 kHz) */
		u32 base = (u32)(SDR32(0x40) >> 8) & 0xFF;
		u32 div = 1;
		while (base && base * 1000 / (2 * div) > 400)
			div <<= 1;
		SDR16(0x2C) = (u16)(((div & 0xFF) << 8) | ((div >> 8) & 3) << 6 | 1);
		for (int i = 0; i < 100000 && !(SDR16(0x2C) & 2); i++)
			udelay(1);
		SDR16(0x2C) |= 4;
		udelay(1000);
	}
	SDR8(0x2E) = 0x0E;                      /* data timeout: longest */
	sdp_stage = 1;
	u32 v;
	if (!sd_rd52(0, 0, &v))
		sdp_stage = 2;
	else {
		u32 ocr = 0, r;
		sd_cmd(0, 0, 0, 0);
		udelay(2000);
		if (!sd_cmd(5, 0, 0x02, &ocr)) {
			u64 t0 = rdtsc();
			do {
				if (sd_cmd(5, ocr & 0x00FF8000, 0x02, &r))
					break;
				udelay(10000);
			} while (!(r & 0x80000000u) && rdtsc() - t0 < tsc_hz);
			if ((r & 0x80000000u) && !sd_cmd(3, 0, 0x1A, &r) && !sd_cmd(7, r & 0xFFFF0000u, 0x1B, 0) && !sd_rd52(0, 0, &v))
				sdp_stage = 3;
		}
	}
	if (sdp_stage < 2)
		return;
	u32 c0, c1, c2;                         /* the common CIS: its MANFID tuple */
	if (!sd_rd52(0, 9, &c0) && !sd_rd52(0, 10, &c1) && !sd_rd52(0, 11, &c2)) {
		u32 p = c0 | c1 << 8 | c2 << 16;
		for (int n = 0; n < 32 && p; n++) {
			u32 code, len;
			if (sd_rd52(0, p, &code) || code == 0xFF || sd_rd52(0, p + 1, &len))
				break;
			if (code == 0x20 && len >= 4) {
				u32 b[4];
				int ok = 1;
				for (int i = 0; i < 4; i++)
					ok &= !sd_rd52(0, p + 2 + i, &b[i]);
				if (ok) {
					sdp_id = (b[0] | b[1] << 8) << 16 | (b[2] | b[3] << 8);
					sdp_stage = 4;
				}
				break;
			}
			p += 2 + len;
		}
	}
	u32 ioe;                                /* function 1 on, then its firmware status (0xC0, 0xC1) */
	if (!sd_rd52(0, 2, &ioe)) {
		if (!(ioe & 2)) {
			sd_cmd(52, 1u << 31 | 2 << 9 | (ioe | 2), 0x1A, 0);
			for (int i = 0; i < 100 && (sd_rd52(0, 3, &v) || !(v & 2)); i++)
				udelay(1000);
		}
		u32 lo, hi;
		if (!sd_rd52(1, 0xC0, &lo) && !sd_rd52(1, 0xC1, &hi)) {
			sdp_fw = lo | hi << 8;
			sdp_stage = 5;
		}
	}
}

#include "wifi.c"

static void sd_send(void)
{
	u32 v = sd_msi_data & 0xFF;
	if (v < 0x10 || ((sd_msi_data >> 8) & 6))
		return;
	sd_kicks++;
	if (ncpu > 1 && !dest_is_self((sd_msi_lo >> 2) & 1, (sd_msi_lo >> 12) & 0xFF)) {
		send_vec(v, (sd_msi_data >> 8) & 7, (sd_msi_lo >> 2) & 1, (sd_msi_lo >> 12) & 0xFF);
		return;
	}
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0x44000 | v);
}

/* an SDHCI interrupt waiting (status & signal enable) 1 ms after the last one: send it */
static void sd_poll(void)
{
	if (!sd_on || !(sd_msi_ctl & 1) || !sd_msi_lo || !(pci_rd32(0x14, 3, 4) & 2))
		return;
	static u64 last, t0;
	u64 now = rdtsc();
	if (now - last < tsc_hz / 5000)
		return;
	last = now;
	volatile u32 *r = (volatile u32 *)(u64)sd_bar;
	u32 st = r[0x30 / 4], sig = r[0x38 / 4];
	if (st == 0xFFFFFFFFu || !(st & sig)) {
		t0 = 0;
		return;
	}
	if (!t0) {
		t0 = now;
		return;
	}
	if (now - t0 < tsc_hz / 1000)
		return;
	u32 v = sd_msi_data & 0xFF;
	if (lapic_rd(0x200 + (v >> 5) * 0x10) & 1u << (v & 31))
		return;                 /* already waiting in the local APIC */
	sd_send();
	t0 = now;
}

/*
 * The rest of the southbridge (00:14.0-6) and the IOMMU (00:00.2): Windows has
 * no driver for them, so it may switch off their decode and bus mastering or
 * give them new BARs. But 14.4 sends every southbridge MSI (the xHCI's too) and
 * holds the glue we program, and the IOMMU reads its device table by DMA. So
 * Windows does not get to see them: 14.1-6 and 00:00.2 read as absent; 14.0
 * (function 0, needed for Windows to look at 14.7) shows its ID but no BARs,
 * and every write to them is dropped.
 */
/*
 * Split GPU (F_SPLIT_GPU): Windows refuses a render-only GPU as the boot
 * display ("render-only devices are not allowed as the primary graphics
 * device"). So the AMD GPU reads as class 0380 (3D controller, AMD's driver
 * still matches by ID) and a fake VGA function at 00:03.0 (no driver: Windows'
 * Basic Display) owns the screen: its BAR0 is a guest-physical alias (nested
 * paging) of the frame buffer the GPU already scans out, at 0xE1000000.
 */
#define FV_DEV  3
#define FV_BAR  0xF6000000u
#define FV_SIZE 0x01000000u
#define FV_FB   0xE1000000UL
static u32 fv_cmd = 0x0007, fv_sizing, fv_line;
static u64 fb_moved; static u32 fb_ms;   /* the moved frame buffer (PS4 Pro) */

static u32 fv_cfg_dword(u32 o)
{
	switch (o) {
	case 0x00: return 0x11111234;           /* QEMU std VGA IDs: no inbox driver but Basic Display */
	case 0x04: return fv_cmd;
	case 0x08: return 0x03000002;           /* VGA, rev 2 */
	case 0x10: return (fv_sizing ? ~(FV_SIZE - 1) : FV_BAR) | 8;   /* 32-bit, prefetchable */
	case 0x2C: return 0x11001AF4;
	case 0x3C: return fv_line;
	}
	return 0;
}

static u32 fv_cfg_read(u32 off, int w)
{
	u32 d = fv_cfg_dword(off & ~3u) >> (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void fv_cfg_write(u32 off, int w, u32 v)
{
	u32 o = off & ~3u, sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
	u32 d = (fv_cfg_dword(o) & ~m) | (v << sh & m);
	if (o == 0x04)
		fv_cmd = d & 0x0407;
	else if (o == 0x10)
		fv_sizing = (d & 0xFFFFFFF0u) == 0xFFFFFFF0u;   /* moves are ignored: the BAR stays put */
	else if (o == 0x3C)
		fv_line = d & 0xFF;
}

static int cfg_kind(u32 dev, u32 fn)     /* 0 pass, 1 our xHCI, 2 absent, 3 read-only, no BARs, 4 the virtual AHCI, 5 the SD host, 6 e1000, 7 fake VGA, 8 GPU as 0380 */
{
	if (usb_dev >= 0 && dev == (u32)usb_dev && fn == (u32)usb_fn)
		return 1;
	if (vd && dev == vd_dev && fn == vd_fn)
		return 4;
	if ((flags & F_BENCH_DISK) && dev == 9 && fn == 0)
		return 2;
	if (sd_on && dev == 0x14 && fn == 3)
		return 5;
	if (e1k_on && dev == 0x14 && fn == 5)
		return 6;
	if ((flags & F_SPLIT_GPU) && dev == FV_DEV && fn == 0)
		return 7;
	if ((flags & F_SPLIT_GPU) && dev == 1 && fn == 0)
		return 8;
	if (!sb_hide)
		return 0;
	if (dev < 32 && (sb_alias[dev] >> fn & 1))
		return 2;
	if (dev == 0x14 && fn == 0)
		return 3;
	if ((dev == 0x14 && fn < 7) || (dev == 0 && fn == 2))
		return 2;
	return 0;
}

static u32 cfg_any_read(u32 dev, u32 fn, u32 off, int w)
{
	int k = cfg_kind(dev, fn);
	if (k == 1)
		return cfg_read(off, w);
	if (k == 4)
		return va_cfg_read(off, w);
	if (k == 5)
		return sd_cfg_read(off, w);
	if (k == 6)
		return e1k_cfg_read(off, w);
	if (k == 7)
		return fv_cfg_read(off, w);
	u32 o = off & ~3u, d;
	if (k == 2)
		d = 0xFFFFFFFF;
	else if (k == 3)
		d = (o >= 0x10 && o < 0x28) || o == 0x30 ? 0 : pci_rd32(dev, fn, o);
	else {
		d = pci_rd32(dev, fn, o);
		if (k == 8 && o == 0x08)
			d = (d & 0xFF) | 0x03800000u;   /* 3D controller */
	}
	d >>= (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void cfg_any_write(u32 dev, u32 fn, u32 off, int w, u32 v)
{
	int k = cfg_kind(dev, fn);
	if (k == 1)
		cfg_write(off, w, v);
	else if (k == 4)
		va_cfg_write(off, w, v);
	else if (k == 5)
		sd_cfg_write(off, w, v);
	else if (k == 6)
		e1k_cfg_write(off, w, v);
	else if (k == 7)
		fv_cfg_write(off, w, v);
	else if (k == 8) {                      /* the GPU: every write goes through */
		outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (off & 0xFC));
		if (w == 1) outb(0xCFC + (off & 3), (u8)v);
		else if (w == 2) outw(0xCFC + (off & 2), (u16)v);
		else outl(0xCFC, v);
	}
}

/* ---- the southbridge IOMMU --------------------------------------------------
 * IVRS puts only 00:14.x behind it. Linux left it on, with its tables in RAM
 * that UEFI and Windows reuse. Switched off, the devices Linux left running
 * (Ethernet receive, the second xHCI) DMA to their old I/O addresses as if they
 * were physical ones: just under 2 GB, where UEFI and Windows live. So: our own
 * device table, where the xHCI function (its DMA) and the glue (every Aeolia MSI
 * comes from 14.4) pass untranslated and the other 14.x functions are blocked. */
static u64 iommu_dt[1024] __attribute__((aligned(4096)));      /* 256 devices, bus 0 */
static u32 iommu_cmdbuf[1024] __attribute__((aligned(4096)));  /* 256 commands */
static volatile u64 iommu_done;
static u32 iommu_tail;
/*
 * DMA of the southbridge functions that work (14.4 glue, 14.7 xHCI): through
 * an identity page table with Force Coherent in every entry, as Linux's AMD
 * IOMMU driver writes them (IOMMU_PTE_FC). The southbridge sends its DMA
 * non-snooped (Sony maps it like Garlic): passed untranslated (DTE V=0, as
 * builds up to v18 did), its event-ring writes went past the CPU caches and
 * Windows read stale events (PS4 run v17: 118k interrupts sent, 9 events read,
 * DRIVER_PNP_WATCHDOG). FC makes the IOMMU mark every access snooped.
 * Mode 3: root = level 3 (1 GB per entry), 4 level-2 tables of 2 MB leaves: 0-4 GB.
 */
static u64 iommu_l3[512] __attribute__((aligned(4096)));
static u64 iommu_l2[4][512] __attribute__((aligned(4096)));
#define IOPTE_PR (1UL << 0)
#define IOPTE_FC (1UL << 60)
#define IOPTE_IR (1UL << 61)
#define IOPTE_IW (1UL << 62)

static void iommu_identity_fc(void)
{
	for (int i = 0; i < 512; i++)
		iommu_l3[i] = 0;
	for (u64 g = 0; g < 4; g++) {
		for (u64 j = 0; j < 512; j++)   /* NextLevel 0 at level 2: a 2 MB page */
			iommu_l2[g][j] = ((g << 30) + (j << 21)) | IOPTE_PR | IOPTE_FC | IOPTE_IR | IOPTE_IW;
		iommu_l3[g] = ((u64)iommu_l2[g] & ~0xFFFUL) | IOPTE_PR | 2UL << 9 | IOPTE_IR | IOPTE_IW;
	}
}

#define IOMMU(r) (*(volatile u64 *)(iommu_base + (r)))

static void iommu_cmd(u32 d0, u32 d1, u32 d2, u32 d3)
{
	volatile u32 *c = (volatile u32 *)((u8 *)iommu_cmdbuf + iommu_tail);
	c[0] = d0;
	c[1] = d1;
	c[2] = d2;
	c[3] = d3;
	iommu_tail = (iommu_tail + 16) & 0xFFF;
	IOMMU(0x2008) = iommu_tail;
}

static int wait_bits(volatile u32 *r, u32 mask, u32 want, u64 us)
{
	u64 t0 = rdtsc(), lim = tsc_hz / 1000000 * us;
	while ((*r & mask) != want) {
		if (rdtsc() - t0 > lim)
			return 0;
		__asm__ volatile("pause");
	}
	return 1;
}

/* devids base..base+7: bit i of blocked blocks base+i; xa, xb (0: none) go
 * through the coherent identity table; everything else passes */
static int iommu_own_table(u32 base, u32 blocked, u32 xa, u32 xb)
{
	u64 ctl = IOMMU(0x18);
	IOMMU(0x18) = ctl & ~(u64)(1 | 4 | 8 | 0x10 | 0x1000 | 0xE000);       /* off: IOMMU, event log, command buffer, PPR */
	for (int i = 0; i < 1024; i++)
		iommu_dt[i] = 0;                /* V = 0, IV = 0: DMA and interrupts untranslated */
	for (u32 i = 0; i < 8; i++)
		if (blocked & 1u << i) {
			u64 *e = iommu_dt + (base + i) * 4;
			e[0] = 3;               /* V, TV, mode 0 with IR = IW = 0: no DMA */
			e[1] = 0xFFFE;          /* a domain Linux never used; SysMgt 0: blocked */
			e[2] = 1;               /* IV, IntCtl 0: interrupts aborted, no NMI/INIT/LINT pass */
			e[3] = 0;
		}
	iommu_identity_fc();
	u32 xd[2] = { xa, xb };
	for (int k = 0; k < 2; k++)
		if (xd[k]) {
			u64 *e = iommu_dt + xd[k] * 4;
			/* V, TV, mode 3, root table, IR, IW; IV = 0: interrupts pass as before */
			e[0] = 1 | 2 | 3UL << 9 | ((u64)iommu_l3 & 0x000FFFFFFFFFF000UL) | IOPTE_IR | IOPTE_IW;
			e[1] = 0xFFFD;          /* its own domain */
			e[2] = 0;
			e[3] = 0;
		}                /* 2 pages */
	/*
	 * v31: the device table base. Up to v30 it was never written, so the
	 * IOMMU kept reading Linux's table in RAM: our entries never counted,
	 * Windows could reuse those pages, and v28's RAM fill wiped them
	 * (v30 on the PS4: HDD IDENTIFY -> Host Bus Fatal, no disk in UEFI).
	 */
	IOMMU(0x00) = ((u64)iommu_dt & 0x000FFFFFFFFFF000UL) | (sizeof iommu_dt / 4096 - 1);
	IOMMU(0x08) = (u64)iommu_cmdbuf | 8UL << 56;    /* 2^8 entries */
	IOMMU(0x2000) = 0;
	IOMMU(0x2008) = 0;
	iommu_tail = 0;
	IOMMU(0x18) = (ctl & ~(u64)(4 | 8 | 0x10 | 0xE000)) | 1 | 0x1000;
	for (u32 i = 0; i < 8; i++) {
		iommu_cmd(base + i, 2u << 28, 0, 0);    /* INVALIDATE_DEVTAB_ENTRY */
		iommu_cmd(base + i, 5u << 28, 0, 0);    /* INVALIDATE_INTERRUPT_TABLE */
	}
	for (int k = 0; k < 2; k++)
		if (xd[k] && (xd[k] < base || xd[k] >= base + 8))
			iommu_cmd(xd[k], 2u << 28, 0, 0);
	/* INVALIDATE_IOMMU_PAGES, domain 0xFFFD, all pages (S=1, address all ones) */
	iommu_cmd(0, 3u << 28 | 0xFFFD, 0xFFFFF000u | 3, 0x7FFFFFFFu);    /* S, PDE */
	iommu_done = 0;
	u64 a = (u64)&iommu_done;
	iommu_cmd((u32)a | 1, (u32)(a >> 32) | 1u << 28, 0x600DD00E, 0);       /* COMPLETION_WAIT, store */
	u64 t0 = rdtsc();
	while (iommu_done != 0x600DD00E)
		if (rdtsc() - t0 > tsc_hz / 100)
			return 0;
	return 1;
}

static u64 bar_of(u32 dev, u32 fn, int i)
{
	u32 lo = pci_rd32(dev, fn, 0x10 + 4 * i);
	if (lo & 1)
		return 0;
	u64 a = lo & ~0xFUL;
	if ((lo & 6) == 4)
		a |= (u64)pci_rd32(dev, fn, 0x14 + 4 * i) << 32;
	return a;
}

/* stop an xHCI Linux left running: Run/Stop and interrupts off, wait for HCHalted */
static int xhci_halt(u64 bar)
{
	if (!bar)
		return 0;
	volatile u32 *cmd = (volatile u32 *)(bar + *(volatile u8 *)bar), *sts = cmd + 1;
	if (*sts == 0xFFFFFFFF)
		return 0;
	*cmd &= ~5u;
	return wait_bits(sts, 1, 1, 20000);
}

/* stop the AHCI ports' DMA engines (command list, received FIS) */
static int ahci_stop(u64 bar)
{
	if (!bar)
		return 0;
	volatile u32 *ghc = (volatile u32 *)(bar + 4);
	u32 pi = *(volatile u32 *)(bar + 0xC);
	if (pi == 0xFFFFFFFF)
		return 0;
	*ghc &= ~2u;                            /* interrupts */
	int n = 0;
	for (int p = 0; p < 32; p++) {
		if (!(pi & 1u << p))
			continue;
		volatile u32 *c = (volatile u32 *)(bar + 0x118 + p * 0x80);
		*c &= ~1u;                      /* ST */
		wait_bits(c, 1u << 15, 0, 500000);
		*c &= ~0x10u;                   /* FRE */
		if (wait_bits(c, 1u << 14, 0, 500000))
			n++;
	}
	return n;
}

static int bits(u32 v) { int n = 0; for (; v; v &= v - 1) n++; return n; }

/* xHCI at bar: bit n = port n+1 has a device (CCS) */
static u32 xhci_connected(u64 bar)
{
	if (!bar || *(volatile u32 *)bar == 0xFFFFFFFF)
		return 0;
	u32 n = (*(volatile u32 *)(bar + 4) >> 24) & 0xFF, m = 0;
	volatile u32 *ps = (volatile u32 *)(bar + *(volatile u8 *)bar + 0x400);
	for (u32 i = 0; i < n && i < 16; i++)
		if (ps[i * 4] & 1)
			m |= 1u << i;
	return m;
}

/* before UEFI: find the parts, glue MSIs masked, DMA stopped, our IOMMU table */
static void sb_prepare(void)
{
	if (flags & F_BENCH_USB) {
		usb_dev = 5;                    /* -device qemu-xhci,addr=5,msix=off */
		usb_fn = 0;
		if ((flags & F_BENCH_IOMMU) && iommu_base) {
			if (iommu_own_table(0x30, 1, 0, 0))     /* -device e1000,addr=6 blocked; the rest untranslated, as on the PS4 */
				usb_flags |= 2;
			sb_quiet |= (u32)IOMMU(0x18) & 0xFFFF;
		}
	} else {
		u32 glue_id = pci_rd32(0x14, 4, 0), usb_id = pci_rd32(0x14, 7, 0);
		sb_ids = usb_id >> 16 | (glue_id & 0xFFFF0000u);
		if (glue_id == 0x90DB104D && usb_id == 0x90DE104D)
			baikal = 1;     /* same xHCI layout as Belize (BAR0/4 USB, BAR2 the HDD's AHCI) */
		else if (glue_id != 0x90CC104D && glue_id != 0x90A1104D)
			return;                 /* not an Aeolia/Belize/Baikal PS4 */
		if (usb_id == 0x90CF104D || usb_id == 0x90A4104D || baikal) {
			usb_dev = 0x14;
			usb_fn = 7;
		}
		if (!(flags & F_KEEP_SB)) {
			if (!baikal) {
				u32 lo = pci_rd32(0x14, 4, 0x20), hi = pci_rd32(0x14, 4, 0x24);
				glue = (u64)hi << 32 | (lo & ~0xFu);
			}
			if (glue || baikal) {
				if (glue)
					usb_flags |= 1;
				sb_hide = 1;
				if (glue && ((flags & (F_SD_PROBE | F_SD_WIN)) || wf_cfg) && (pci_rd32(0x14, 3, 0) & 0xFFFF) == 0x104D) {      /* the SD host: the WiFi chip */
					u32 b = pci_rd32(0x14, 3, 0x10);       /* 64-bit memory BAR on the PS4 */
					u32 bh = (b & 6) == 4 ? pci_rd32(0x14, 3, 0x14) : 0;
					if (!(b & 1) && !bh && (b & ~0xFFFu) && (b & ~0xFFFu) < 0xFC000000u) {
						sd_bar = b & ~0xFFFu;
						sd_on = !!(flags & F_SD_WIN);
						outl(0xCF8, 0x80000000u | 0x14 << 11 | 3 << 8 | 4);
						outw(0xCFC, (u16)((inw(0xCFC) & 0x0400) | 6));      /* memory, bus master */
						if (flags & (F_SD_PROBE | F_SD_WIN))
							sd_probe();
						else
							e1k_start();
					}
				}
				for (u32 d = 0; d < 32; d++)
					for (u32 f = 0; f < 8; f++)
						if (!(flags & F_SB_SHOW) && d != 0x14 && (pci_rd32(d, f, 0) & 0xFFFF) == 0x104D) {
							sb_alias[d] |= 1u << f;
							sb_aliases++;
						}
				for (u32 i = 0; glue && i < 8; i++) {
					GLUE_MSI(0x4C + (i << 2)) = 0;
					GLUE_MSI(0xAC + (i << 2)) = 0;
					GLUE_MSI(0x8C + (i << 2)) = 0;
				}
				for (u32 i = 0; glue && i < 0xFC; i += 4)
					GLUE_MSI(0x100 + i) = 0;
			}
			for (u32 f = 0; f < 9; f++)
				for (u32 i = 0; i < 6; i++)
					boot_bars[f][i] = f < 8 ? pci_rd32(0x14, f, 0x10 + 4 * i) : pci_rd32(1, 0, 0x10 + 4 * i);
			if (usb_dev >= 0) {
				int aeolia = usb_id == 0x90A4104D;      /* Aeolia (90a4): BAR2 is controller 1; Belize (90cf): the HDD's AHCI */
				u32 c[3] = { xhci_connected(bar_of(0x14, 7, 0)), aeolia ? xhci_connected(bar_of(0x14, 7, 2)) : 0,
					     xhci_connected(bar_of(0x14, 7, 4)) };
				usb_boot_ports = (c[0] & 0x3FF) | (c[1] & 0x3FF) << 10 | (c[2] & 0x3FF) << 20 | (u32)aeolia << 31;
				for (u32 i = 1; i < 3; i++)
					if (bits(c[i]) > bits(c[usb_ctl]))
						usb_ctl = i;    /* the keyboard and mouse are there */
				sb_quiet |= xhci_halt(bar_of(0x14, 7, 0)) << 24;        /* controller 0 */
				sb_quiet |= xhci_halt(bar_of(0x14, 7, 4)) << 25;        /* controller 2 */
				if (aeolia)
					sb_quiet |= xhci_halt(bar_of(0x14, 7, 2)) << 26;        /* controller 1 */
				else
					sb_quiet |= (ahci_stop(bar_of(0x14, 7, 2)) & 3) << 26;  /* the AHCI */
			}
			if (iommu_base && iommu_own_table(0xA0, 0xFF & ~(1u << 3 | 1u << 4 | 1u << 7), 0, 0))     /* 14.3, 14.4, 14.7: V = 0 */
				usb_flags |= 2;
			if (iommu_base)
				sb_quiet |= (u32)IOMMU(0x18) & 0xFFFF;
		}
	}
	if (usb_dev < 0)
		return;
	usb_flags |= 8;
	/* its MSI capability */
	u32 c = pci_rd32(usb_dev, usb_fn, 0x34) & 0xFC;
	if (flags & F_DEBUGCON) {
		dputs("hv: usb id ");
		dhex(pci_rd32(usb_dev, usb_fn, 0));
		dputs(" class ");
		dhex(pci_rd32(usb_dev, usb_fn, 8));
		dputs(" cap ");
		dhex(c);
		dputs("\n");
	}
	for (int n = 0; c && n < 16; n++) {
		u32 h = pci_rd32(usb_dev, usb_fn, c);
		if (flags & F_DEBUGCON) {
			dputs("hv: usb cap ");
			dhex(c);
			dputs(" = ");
			dhex(h);
			dputs("\n");
		}
		if ((h & 0xFF) == 5 && !msi_cap)
			msi_cap = c;
		if ((h & 0xFF) == 0x10 && !pcie_cap)
			pcie_cap = c;
		if ((h & 0xFF) == 1 && !pm_cap)
			pm_cap = c;
		c = (h >> 8) & 0xFC;
	}
}

/* hide the function's MMCONFIG page from the guest (after the host tables) */
static void usb_hide(void)
{
	if (usb_dev < 0 || !mcfg_base)
		return;
	cfg_page = (u64)cfg_ptr(0);
	u64 gb = cfg_page >> 30, base2m = cfg_page & ~0x1FFFFFUL;
	u64 *pd;
	if (gb == 3) {
		pd = npt_pd;
	} else {
		for (u64 i = 0; i < 512; i++)
			npt_pd_cfg[i] = ((gb << 30) + (i << 21)) | 0x87;
		npt_pdpt[gb] = (u64)npt_pd_cfg | 7;
		pd = npt_pd_cfg;
	}
	for (u64 i = 0; i < 512; i++)
		npt_pt_cfg[i] = (base2m + (i << 12)) | 7;
	npt_pt_cfg[(cfg_page >> 12) & 511] = 0;
	for (u32 d = 0; d < 32; d++)            /* the parts Windows must not touch (bus 0) */
		for (u32 f = 0; f < 8; f++) {
			u64 pg = mcfg_base + ((u64)d << 15) + ((u64)f << 12);
			if (cfg_kind(d, f) && (pg & ~0x1FFFFFUL) == base2m)
				npt_pt_cfg[(pg >> 12) & 511] = 0;
		}
	pd[(cfg_page >> 21) & 511] = (u64)npt_pt_cfg | 7;
}

/*
 * The xHCI's BAR stays where Linux put it (the southbridge decodes it there);
 * the guest gets a BAR0 of its own and the nested tables send its pages to the
 * real ones, wherever Windows moves it. The first page is trapped: AC64 reads
 * 0, so the xHCI's rings stay below 4 GB (the southbridge's DMA is 31-bit).
 */
static u64 npt_pd_pool[2][512] __attribute__((aligned(4096)));
/* v72: two 2 MB slots, for a BAR0 of up to 4 MB (Baikal's xHCI BAR0 is 4 MB;
 * Aeolia and Belize use one slot) */
static u64 npt_pt_bar[2][512] __attribute__((aligned(4096)));
static u64 *bar_slot[2], bar_slot_old[2], xmap;
static int pd_pool_used;

static u64 *npt_pd_for(u64 g)
{
	u64 *pdpt = g >> 39 ? npt_pdpt_hi : npt_pdpt, gi = (g >> 30) & 511;
	if (pdpt[gi] & 0x80) {
		if (pd_pool_used == 2)
			return 0;
		u64 *pd = npt_pd_pool[pd_pool_used++], base = pdpt[gi] & ~0x3FFFFFFFUL;
		for (u64 i = 0; i < 512; i++)
			pd[i] = (base + (i << 21)) | 0x87;
		pdpt[gi] = (u64)pd | 7;
	}
	return (u64 *)(pdpt[gi] & ~0xFFFUL);
}

static void npt_bar_map(u64 g)
{
	for (int k = 0; k < 2; k++)
		if (bar_slot[k]) {      /* the old place: as it was */
			*bar_slot[k] = bar_slot_old[k];
			bar_slot[k] = 0;
		}
	xpage = xmap = 0;
	u32 slots = bar_size > (2UL << 20) ? 2 : 1;
	u64 *pd;
	if (g >= (1024UL << 30) || (g & (bar_size - 1)) || bar_size > (4UL << 20) || !(pd = npt_pd_for(g))) {
		usb_misc |= 1u << 15;   /* could not follow */
		return;
	}
	for (u32 k = 0; k < slots; k++) {       /* a 4 MB BAR is 4 MB aligned: both slots in this PD */
		u64 gk = g + ((u64)k << 21);
		u64 *pt = npt_pt_bar[k];
		bar_slot[k] = &pd[(gk >> 21) & 511];
		bar_slot_old[k] = *bar_slot[k];
		if (bar_slot_old[k] & 0x80)
			for (u64 i = 0; i < 512; i++)
				pt[i] = ((bar_slot_old[k] & ~0x1FFFFFUL) + (i << 12)) | 7;
		else
			for (u64 i = 0; i < 512; i++)
				pt[i] = ((u64 *)(bar_slot_old[k] & ~0xFFFUL))[i];
		u64 first = (gk >> 12) & 511, n = (bar_size >> 12) - ((u64)k << 9);
		if (n > 512 - first)
			n = 512 - first;
		for (u64 i = 0; i < n; i++)
			pt[first + i] = (xbar + ((u64)k << 21) + (i << 12)) | 7;
	}
	xmap = g;
	if (usb_misc & (1u << 14)) {    /* AC64 set (not on the PS4's, a bench one): its page trapped to clear it */
		npt_pt_bar[0][(g >> 12) & 511] = 0;
		xpage = g;
	}
	for (u32 k = 0; k < slots; k++)
		*bar_slot[k] = (u64)npt_pt_bar[k] | 7;
	va_retrap();
	e1k_retrap();
	__asm__ volatile("mfence" ::: "memory");
	npt_gen++;
	if (npt_gen < 20) { dputs("hv: npt bar map "); dhex(g); dputs("\n"); }
	V8(V_TLB_CTL) = 1;
	usb_misc |= 1u << 12;
}

/* the guest wrote its BAR0 or the command register: follow it while memory decode is on */
static void bar_update(void)
{
	u64 g = ((u64)(bar_fl & 4 ? bar_sh[1] : 0) << 32 | bar_sh[0]) & ~(u64)(bar_size - 1) & ~0xFUL;
	if (!(cfg_real_rd(4, 2) & 2) || !g || g == xmap)
		return;
	usb_moves++;
	npt_bar_map(g);
}

static void xhci_bar_setup(void)
{
	if (usb_dev < 0)
		return;
	u32 bo = 0x10 + 8 * usb_ctl;
	u32 lo = cfg_real_rd(bo, 4), hi = (lo & 4) ? cfg_real_rd(bo + 4, 4) : 0;
	xbar = ((u64)hi << 32 | lo) & ~0xFUL;
	if (!xbar || (lo & 1) || *(volatile u32 *)xbar == 0xFFFFFFFF) {
		xbar = 0;
		return;
	}
	u32 cmd = cfg_real_rd(4, 2);    /* its size: decode off, all ones, read back, as it was */
	cfg_real_wr(4, 2, cmd & ~2u);
	cfg_real_wr(bo, 4, 0xFFFFFFFF);
	bar_size = ~(cfg_real_rd(bo, 4) & ~0xFu) + 1;
	cfg_real_wr(bo, 4, lo);
	cfg_real_wr(4, 2, cmd);
	bar_fl = lo & 0xF;
	bar_sh[0] = lo;
	bar_sh[1] = hi;
	if (!(flags & F_BENCH_USB))     /* the bench's xHCI copies its registers with REP MOVS: no trap */
		usb_misc |= (*(volatile u32 *)(xbar + 0x10) & 1) << 14;
	npt_bar_map(xbar);
}

static void usb_dstat(void)
{
	if (!(flags & F_DEBUGCON) || usb_dev < 0)
		return;
	dputs("hv: usb cfg-npf ");
	dhex(cfg_npfs);
	dputs(" cfg-io ");
	dhex(cfg_ios);
	dputs(" msi-sets ");
	dhex(msi_sets);
	dputs(" msi-data ");
	dhex(msi_data);
	dputs(" msi-cap ");
	dhex(msi_cap);
	dputs(" kicks ");
	dhex(usb_kicks);
	dputs(" ipseen ");
	dhex(usb_ipseen);
	dputs(" irr ");
	dhex(ipi_irr);
	dputs(" inj ");
	dhex(ipi_inj);
	dputs(" force ");
	dhex(force_inj);
	dputs(" blk ");
	dhex(blk_last);
	dputs(" moves ");
	dhex(erdp_moves);
	dputs(" latmax ");
	dhex(lat_max);
	dputs(" vintr ");
	dhex(vintr_exits);
	dputs(" flags ");
	dhex(usb_flags);
	dputs(" page ");
	dhex(cfg_page);
	dputs(" quiet ");
	dhex(sb_quiet);
	dputs(" xbar ");
	dhex(xbar);
	dputs(" x-npf ");
	dhex(xhci_npfs);
	dputs(" misc ");
	dhex(usb_misc);
	dputs(" map ");
	dhex(xmap);
	dputs(" size ");
	dhex(bar_size);
	dputs(" moves ");
	dhex(usb_moves);
	dputs("\n");
}

/* ports 0xCF8-0xCFF: the USB function emulated, everything else passed on */
static int pci_io(u32 port, int in, int sz)
{
	if (port < 0xCF8 || port > 0xCFF)
		return 0;
	u64 rax = V64(S_RAX);
	if (port == 0xCF8 && sz == 4) {
		if (in)
			V64(S_RAX) = cf8;
		else
			cf8 = (u32)rax;
		return 1;
	}
	if (port < 0xCFC)
		return 1;               /* odd sizes at 0xCF8: ignored */
	u32 off = (cf8 & 0xFC) + (port - 0xCFC);
	u32 dv = (cf8 >> 11) & 0x1F, fn = (cf8 >> 8) & 7;
	int mine = (cf8 & 0x80000000u) && ((cf8 >> 16) & 0xFF) == 0 && cfg_kind(dv, fn);
	u32 mask = sz == 1 ? 0xFF : sz == 2 ? 0xFFFF : 0xFFFFFFFF;
	if (mine) {
		cfg_ios++;
		if (in)
			V64(S_RAX) = (rax & ~(u64)mask) | cfg_any_read(dv, fn, off, sz);
		else
			cfg_any_write(dv, fn, off, sz, (u32)rax & mask);
		return 1;
	}
	outl(0xCF8, cf8);
	if (in) {
		u32 v = sz == 1 ? inb(port) : sz == 2 ? inw(port) : inl(port);
		V64(S_RAX) = (rax & ~(u64)mask) | v;
	} else {
		if (sz == 1) outb(port, (u8)rax);
		else if (sz == 2) outw(port, (u16)rax);
		else outl(port, (u32)rax);
	}
	return 1;
}

/* ---- performance counter NMI: the periodic exit -------------------------- */

#define PMC_CTL 0xC0010003      /* counter 3 */
#define PMC_CTR 0xC0010007
static u64 pmc_period;
static int pause_filter;
static u32 last_code;

static void pmc_arm(void)
{
	if (flags & F_NO_PMC)
		return;
	msr_fault = 0;
	msr_probe = 1;                  /* a #GP here turns the timer off, not the PS4 */
	wrmsr(PMC_CTL, 0);
	wrmsr(PMC_CTR, (1UL << 48) - pmc_period);
	/* CPU clocks not halted, user + OS, APIC interrupt, enable */
	wrmsr(PMC_CTL, 0x76 | (1UL << 16) | (1UL << 17) | (1UL << 20) | (1UL << 22));
	msr_probe = 0;
	if (msr_fault) {
		flags |= F_NO_PMC;
		mark(4, 0x00FF2020);    /* red in slot 4: no counter timer */
		return;
	}
	lapic_wr(0x340, 0x400);         /* LVTPC: NMI */
}

/* counters as rows of bits under the marks (white = 1), for photos */
static void show_counters(void)
{
	mark_bits(0, (u32)st.ticks);
	mark_bits(1, (u32)st.injected);
	mark_bits(2, (u32)st.exits);
	mark_bits(3, (u32)st.nmis);
	mark_bits(4, rtc_a | (u32)rtc_b << 8 | ((u32)redir[8] & 0xFFFF) << 16);
	mark_bits(5, pending | (u32)(V64(S_RFLAGS) & 0x200) << 15 | (lapic_rd(0xA0) & 0xFF) << 24);
	mark_bits(6, (u32)V64(S_RIP));                                  /* where the guest was */
	mark_bits(7, (last_code & 0xFFFF) | (u32)((V64(S_RIP) >> 32) & 0xFFFF) << 16);
	mark_bits(8, (u32)(st.pauses & 0xFFFF) | (u32)(st.mwaits & 0xFF) << 16 | (u32)(st.pmc_stalls & 0xFF) << 24);
	mark_bits(9, lapic_rd(0x340));                                  /* the real LVTPC */
	{       /* rows 13-16: code bytes at RIP-8; 17-18: kernel return addresses on the stack; 19: southbridge */
		u8 c[16];
		u64 rip = V64(S_RIP), rsp = V64(S_RSP);
		int n = read_guest(rip - 8, c, 16);
		for (int i = 0; i < 4; i++)
			mark_bits(13 + i, n == 16 ? (u32)c[4 * i] | (u32)c[4 * i + 1] << 8 | (u32)c[4 * i + 2] << 16 | (u32)c[4 * i + 3] << 24 : 0);
		u32 ret[2] = { 0, 0 };
		int k = 0;
		for (int i = 0; i < 48 && k < 2; i++) {
			u64 v;
			if (read_guest(rsp + i * 8, (u8 *)&v, 8) != 8)
				break;
			if ((v >> 32) == (rip >> 32) && v != rip && (rip >> 63))
				ret[k++] = (u32)v;
		}
		mark_bits(17, ret[0]);
		mark_bits(18, ret[1]);
		mark_bits(19, sb_quiet);
	}
	if (msi_lo && xbar) {   /* rows 13-18 instead: the next event (TRB at ERDP) as the CPU sees it, then from RAM; the poll */
		volatile u32 *ir0 = (volatile u32 *)(xbar + (*(volatile u32 *)(xbar + 0x18) & ~0x1Fu) + 0x20);
		u64 erdp = ((u64)ir0[7] << 32 | ir0[6]) & ~0xFUL;
		mark_bits(13, usb_kicks);
		mark_bits(14, (ipi_irr & 0xFFFF) | ipi_inj << 16);
		mark_bits(15, erdp_moves);
		mark_bits(16, (lat_last > 0xFFFF ? 0xFFFF : lat_last) | (lat_max / 1000 > 0xFFFF ? 0xFFFF : lat_max / 1000) << 16);   /* us | ms */
		if (erdp > 16 && erdp < (1UL << 32)) {  /* the last event Windows read: completion code | type << 8 | endpoint << 16 | slot << 24 */
			volatile u32 *t = (volatile u32 *)(erdp - 16);
			mark_bits(17, (t[2] >> 24) | ((t[3] >> 10) & 0x3F) << 8 | ((t[3] >> 16) & 0x1F) << 16 | (t[3] >> 24) << 24);
		}
		mark_bits(18, blk_last | (force_inj & 0xFFF) << 4 | (vintr_exits >> 8 & 0xFFFF) << 16);   /* why blocked | forced << 4 | VINTR exits / 256 << 16 */
	}
	if (xbar) {     /* rows 20-26: the xHCI Windows drives (its real registers) */
		volatile u32 *op = (volatile u32 *)(xbar + *(volatile u8 *)xbar);
		volatile u32 *ir0 = (volatile u32 *)(xbar + (*(volatile u32 *)(xbar + 0x18) & ~0x1Fu) + 0x20);
		u32 n = (*(volatile u32 *)(xbar + 4) >> 24) & 0xFF, pm = 0;
		for (u32 i = 0; i < n && i < 8; i++) {
			u32 ps = op[0x100 + i * 4];
			pm |= ((ps & 1) | (ps & 2) | (ps >> 9 & 1) << 2 | (((ps >> 10) & 0xF) != 0) << 3) << (i * 4);
		}
		mark_bits(20, (op[0] & 0xFFFF) | op[1] << 16);
		mark_bits(21, pm);
		mark_bits(23, (u32)xmap);
		mark_bits(24, (usb_moves & 0xFF) | usb_ctl << 8 | usb_misc | (cfg_real_rd(4, 2) & 6) << 9 | (xhci_npfs & 0xFFFF) << 16);
		mark_bits(25, op[12]);
		mark_bits(26, (ir0[0] & 3) | (ir0[6] & ~0xFu) | (ir0[6] & 8) >> 1);
	}
	mark_bits(22, usb_boot_ports);
	if (usb_flags & 1) {    /* row 27: which of 00:14.0-7 (bits 0-7) and the GPU (bit 8) Windows gave new BARs; 28: the glue now */
		u32 m = 0;
		for (u32 f = 0; f < 9; f++)
			for (u32 i = 0; i < 6; i++)
				if ((f < 8 ? pci_rd32(0x14, f, 0x10 + 4 * i) : pci_rd32(1, 0, 0x10 + 4 * i)) != boot_bars[f][i])
					m |= 1u << f;
		mark_bits(27, m | (glue_moves & 0xFF) << 16);
		mark_bits(28, (u32)bar_of(0x14, 4, 4));
		mark_bits(29, (pci_rd32(0x14, 4, 4) & 0xFFFF) | pci_rd32(0, 2, 4) << 16);    /* glue and IOMMU: command */
	}
	if (vd_state)
		vd_show();
	mark_bits(46, (u32)(rw_pages[0] > 0xFFFF ? 0xFFFF : rw_pages[0]) | (u32)(rw_pages[1] > 0xFFFF ? 0xFFFF : rw_pages[1]) << 16);
	mark_bits(48, (u32)linux_a7);           /* Linux's 14.7 entry: V, TV, mode, root */
	mark_bits(49, (u32)linux_a4i);          /* Linux's 14.4 interrupt word: IV, table length */
	mark_bits(50, iommu_base ? (u32)*(volatile u64 *)iommu_base : 0);      /* device table base now (ours | 1) */
	mark_bits(51, sb_aliases | (u32)sb_alias[3] << 16 | (u32)sb_alias[1] << 24);   /* southbridge aliases hidden */
	mark_bits(52, ncpu | smp_failed << 4 | (smp_inits & 0xFF) << 8 | (smp_sipis & 0xFF) << 16 | (smp_reinits & 0xFF) << 24);
	{
		u32 run = 0;
		for (u32 i = 0; i < ncpu; i++)
			run |= (PC(i)->state & 3) << (i * 2);
		mark_bits(53, run | (smp_ap_nmis & 0xFF) << 16 | (smp_ipis & 0xFF) << 24);
		/* AP start: trampoline page | first failed AP's progress (0x80 | 0 none, 1 real, 2 32-bit, 3 long) << 8
		   | ICR never accepted << 16 | pages that did not hold a write << 24 */
		mark_bits(54, (u32)(tramp_pa >> 12) | (smp_prog & 0xFF) << 8 | (smp_bc_count & 0xFF) << 16 | (smp_bc_id & 0xFF) << 24);
		mark_bits(59, sb_ids);    /* southbridge: 14.7 ID (90a4 Aeolia, 90cf Belize, 90de Baikal) | 14.4 ID << 16 */
		mark_bits(58, PC(0)->apic_id | (u32)apic_ids[0] << 8 | (u32)apic_ids[1] << 16 | (u32)apic_ids[2] << 24);   /* our APIC ID, the MADT's first three */
		if (wf_cfg)
			mark_bits(55, (e1k_mmios & 0xFFFF) | (e1k_last_off >> 2 & 0xFFFF) << 16);   /* e1000 register accesses | last register / 4 */
		else
		mark_bits(55, (u32)sd_on | (sd_msi_sets & 0xF) << 4 | (sd_kicks & 0xFFFF) << 8 | (sd_moves & 0xFF) << 24);   /* SD host */
		if (wf_cfg) {
			mark_bits(56, (u32)wf_state | (wf_errs & 0xFF) << 8 | (wf_state == WS_FAIL ? (wf_fail_pt & 0xF) << 28 | (wf_fail_st >> 16 & 0xFFF) << 16 : (u32)wf_last_result << 16) | (wf_sd_errs & 0xF) << 4);
			mark_bits(57, wf_state == WS_FAIL ? wf_dbg : wf_state < WS_UP ? (wf_last_cmd & 0xFFF) | (wf_fail_pt & 0xF) << 12 | (wf_fail_st >> 16 & 0xFFFF) << 16 : (wf_rx_frames & 0xFFFF) | wf_tx_frames << 16);
		} else {
		mark_bits(56, sdp_stage | (sdp_errs & 0xF) << 4 | (sdp_lasterr & 0xFF) << 8 | (sdp_fw & 0xFFFF) << 16);   /* WiFi chip probe */
		mark_bits(57, sdp_id);
		}
	}
	mark_bits(47, (u32)(rw_first[0][0] >> 12));
	mark_bits(45, (u32)(hp_count > 0xFFFF ? 0xFFFF : hp_count) | (u32)((pf_count >> 8) & 0xFFFF) << 16);
	hp_show();
	mark_bits(44, lapic_ppr0 | (lapic_drained & 0xFF) << 8 | (lapic_stuck_eois & 0xFF) << 16 | (off_why & 0xFF) << 24);
	mark_bits(12, (cfg_npfs & 0xFF) | (cfg_ios & 0xFF) << 8 | (msi_data & 0xFF) << 16 | (usb_flags & 0xF) << 24 | (msi_sets & 0xF) << 28);
	if (!(flags & F_NO_PMC)) {
		u64 ctl = rdmsr(PMC_CTL), ctr = rdmsr(PMC_CTR);
		mark_bits(10, (u32)ctl);
		mark_bits(11, (u32)ctr);
		(void)ctr;
	}
}

static void pmc_check(void)
{
	if (flags & F_NO_PMC)
		return;
	if (lapic_rd(0x340) != 0x400) { /* the guest took LVTPC: take it back */
		st.lvtpc_fixes++;
		pmc_arm();
		return;
	}
	/*
	 * The counter ran past its overflow (or stopped) with no NMI: start it
	 * again. Overflow wraps it to small values; armed it sits near 2^48.
	 */
	u64 ctr = rdmsr(PMC_CTR) & ((1UL << 48) - 1);
	if (ctr < (1UL << 47) || !(rdmsr(PMC_CTL) & (1UL << 22))) {
		st.pmc_stalls++;
		pmc_arm();
	}
}

/* ---- exits --------------------------------------------------------------- */

static void io(void)
{
	u64 info = V64(V_EXITINFO1);
	u32 port = (u32)(info >> 16);
	int in = info & 1, sz = (info & 0x40) ? 4 : (info & 0x20) ? 2 : 1;
	st.ios++;
	skip(V64(V_EXITINFO2));
	if (info & 4)                   /* string I/O: ignore */
		return;
	if (!in && port == 0xCF9 && sz == 1 && (V64(S_RAX) & 4))
		power_off_screen(1);                    /* reset control: restart */
	if (pci_io(port, in, sz))
		return;
	{
		u64 ev = V64(S_RAX) & (sz == 1 ? 0xFF : sz == 2 ? 0xFFFF : 0xFFFFFFFFUL);
		if (e1k_io(port, in, sz, &ev)) {
			if (in) {
				u64 rax = V64(S_RAX);
				V64(S_RAX) = sz == 1 ? (rax & ~0xFFUL) | (ev & 0xFF) : sz == 2 ? (rax & ~0xFFFFUL) | (ev & 0xFFFF) : (ev & 0xFFFFFFFFUL);
			}
			return;
		}
	}
	if (in) {
		u64 v;
		if (port == 0x71) {
			v = cmos_read(cmos_idx);
			mark(1, (st.ios & 1) ? 0x00F0F0F0 : 0x00707070);
		} else if (port == 0x70) {
			v = cmos_idx;
		} else if (port == C2_PORT) {
			v = 0;
		} else if (port < PM_PORT || port >= PM_PORT + 4) {
			v = acpi_read(port, sz);
		} else {
			v = muldiv(rdtsc(), PM_HZ, tsc_hz) & 0xFFFFFF;
			v >>= (port - PM_PORT) * 8;
			if ((st.ios & 1023) == 0)
				mark(0, (st.ios & 1024) ? 0x0020E0E0 : 0x0020E020);
		}
		u64 rax = V64(S_RAX);
		if (sz == 1)
			rax = (rax & ~0xFFUL) | (v & 0xFF);
		else if (sz == 2)
			rax = (rax & ~0xFFFFUL) | (v & 0xFFFF);
		else
			rax = v & 0xFFFFFFFFUL;
		V64(S_RAX) = rax;
	} else {
		u8 v = (u8)V64(S_RAX);
		if (port == 0x70)
			cmos_idx = v & 0x7F;
		else if (port == 0x71)
			cmos_write(cmos_idx, v);
		else if (port >= PM1_EVT && port < PM1_EVT + sizeof acpi_regs && (port < PM_PORT || port >= PM_PORT + 4))
			acpi_write(port, sz, V64(S_RAX));
	}
}

static int msr_in_map(u32 m)
{
	return m < 0x2000 || (m >= 0xC0000000 && m < 0xC0002000) || (m >= 0xC0010000 && m < 0xC0012000);
}

static void msr(void)
{
	u32 m = (u32)G->rcx;
	int wr = V64(V_EXITINFO1) & 1;
	st.msrs++;
	if (wr) {
		u64 v = (V64(S_RAX) & 0xFFFFFFFFUL) | (G->rdx << 32);
		if (m == 0xC0000080) {
			V64(S_EFER) = v | 0x1000;      /* keep SVME: VMRUN needs it */
		} else if (m == 0x1B) {
			u64 cur = rdmsr(0x1B);          /* the APIC stays on, at its address */
			if ((v ^ cur) & ~0x100UL)
				st.apicbase_fixes++;
			wrmsr(0x1B, cur);
		} else if (!(flags & F_NO_PMC) && (m == PMC_CTL || m == PMC_CTR || m == 0xC0010206 || m == 0xC0010207)) {
			/* our counter: ignore */
		} else {
			msr_fault = 0;
			msr_probe = 1;
			wrmsr(m, v);
			msr_probe = 0;
			if (msr_fault) {
				st.gp_injected++;
				inject_exc(13, 1, 0);
				return;
			}
		}
	} else {
		u64 v;
		if (m >= 0x40000000 && m < 0x40010000) {
			v = 0, msr_fault = 1;  /* no hypervisor interface */
		} else {
			msr_fault = 0;
			msr_probe = 1;
			v = rdmsr(m);
			msr_probe = 0;
		}
		if (msr_fault) {
			st.gp_injected++;
			inject_exc(13, 1, 0);
			return;
		}
		V64(S_RAX) = v & 0xFFFFFFFFUL;
		G->rdx = v >> 32;
	}
	(void)msr_in_map;
	skip(V64(S_RIP) + 2);
}

static int lapic_irr_pending(void)
{
	for (u32 o = 0x200; o < 0x280; o += 0x10)
		if (lapic_rd(o))
			return 1;
	return 0;
}

/*
 * HLT and MWAIT: wait here until an interrupt is due (ours or a real one),
 * 1 ms at most. A halted CPU does not count clocks, so the guest must never
 * really halt: our performance counter NMI would stop with it.
 */
/*
 * Linux's crash path can leave the local APIC with a vector in service or a
 * raised TPR (PS4 v25: UEFI froze at its boot wait with PPR 0xF0, timer
 * blocked). Clear both before UEFI starts.
 */

static void lapic_clean(void)
{
	u32 svr = lapic_rd(0xF0);
	lapic_ppr0 = lapic_rd(0xA0) & 0xFF;
	lapic_wr(0xF0, svr | 0x100);
	lapic_wr(0x80, 0);
	for (int n = 0; n < 64; n++) {
		u32 any = 0;
		for (u32 o = 0x100; o < 0x180; o += 0x10)
			any |= lapic_rd(o);
		if (!any)
			break;
		lapic_wr(0xB0, 0);
		lapic_drained++;
	}
	lapic_wr(0xF0, svr);
}

/* halted with interrupts on, a request waiting, and a vector in service above
 * TPR for 2 s: nothing will ever end it (a lost EOI), so end it here */
static u64 stuck_t0;
static void lapic_stuck_check(void)
{
	u32 ppr = lapic_rd(0xA0) & 0xF0, tpr = lapic_rd(0x80) & 0xF0;
	if (!(V64(S_RFLAGS) & 0x200) || ppr <= tpr || !lapic_irr_pending()) {
		stuck_t0 = 0;
		return;
	}
	u64 now = rdtsc();
	if (!stuck_t0) {
		stuck_t0 = now;
		return;
	}
	if (now - stuck_t0 > 2 * tsc_hz) {
		lapic_wr(0xB0, 0);
		lapic_stuck_eois++;
		stuck_t0 = 0;
	}
}

static void hv_lock_stuck(u32 line)
{
	dputs("hv: lock stuck, held by ");
	dhex(hv_lock_who);
	dputs(" wanted at line ");
	dhex(line);
	dputs("\n");
	flags &= ~F_NO_DRAW;    /* v65: see stop() */
	mark_bits(3, hv_lock_who);
	/* v66: what the owner was doing: its exit code, info 1, info 2 (low, high),
	   then the drive: slowest command in ms | retries << 16, errors, commands */
	mark_bits(4, (u32)lk_code);
	mark_bits(5, (u32)lk_i1);
	mark_bits(6, (u32)lk_i2);
	mark_bits(7, (u32)(lk_i2 >> 32));
	mark_bits(8, (hd_slow_ms & 0xFFFF) | hd_retried << 16);
	mark_bits(9, vd_errs);
	mark_bits(10, vd_cmds);
	mark_bits(11, (hm_reads & 0xFFF) | (hm_fixes & 0xFF) << 12 | (hm_errs & 0xF) << 20 | (u32)(hm_link & 0xF) << 24 | (u32)(hm_st & 0xF) << 28);   /* v69: HDMI keepalive */
	stop(0x00FF00FF, 0x10C0000 | line);
}

static void idle_wait(int len)
{
	lapic_stuck_check();
	skip(V64(S_RIP) + len);
	u64 t0 = rdtsc(), lim = tsc_hz / 1000;
	for (;;) {
		hv_lock();
		rtc_poll();
		u32 pd = pending;
		hv_unlock();
		if (pd)
			break;
		if (lapic_irr_pending())
			break;
		if (rdtsc() - t0 > lim)
			break;
		__asm__ volatile("pause");
	}
}

/*
 * The xHCI's interrupt, when its MSI does not arrive (PS4 run with build v16:
 * IMAN.IP and USBSTS.EINT stayed set at the Setup screen, so Windows never
 * took one). Windows runs on this one CPU: when IP stays set for 0.5 ms while
 * the CPU could take the vector, send it here as a self-IPI. The real local
 * APIC holds it, so Windows' EOI matches. A working MSI clears IP well before.
 */
static u64 ip_t0, kick_t0, erdp_last;
static u32 usb_offkicks;          /* polls skipped: controller off in Windows' view */
static void usb_poll(void)
{
	if (!xbar || !msi_lo || !(usb_misc & (1u << 12)))
		return;
	static u64 last;
	u64 now = rdtsc();
	if (now - last < tsc_hz / 5000)         /* 5000 times a second at most */
		return;
	last = now;
	/* Windows switched the controller off (D1-D3; it stays in D0 for the drive)
	   or took its MSI back (shutdown): its interrupt is gone, no kicks into it */
	if (pm_shadow || (msi_cap && !(NOMSI ? msi_en_sh : cfg_real_rd(msi_cap + 2, 2) & 1))) {
		ip_t0 = 0;
		usb_offkicks++;
		return;
	}
	volatile u32 *op = (volatile u32 *)(xbar + *(volatile u8 *)xbar);
	volatile u32 *ir0 = (volatile u32 *)(xbar + (*(volatile u32 *)(xbar + 0x18) & ~0x1Fu) + 0x20);
	u32 iman = ir0[0], cmd = op[0];
	u64 erdp = ir0[6];
	if (erdp != erdp_last) {        /* Windows moved its dequeue pointer: it read events */
		erdp_last = erdp;
		erdp_moves++;
		if (kick_t0) {
			u32 us = (u32)((now - kick_t0) / (tsc_hz / 1000000));
			lat_last = us;
			if (us > lat_max)
				lat_max = us;
			kick_t0 = 0;
		}
	}
	if (iman == 0xFFFFFFFFu || (iman & 3) != 3 || (cmd & 5) != 5) {
		ip_t0 = 0;
		return;
	}
	if (!ip_t0) {
		ip_t0 = now;
		usb_ipseen++;
		return;
	}
	if (now - ip_t0 < tsc_hz / 2000)
		return;
	u32 v = msi_data & 0xFF, bit = 1u << (v & 31);
	if (v < 0x10 || ((msi_data >> 8) & 6))  /* fixed or lowest priority (Windows: 0x4990): one CPU either way */
		return;
	if (ncpu > 1 && !dest_is_self((msi_lo >> 2) & 1, (msi_lo >> 12) & 0xFF)) {     /* another CPU's */
		ir0[0] = (iman & 2) | 1;
		send_vec(v, (msi_data >> 8) & 7, (msi_lo >> 2) & 1, (msi_lo >> 12) & 0xFF);
		if (!kick_t0)
			kick_t0 = now;
		usb_kicks++;
		ip_t0 = now;
		return;
	}
	u32 why = 0;
	if ((lapic_rd(0x80) & 0xF0) >= (v & 0xF0))
		why = 2;                        /* TPR: Windows at a high IRQL */
	else if (lapic_rd(0x100 + (v >> 5) * 0x10) & bit)
		why = 4;                        /* in service */
	else if (lapic_rd(0x200 + (v >> 5) * 0x10) & bit)
		why = 3;                        /* requested, not taken */
	else if ((lapic_rd(0xA0) & 0xF0) >= (v & 0xF0))
		why = 5;                        /* PPR: something else in service */
	if (why) {
		blk_last = why;
		blk_polls++;
		/* an event waiting 50 ms although Windows could run the vector (TPR below it):
		 * a real one stuck in the local APIC. Inject it as the RTC ticks are; its EOI clears the stuck one. */
		if (why >= 3 && now - ip_t0 > tsc_hz / 20 && (V64(S_RFLAGS) & 0x200) && !(V64(V_SHADOW) & 1) && !(V32(V_EVENTINJ) & 0x80000000u)) {
			ir0[0] = (iman & 2) | 1;
			V64(V_EVENTINJ) = (u64)v | (1UL << 31);
			force_inj++;
			usb_kicks++;
			ip_t0 = now;
			if (!kick_t0)
				kick_t0 = now;
		}
		return;
	}
	ir0[0] = (iman & 2) | 1;                /* IP cleared, as a sent MSI does (xHCI 4.17.5) */
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0x44000 | v);           /* self, fixed, edge, assert */
	for (int i = 0; i < 100 && !(lapic_rd(0x200 + (v >> 5) * 0x10) & bit); i++)
		__asm__ volatile("pause");
	if (lapic_rd(0x200 + (v >> 5) * 0x10) & bit)
		ipi_irr++;
	else if (!(V32(V_EVENTINJ) & 0x80000000u)) {   /* the IPI did not latch: inject it, as the RTC ticks are */
		V64(V_EVENTINJ) = (u64)v | (1UL << 31);
		ipi_inj++;
	}
	if (!kick_t0)
		kick_t0 = now;
	usb_kicks++;
	ip_t0 = now;
}

/* returns 1 when an NMI is to be drained (stgi) */
static int ap_exit(struct pcpu *c);
int hv_exit(struct gregs *g)
{
	struct pcpu *c = C;
	c->g = g;
	c->exits++;
	{       /* the guest must never run our own code */
		u64 r = V64(S_RIP);
		extern u8 stub_end[];
		static u32 last_code_seen[MAX_CPUS];
		extern u8 hv_resume[];
		if (r >= (u64)start && r < (u64)stub_end && !(r >= (u64)hv_resume && r < (u64)hv_resume + 16)) {
			dputs("hv: guest in hv code, cpu ");
			dhex(c->index);
			dputs(" exit ");
			dhex(V64(V_EXITCODE));
			dputs(" prev ");
			dhex(last_code_seen[c->index]);
			dputs(" info1 ");
			dhex(V64(V_EXITINFO1));
			dputs(" info2 ");
			dhex(V64(V_EXITINFO2));
			dputs(" eii ");
			dhex(V64(V_EXITINTINFO));
			dputs(" rsp ");
			dhex(V64(S_RSP));
			dputs(" exits ");
			dhex(c->exits);
			dputs(" lock ");
			dhex(hv_lock_who);
			dputs(" hsave rip ");
			dhex(*(u64 *)(cur_blk() + 0x1000 + 0x578));
			dputs(" rsp ");
			dhex(*(u64 *)(cur_blk() + 0x1000 + 0x5D8));
			dputs(" hsave msr ");
			dhex(rdmsr(0xC0010117));
			dputs("\n");
			stop(0x00FF00FF, 0xBAD0000 | c->index);
		}
		last_code_seen[c->index] = (u32)V64(V_EXITCODE);
	}
	if (c->index)
		return ap_exit(c);
	u64 code = V64(V_EXITCODE);
	int nmi = 0;
	u64 eii = V64(V_EXITINTINFO);
	V8(V_TLB_CTL) = 0;
	if (C->npt_seen != npt_gen) {
		C->npt_seen = npt_gen;
		V8(V_TLB_CTL) = 1;
	}
	V64(V_EVENTINJ) = (eii & 0x80000000UL) ? eii : 0;   /* an interrupted event goes in again */
	if (deferred_ev && !(eii & 0x80000000UL) && code != 0x4E && ((deferred_ev >> 8 & 7) != 0 || ((V64(S_RFLAGS) & 0x200) && !(V64(V_SHADOW) & 1)))) {
		V64(V_EVENTINJ) = deferred_ev;
		deferred_ev = 0;
	}
	st.exits++;
	/* the shared devices under the lock; the local APIC, waits and NMIs are this CPU's own */
	int locked = !((code == 0x400 && (V64(V_EXITINFO2) & ~0xFFFUL) == LAPIC) || code == 0x78 || code == 0x77 ||
		       code == 0x8A || code == 0x8B || code == 0x8C || code == 0x61 || code == 0x64);
	if (locked)
		hv_lock();
	switch (code) {
	case 0x64:                      /* VINTR: the guest can take an interrupt now (try_inject below) */
		vintr_exits++;
		vintr_arm(0);
		break;
	case 0x61:                      /* NMI */
		nmi = 1;
		st.nmis++;
		if ((st.nmis & 1023) == 0)
			mark(4, (st.nmis & 1024) ? 0x00FFFF00 : 0x00808000);
		break;
	case 0x78: st.hlts++; idle_wait(1); break;
	case 0x77: st.pauses++; skip(V64(S_RIP) + 2); break;      /* PAUSE: a spin loop gives us a look */
	case 0x8A: st.monitors++; skip(V64(S_RIP) + 3); break;    /* MONITOR(X): nothing to arm */
	case 0x8B: case 0x8C: st.mwaits++; idle_wait(3); break;   /* MWAIT(X) */
	case 0x4E: page_fault(); break;
	case 0x7B: io(); break;
	case 0x7C: msr(); break;
	case 0x400: npf(); break;
	case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86:
		inject_exc(6, 0, 0);    /* no nested virtualization */
		break;
	case 0x7F: stop(0x00C000C0, code);
	default: stop(0x00C0C000, code);
	}
	if (!locked)
		hv_lock();
	rtc_poll();
	try_inject();
	usb_poll();
	sd_poll();
	wf_poll();
	hdmi_poll();                    /* v69: HDMI back after display sleep / TV switch */
	vd_poll();
	watchdog();
	vd_work();                      /* v68: Windows' disk commands, the drive itself unlocked */
	hv_unlock();
	static u64 last_show;
	u64 now = rdtsc();
	if (now - last_show > tsc_hz / 20) {    /* 20 times a second */
		last_show = now;
		last_code = (u32)code;
		show_counters();
	}
	if ((flags & 16) && st.injected >= 1 && st.injected < 4) {
		dputs("x ");
		dhex(code);
		dputs(" rip ");
		dhex(V64(S_RIP));
		dputs(" fl ");
		dhex(V64(S_RFLAGS));
		dputs(" sh ");
		dhex(V64(V_SHADOW));
		dputs(" ev ");
		dhex(V64(V_EVENTINJ));
		dputs(" eii ");
		dhex(eii);
		dputs("\n");
	}
	if ((flags & F_DEBUGCON) && (st.exits & 0x3FFFF) == 0) {
		dstat("alive");
		usb_dstat();
		vd_dstat();
	}
	/*
	 * Last, right before VMRUN: the counter also counts our own cycles, and
	 * drawing the marks into VRAM takes millions. Armed earlier, it ran past
	 * its overflow in here; that NMI merged with the pending one and the
	 * counter never overflowed again (PS4 runs 4 and 5).
	 */
	hv_lock();                      /* msr_probe is shared */
	if (nmi)
		pmc_arm();
	else
		pmc_check();
	hv_unlock();
	return nmi;
}

/* ---- the other CPUs ------------------------------------------------------- */

static void seg_rm(u32 off, u16 sel, u64 base, u16 attr)
{
	V16(off) = sel;
	V16(off + 2) = attr;
	V32(off + 4) = 0xFFFF;
	V64(off + 8) = base;
}

/* this CPU's VMCB: the guest as right after INIT + STARTUP vector vec */
static void ap_vmcb(u32 vec)
{
	volatile u8 *v = cur_blk();
	for (int i = 0; i < 4096; i++)
		v[i] = 0;
	V32(V_MISC1) = (1u << 1) | (1u << 27) | (1u << 28) | (1u << 31);   /* NMI IOIO MSR SHUTDOWN */
	V32(V_MISC2) = 0x7F;            /* VMRUN VMMCALL VMLOAD VMSAVE STGI CLGI SKINIT (#UD) */
	V64(V_IOPM) = (u64)iopm;
	V64(V_MSRPM) = (u64)msrpm;
	V32(V_ASID) = 1;
	V8(V_TLB_CTL) = 1;
	C->npt_seen = npt_gen;          /* flushed now: only later changes need another */
	V64(V_NP_ENABLE) = 1;
	V64(V_NCR3) = (u64)npt_pml4;
	seg_rm(S_CS, (u16)(vec << 8), (u64)vec << 12, 0x9B);
	seg_rm(S_ES, 0, 0, 0x93);
	seg_rm(S_SS, 0, 0, 0x93);
	seg_rm(S_DS, 0, 0, 0x93);
	seg_rm(S_FS, 0, 0, 0x93);
	seg_rm(S_GS, 0, 0, 0x93);
	seg_rm(0x470, 0, 0, 0x82);      /* LDTR */
	seg_rm(S_TR, 0, 0, 0x8B);
	V32(S_GDTR + 4) = 0xFFFF;
	V32(S_IDTR + 4) = 0xFFFF;
	V8(S_CPL) = 0;
	V64(S_EFER) = 0x1000;           /* SVME: VMRUN needs it */
	V64(S_CR0) = 0x60000010;
	V64(S_DR7) = 0x400;
	V64(S_DR6) = 0xFFFF0FF0;
	V64(S_RFLAGS) = 2;
	V64(S_GPAT) = 0x0007040600070406UL;
}

/* wait in the hypervisor until the guest sends this CPU a STARTUP */
static void ap_park(struct pcpu *c, int from_exit)
{
	c->state = 1;
	c->reinit = 0;
	while (!(c->sipi & 0x100))
		__asm__ volatile("pause");
	u32 vec = c->sipi & 0xFF;
	c->sipi = 0;
	ap_vmcb(vec);
	if (from_exit) {
		u64 *r = (u64 *)c->g;
		for (u32 i = 0; i < sizeof(struct gregs) / 8; i++)
			r[i] = 0;
	}
	c->state = 2;
}

static int ap_exit(struct pcpu *c)
{
	u64 code = V64(V_EXITCODE), eii = V64(V_EXITINTINFO);
	V8(V_TLB_CTL) = 0;
	if (c->npt_seen != npt_gen) {
		c->npt_seen = npt_gen;
		V8(V_TLB_CTL) = 1;
	}
	V64(V_EVENTINJ) = (eii & 0x80000000UL) ? eii : 0;
	if (code == 0x61) {             /* NMI: ours (back to the park) or the guest's */
		c->nmis++;
		if (c->our_nmi) {
			c->our_nmi = 0;
			if (c->reinit)
				ap_park(c, 1);
			return 1;
		}
		smp_ap_nmis++;
		if (!(V32(V_EVENTINJ) & 0x80000000u))
			V64(V_EVENTINJ) = 0x80000202UL;        /* NMI, vector 2 */
		return 1;
	}
	if (c->reinit) {                /* its NMI is still on the way: swallowed when it comes */
		ap_park(c, 1);
		return 0;
	}
	int locked = !(code == 0x400 && (V64(V_EXITINFO2) & ~0xFFFUL) == LAPIC);
	if (locked)
		hv_lock();
	switch (code) {
	case 0x7B: io(); break;
	case 0x7C: msr(); break;
	case 0x400: npf(); break;
	case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86:
		inject_exc(6, 0, 0);
		break;
	case 0x7F:
		dputs("hv: AP shutdown eii "); dhex(eii);
		dputs(" cr0 "); dhex(V64(S_CR0)); dputs(" cr3 "); dhex(V64(S_CR3)); dputs(" cr2 "); dhex(V64(S_CR2));
		dputs(" rsp "); dhex(V64(S_RSP)); dputs(" idt "); dhex(V64(S_IDTR + 8)); dputs("/"); dhex(V32(S_IDTR + 4));
		dputs(" gen "); dhex(npt_gen | (u64)c->npt_seen << 32); dputs(" tlb "); dhex(V8(V_TLB_CTL)); dputs("\n");
		stop(0x00C000C0, code | (u64)c->index << 32);
	default: stop(0x00C0C000, code | (u64)c->index << 32);
	}
	if (locked) {
		vd_work();              /* v68: as on the BSP */
		hv_unlock();
	}
	return 0;
}

extern u8 gdt[];
extern void hv_ap_go(void);
void hv_ap_main(void)
{
	struct pcpu *c = C;
	struct __attribute__((packed)) { u16 lim; u64 base; } hg = { 23, (u64)gdt };
	__asm__ volatile("lgdt %0" ::"m"(hg));
	__asm__ volatile("pushq $0x08\n\tleaq 1f(%%rip), %%rax\n\tpushq %%rax\n\tlretq\n1:\n\t"
			 "movl $0x10, %%eax\n\tmovl %%eax, %%ds\n\tmovl %%eax, %%es\n\tmovl %%eax, %%ss"
			 ::: "rax", "memory");
	__asm__ volatile("mov %0, %%cr3" ::"r"((u64)host_pml4) : "memory");
	struct __attribute__((packed)) { u16 lim; u64 base; } idtr = { sizeof idt - 1, (u64)idt };
	__asm__ volatile("lidt %0" ::"m"(idtr));
	wrmsr(0xC0000080, rdmsr(0xC0000080) | 0x1000);
	wrmsr(0xC0010117, (u64)cur_blk() + 0x1000);
	c->lvtpc_s = 0x10000;
	ap_park(c, 0);
	hv_ap_go();
}

/* ---- ACPI: one CPU, plus an I/O APIC entry -------------------------------- */

static u8 sum8(const u8 *p, u32 n)
{
	u8 s = 0;
	while (n--)
		s += *p++;
	return s;
}

static u8 *madt_live;
static u32 n_apic_ids;
static u8 *madt_fix(u8 *t, u32 my_id, int modify)
{
	u32 len = *(u32 *)(t + 4);
	u32 max_id = 0;
	int has_ioapic = 0;
	n_apic_ids = 0;
	for (u32 o = 44; o + 2 <= len && t[o + 1]; o += t[o + 1]) {
		if (t[o] == 0 && t[o + 3] > max_id)
			max_id = t[o + 3];
		if (t[o] == 0 && (*(u32 *)(t + o + 4) & 1) && n_apic_ids < sizeof apic_ids)
			apic_ids[n_apic_ids++] = t[o + 3];
		if (t[o] == 1 && *(u32 *)(t + o + 4) == (u32)IOAPIC) {
			has_ioapic = 1;
			ioapic_id = (u32)t[o + 2] << 24;
		}
	}
	madt_live = t;
	if (!modify || len + 12 > sizeof madt_copy)
		return t;
	memcpy(madt_copy, t, len);
	u8 *m = madt_copy;
	for (u32 o = 44; o + 2 <= len && m[o + 1]; o += m[o + 1])
		if (m[o] == 0 && m[o + 3] != my_id && (flags & F_ONE_CPU))
			*(u32 *)(m + o + 4) &= ~3u;     /* disabled, not online capable */
	if (!has_ioapic) {
		u8 *e = m + len;
		ioapic_id = (max_id + 1) << 24;
		e[0] = 1;                       /* I/O APIC */
		e[1] = 12;
		e[2] = (u8)(max_id + 1);
		e[3] = 0;
		*(u32 *)(e + 4) = (u32)IOAPIC;
		*(u32 *)(e + 8) = 0;            /* GSI base */
		len += 12;
		*(u32 *)(m + 4) = len;
	}
	m[9] = 0;
	m[9] = (u8)-sum8(m, len);
	madt_live = m;
	return m;
}

/* a CPU the hypervisor could not start: Windows must not wait for it */
static void madt_disable(u32 id)
{
	u8 *t = madt_live;
	if (!t)
		return;
	u32 len = *(u32 *)(t + 4);
	for (u32 o = 44; o + 2 <= len && t[o + 1]; o += t[o + 1])
		if (t[o] == 0 && t[o + 3] == id)
			*(u32 *)(t + o + 4) &= ~3u;
	t[9] = 0;
	t[9] = (u8)-sum8(t, len);
}

/* ACPI: "platform firmware should list the boot processor as the first processor
   entry in the MADT" - Windows takes the first for the boot CPU. On the PS4 we run
   on the CPU Linux crashed on, not on APIC ID 0: ours first, then the started ones,
   the disabled ones last. */
static void madt_order(u32 my_id)
{
	u8 *t = madt_live;
	if (!t)
		return;
	u32 len = *(u32 *)(t + 4), n = 0, k = 0;
	u32 pos[16];
	u64 ent[16];
	for (u32 o = 44; o + 2 <= len && t[o + 1]; o += t[o + 1])
		if (t[o] == 0 && t[o + 1] == 8 && n < 16) {
			pos[n] = o;
			ent[n++] = *(u64 *)(t + o);
		}
#ifdef BENCH_BSP_LAST   /* bench: the PS4's order (ours not first), not sorted */
	for (u32 i = 0; i < n; i++)
		*(u64 *)(t + pos[i]) = ent[(i + 1) % n];
#else
	for (u32 pass = 0; pass < 3; pass++)
		for (u32 i = 0; i < n; i++) {
			u32 id = (u32)(ent[i] >> 24) & 0xFF, en = (u32)(ent[i] >> 32) & 1;
			if ((pass == 0 && id == my_id) || (pass == 1 && id != my_id && en) || (pass == 2 && id != my_id && !en))
				*(u64 *)(t + pos[k++]) = ent[i];
		}
#endif
	t[9] = 0;
	t[9] = (u8)-sum8(t, len);
}

static void udelay(u64 us)
{
	u64 t0 = rdtsc(), n = tsc_hz / 1000000 * us;
	while (rdtsc() - t0 < n)
		__asm__ volatile("pause");
}

/*
 * The other CPUs into the hypervisor (before UEFI): INIT, then STARTUP into
 * a trampoline copied to a page below 1 MB (its old contents put back after),
 * which goes to long mode on the host page tables and hv_ap_main().
 */
/* the trampoline page: the first of these that holds what is written to it
   (PS4: 0x8000-0x7FFFF is "reserved" in Linux's memory map) */
static const u32 tramp_try[] = { 0x8000, 0x10000, 0x20000, 0x40000, 0x70000, 0x90000, 0x98000 };

extern u8 tramp_start[], tramp_end[], t_32[], t_64[], t_gdt[], t_gdtr[], t_ptr32[], t_ptr64[], t_cr3[], t_stack[], t_entry[], t_prog[];
extern void hv_ap_entry(void);
static u8 tramp_save[4096];

static void ipi_raw(u32 id, u32 lo)
{
	lapic_wr(0x310, id << 24);
	lapic_wr(0x300, lo);
	int i = 0;
	for (; i < 100000 && (lapic_rd(0x300) & 0x1000); i++)
		__asm__ volatile("pause");
	if (i == 100000)
		smp_icr_busy++;         /* never accepted */
}

static int page_holds(volatile u8 *t)
{
	for (u32 i = 0; i < 4096; i++)
		tramp_save[i] = t[i];
	int ok = 1;
	for (u32 i = 0; i < 4096; i += 4) {
		*(volatile u32 *)(t + i) = 0x5A00A5FFu ^ i;
		__asm__ volatile("clflush (%0)" ::"r"(t + i) : "memory");
	}
	__asm__ volatile("mfence" ::: "memory");
	for (u32 i = 0; i < 4096; i += 4)
		if (*(volatile u32 *)(t + i) != (0x5A00A5FFu ^ i))
			ok = 0;
	for (u32 i = 0; i < 4096; i++)
		t[i] = tramp_save[i];
	return ok;
}

/*
 * PS4 v34: the first AP never ran the trampoline's first instruction. Test:
 * INIT and STARTUP to all but us (shorthand, no IDs), into a stub that only
 * counts (lock inc), notes its CPUID APIC ID and halts; then INIT all again.
 * Row 54: page >> 12 | progress << 8 | count << 16 | last APIC ID << 24.
 */
static void __attribute__((unused)) bcast_test(u8 *t)
{
	static const u8 park[] = {
		0x8C, 0xC8,                     /* mov ax, cs */
		0x8E, 0xD8,                     /* mov ds, ax */
		0x66, 0xB8, 1, 0, 0, 0,         /* mov eax, 1 */
		0x0F, 0xA2,                     /* cpuid */
		0x66, 0xC1, 0xEB, 24,           /* shr ebx, 24 */
		0x88, 0x1E, 0x01, 0x01,         /* mov [0x101], bl */
		0xF0, 0xFE, 0x06, 0x02, 0x01,   /* lock inc byte [0x102] */
		0xFA,                           /* cli */
		0xF4,                           /* hlt */
		0xEB, 0xFD,                     /* jmp hlt */
	};
	for (u32 i = 0; i < 0x200; i++)
		t[i] = 0;
	for (u32 i = 0; i < sizeof park; i++)
		t[i] = park[i];
	for (u32 i = 0; i < 0x200; i += 64)
		__asm__ volatile("clflush (%0)" ::"r"(t + i) : "memory");
	__asm__ volatile("mfence" ::: "memory");
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0xC4500);               /* INIT, all excluding self */
	udelay(10000);
	for (int s = 0; s < 2; s++) {
		lapic_wr(0x300, 0xC4600 | (u32)(tramp_pa >> 12));      /* STARTUP, all excluding self */
		udelay(200);
	}
	udelay(100000);
	smp_bc_count = t[0x102];
	smp_bc_id = t[0x101];
	lapic_wr(0x300, 0xC4500);               /* parked again (INIT) */
	udelay(10000);
	dputs("hv: broadcast start test ");
	dhex(smp_bc_count | smp_bc_id << 8);
	dputs("\n");
}

static void start_aps(void)
{
	if ((flags & F_ONE_CPU) || n_apic_ids < 2)
		return;
	for (u32 k = 0; k < sizeof tramp_try / sizeof tramp_try[0] && !tramp_pa; k++)
		if (page_holds((volatile u8 *)(u64)tramp_try[k]))
			tramp_pa = tramp_try[k];
		else
			smp_bad_pages++;
	if (((u64)host_pml4 >> 32) || !tramp_pa) {      /* the trampoline loads CR3 in 32-bit mode */
		for (u32 k = 0; k < n_apic_ids; k++)
			if (apic_ids[k] != PC(0)->apic_id) {
				madt_disable(apic_ids[k]);
				smp_failed++;
			}
		return;
	}
	u8 *t = (u8 *)tramp_pa;
	memcpy(tramp_save, t, 4096);
	memcpy(t, tramp_start, (u64)(tramp_end - tramp_start));
#define TO(x) ((u64)((x) - tramp_start))
	*(u32 *)(t + TO(t_gdtr) + 2) = (u32)(tramp_pa + TO(t_gdt));
	*(u32 *)(t + TO(t_ptr32)) = (u32)(tramp_pa + TO(t_32));
	*(u32 *)(t + TO(t_ptr64)) = (u32)(tramp_pa + TO(t_64));
	*(u64 *)(t + TO(t_cr3)) = (u64)host_pml4;
	*(u64 *)(t + TO(t_entry)) = (u64)hv_ap_entry;
	volatile u8 *prog = t + TO(t_prog);
	for (u64 i = 0; i < (u64)(tramp_end - tramp_start); i += 64)
		__asm__ volatile("clflush (%0)" ::"r"(t + i) : "memory");
	__asm__ volatile("mfence" ::: "memory");
	u32 me = PC(0)->apic_id;
#ifdef BCAST_FIRST
	bcast_test(t);
	memcpy(t, tramp_start, (u64)(tramp_end - tramp_start));
	*(u32 *)(t + TO(t_gdtr) + 2) = (u32)(tramp_pa + TO(t_gdt));
	*(u32 *)(t + TO(t_ptr32)) = (u32)(tramp_pa + TO(t_32));
	*(u32 *)(t + TO(t_ptr64)) = (u32)(tramp_pa + TO(t_64));
	*(u64 *)(t + TO(t_cr3)) = (u64)host_pml4;
	*(u64 *)(t + TO(t_entry)) = (u64)hv_ap_entry;
#endif
	for (u32 k = 0; k < n_apic_ids; k++) {
		u32 id = apic_ids[k];
		if (id == me)
			continue;
		if (ncpu >= MAX_CPUS) {
			madt_disable(id);
			smp_failed++;
			continue;
		}
		struct pcpu *c = PC(ncpu);
		c->index = ncpu;
		c->apic_id = id;
		c->state = 0;
		*prog = 0;
		*(u64 *)(t + TO(t_stack)) = (u64)blk_of(ncpu) + BLK;
		__asm__ volatile("clflush (%0); mfence" ::"r"(t + TO(t_stack)) : "memory");
		ipi_raw(id, 0x4500);            /* INIT */
		udelay(10000);
		ipi_raw(id, 0x8500);            /* INIT de-assert */
		udelay(200);
		for (int s = 0; s < 2 && !c->state; s++) {
			ipi_raw(id, 0x4600 | (u32)(tramp_pa >> 12));   /* STARTUP */
			for (int w = 0; w < 1000 && !c->state; w++)
				udelay(100);
		}
		if (c->state == 1) {
			ncpu++;
		} else {
			/* PS4 v35: the CPU that first started the machine (APIC ID 0; we run
			   on the one Linux crashed on) restarts at the reset vector on INIT
			   instead of waiting for STARTUP. The others start: go on with them. */
			if (!smp_prog)
				smp_prog = *prog | 0x80 | (id & 0xF) << 3;     /* the first that failed */
			madt_disable(id);
			smp_failed++;
		}
	}
	memcpy(t, tramp_save, 4096);
	madt_order(me);
	dputs("hv: CPUs ");
	dhex(ncpu | (u64)smp_failed << 32);
	dputs("\n");
}

static void dsdt_fix(u8 *f, int modify);

/*
 * VFCT: how UEFI firmware hands the GPU's video BIOS (ATOMBIOS) to AMD's
 * driver. Sony's boot leaves the PS4's real one at 0xC0000 (PS4 Pro:
 * "113-Roma-012", 1002:9924); copy it into a VFCT for bus 0, device 1, fn 0.
 */
static u8 vfct_tab[76 + 28 + 0x10000] __attribute__((aligned(16)));
static u64 xsdt_copy[(36 + 8 * 64) / 8];
static u32 vfct_len;

static u8 *vfct_build(void)
{
	const u8 *rom = (const u8 *)0xC0000;
	u32 size = rom[2] * 512u;
	if (rom[0] != 0x55 || rom[1] != 0xAA || !size || size > 0x10000)
		return 0;
	u32 pcir = *(const u16 *)(rom + 0x18);
	if (pcir + 8 > size || *(const u32 *)(rom + pcir) != 0x52494350 /* "PCIR" */ || *(const u16 *)(rom + pcir + 4) != 0x1002)
		return 0;
	u16 dev = *(const u16 *)(rom + pcir + 6);
	u8 *t = vfct_tab;
	memset(t, 0, sizeof vfct_tab);
	memcpy(t, "VFCT", 4);
	vfct_len = 76 + 28 + size;
	*(u32 *)(t + 4) = vfct_len;
	t[8] = 1;
	memcpy(t + 10, "AMD   ", 6);
	memcpy(t + 16, "PS4 VFCT", 8);
	*(u32 *)(t + 24) = 1;
	memcpy(t + 28, "PS4 ", 4);
	*(u32 *)(t + 32) = 1;
	*(u32 *)(t + 52) = 76;                  /* VBIOSImageOffset (after 16-byte TableUUID) */
	u8 *h = t + 76;                         /* VFCT_IMAGE_HEADER */
	*(u32 *)(h + 0) = 0;                    /* bus */
	*(u32 *)(h + 4) = 1;                    /* device */
	*(u32 *)(h + 8) = 0;                    /* function */
	*(u16 *)(h + 12) = 0x1002;
	*(u16 *)(h + 14) = dev;
	*(u16 *)(h + 16) = 0x1002;              /* subsystem vendor */
	*(u16 *)(h + 18) = dev;                 /* subsystem (SUBSYS_99241002) */
	*(u32 *)(h + 20) = 0;
	*(u32 *)(h + 24) = size;
	memcpy(h + 28, rom, size);
	h[28 + size - 1] -= sum8(h + 28, size);   /* Sony ROM sum != 0; AMD rejects it (last byte is 0xFF pad) */
	t[9] = (u8)-sum8(t, vfct_len);
	return t;
}

static void vfct_add(u8 *rsdp)
{
	u8 *x = (u8 *)*(u64 *)(rsdp + 24);
	u32 len = *(u32 *)(x + 4), n = (len - 36) / 8;
	for (u32 i = 0; i < n; i++)
		if (*(u32 *)*(u64 *)(x + 36 + i * 8) == 0x54434656)   /* "VFCT" already there */
			return;
	if (len + 8 > sizeof xsdt_copy)
		return;
	u8 *v = vfct_build();
	if (!v)
		return;
	u8 *c = (u8 *)xsdt_copy;
	memcpy(c, x, len);
	*(u64 *)(c + len) = (u64)v;
	*(u32 *)(c + 4) = len + 8;
	c[9] = 0;
	c[9] = (u8)-sum8(c, len + 8);
	*(u64 *)(rsdp + 24) = (u64)c;
	rsdp[32] = 0;
	rsdp[32] = (u8)-sum8(rsdp, *(u32 *)(rsdp + 20));
	dputs("hv: VFCT added\n");
}

static void acpi_fix(int modify)
{
	u32 my_id = lapic_rd(0x20) >> 24;
	u64 a0 = P && P->rsdp ? P->rsdp : 0xE0000, a1 = P && P->rsdp ? P->rsdp + 16 : 0x100000;
	for (u64 a = a0; a < a1; a += 16) {
		if (*(u64 *)a != 0x2052545020445352UL)  /* "RSD PTR " */
			continue;
		u8 *rsdp = (u8 *)a;
		if (rsdp[15] >= 2 && *(u64 *)(rsdp + 24)) {
			u8 *x = (u8 *)*(u64 *)(rsdp + 24);
			u32 n = (*(u32 *)(x + 4) - 36) / 8;
			for (u32 i = 0; i < n; i++) {
				u64 *e = (u64 *)(x + 36 + i * 8);
				if (*(u32 *)*e == 0x43495041)   /* "APIC" */
					*e = (u64)madt_fix((u8 *)*e, my_id, modify);
				if (*(u32 *)*e == 0x50434146)   /* "FACP" */
					dsdt_fix((u8 *)*e, modify || (flags & F_FIX_DSDT));
				if (*(u32 *)*e == 0x4746434D)   /* "MCFG": segment 0's base */
					mcfg_base = *(u64 *)(*e + 44);
				if (*(u32 *)*e == 0x53525649) { /* "IVRS": the first IVHD's register base */
					u8 *t = (u8 *)*e;
					if (*(u32 *)(t + 4) >= 48 + 24 && (t[48] == 0x10 || t[48] == 0x11 || t[48] == 0x40))
						iommu_base = *(u64 *)(t + 48 + 8);
				}
			}
			if (modify) {
				x[9] = 0;
				x[9] = (u8)-sum8(x, *(u32 *)(x + 4));
			}
			if (modify)
				vfct_add(rsdp);
		}
		u8 *r = (u8 *)(u64)*(u32 *)(rsdp + 16);
		if (r) {
			u32 n = (*(u32 *)(r + 4) - 36) / 4;
			for (u32 i = 0; i < n; i++) {
				u32 *e = (u32 *)(r + 36 + i * 4);
				if (*(u32 *)(u64)*e == 0x50434146)
					dsdt_fix((u8 *)(u64)*e, modify || (flags & F_FIX_DSDT));
				if (*(u32 *)(u64)*e == 0x43495041) {
					u64 nm = (u64)madt_fix((u8 *)(u64)*e, my_id, modify);
					if (nm < 0x100000000UL)
						*e = (u32)nm;
				}
			}
			if (modify) {
				r[9] = 0;
				r[9] = (u8)-sum8(r, *(u32 *)(r + 4));
			}
		}
		return;
	}
}

/*
 * The PS4's DSDT gives its PCI root no resources (Windows: ACPI_BIOS_ERROR 2).
 * acpi/dsdt.asl is the same table with a usable PCI root; the FACP is pointed
 * at a copy of it here in the stub, which stays reserved memory.
 */
#include "acpi/dsdt.h"
static u8 new_dsdt[sizeof ps4_dsdt] __attribute__((aligned(16)));

static void dsdt_fix(u8 *f, int modify)
{
	u32 len = *(u32 *)(f + 4);
	u64 d = (len >= 148 && *(u64 *)(f + 140)) ? *(u64 *)(f + 140) : *(u32 *)(f + 40);
	if (!modify || !d || *(u64 *)(d + 16) != 0x202020534942524FUL)  /* "ORBIS   " */
		return;
	for (u32 i = 0; i < sizeof ps4_dsdt; i++)
		new_dsdt[i] = ps4_dsdt[i];
	*(u32 *)(f + 40) = (u32)(u64)new_dsdt;
	if (len >= 148)
		*(u64 *)(f + 140) = (u64)new_dsdt;
	f[9] = 0;
	f[9] = (u8)-sum8(f, len);
	dputs("hv: PS4 DSDT replaced\n");
}

/* called by the stub before the hypervisor (PS4 path) */
void hv_acpi(struct params *p)
{
	P = p;
	flags = (u32)p->flags;
	acpi_fix(!(flags & F_NO_ACPI));
}

/* ---- setup --------------------------------------------------------------- */

static u16 seg_attr(u16 sel)
{
	u32 ar;
	u8 ok;
	if (!(sel & ~3))
		return 0;
	__asm__("lar %2, %0; setz %1" : "=r"(ar), "=q"(ok) : "rm"((u32)sel) : "cc");
	if (!ok)
		return 0;
	return (u16)(((ar >> 8) & 0xFF) | ((ar >> 12) & 0xF00));
}

static void set_seg(u32 off, u16 sel)
{
	V16(off) = sel;
	V16(off + 2) = seg_attr(sel);
	V32(off + 4) = 0xFFFFFFFF;
	V64(off + 8) = 0;
}

static void idt_set(int v, void (*fn)(void), u16 cs)
{
	u64 a = (u64)fn;
	idt[v * 2] = (a & 0xFFFF) | ((u64)cs << 16) | (0x8EUL << 40) | ((a >> 16 & 0xFFFF) << 48);
	idt[v * 2 + 1] = a >> 32;
}

/*
 * hv_setup(params, guest_rsp, guest_rip): the caller becomes the guest and
 * resumes at guest_rip with guest_rsp and RAX = 1. Returns 0 if AMD-V is
 * missing or off (nothing changed).
 */
/*
 * RAM watch (v28): Windows crashed in a different place each time (in-page
 * error, IRQL faults in drivers, services.exe at an int3), as if its RAM
 * changes under it. After Linux's crash hand-over the other 7 CPUs sit in
 * Linux code, and an NMI wakes them into Linux handlers in what is now
 * Windows' RAM. Fill Windows' RAM with a pattern, wait, and count the pages
 * something wrote; then stop the other CPUs (INIT) and watch again.
 */
#define RW_PAT 0x5AC3F00F96695AC3UL
#define RW_SHOW 0      /* v56: no RAM-watch screen, 2 s watch, no photo wait */

static int rw_range(u64 i, u64 *s, u64 *e)     /* i-th RAM range for the watch */
{
	u64 lim = (flags & F_NO_MARKS) ? 256UL << 20 : ~0UL, tot = 0, n = 0;
	u8 *h = (u8 *)P->hob_list;
	if (!h || *(u16 *)h != 1)               /* no HOB list (the bench) */
		return 0;
	/* areas to leave alone: our 32 MB and every memory allocation HOB */
	u64 xs[24], xe[24];
	int nx = 0;
	xs[nx] = (u64)P;
	xe[nx++] = (u64)P + 0x2000000;
	for (u8 *g = h; nx < 24; ) {
		u16 t2 = *(u16 *)g, l2 = *(u16 *)(g + 2);
		if (t2 == 0xFFFF || !l2)
			break;
		if (t2 == 2) {
			xs[nx] = *(u64 *)(g + 24);
			xe[nx] = xs[nx] + *(u64 *)(g + 32);
			nx++;
		}
		g += l2;
	}
	for (int k = 0; k < 400; k++) {
		u16 type = *(u16 *)h, len = *(u16 *)(h + 2);
		if (type == 0xFFFF || !len)
			break;
		if (type == 3 && *(u32 *)(h + 24) == 0) {
			u64 a = *(u64 *)(h + 32), b = a + *(u64 *)(h + 40);
			if (a < 0x100000)
				a = 0x100000;
			while (a < b) {
				/* move a past any area holding it; the piece ends at the next area */
				int moved = 1;
				while (moved) {
					moved = 0;
					for (int j = 0; j < nx; j++)
						if (xs[j] <= a && xe[j] > a) {
							a = xe[j];
							moved = 1;
						}
				}
				if (a >= b)
					break;
				u64 c = b;
				for (int j = 0; j < nx; j++)
					if (xs[j] > a && xs[j] < c)
						c = xs[j];
				if (tot + (c - a) > lim)
					c = a + (lim - tot);
				if (c <= a)
					return 0;
				tot += c - a;
				if (n++ == i) {
					*s = a;
					*e = c;
					return 1;
				}
				a = c;
			}
		}
		h += len;
	}
	return 0;
}

static void rw_fill(void)
{
	u64 s, e;
	rw_mb = 0;
	for (u64 i = 0; rw_range(i, &s, &e); i++) {
		for (volatile u64 *q = (volatile u64 *)s; (u64)q < e; q++)
			*q = (u64)q ^ RW_PAT;
		rw_mb += (e - s) >> 20;
	}
}

static u64 rw_all[64];
static void rw_check(int w)
{
	u64 s, e;
	for (u64 i = 0; rw_range(i, &s, &e); i++)
		for (u64 pg = s; pg < e; pg += 0x1000) {
			volatile u64 *q = (volatile u64 *)pg;
			u64 lim = e - pg < 0x1000 ? (e - pg) / 8 : 512;
			for (u64 k = 0; k < lim; k++)
				if (q[k] != ((u64)&q[k] ^ RW_PAT)) {
					if (rw_pages[w] < 4)
						rw_first[w][rw_pages[w]] = (u64)&q[k];
					if (!rw_pages[w])
						rw_val[w] = q[k];
					if (rw_pages[w] < 64)
						rw_all[rw_pages[w]] = pg;
					rw_pages[w]++;
					break;
				}
		}
}

static void hex_s(char *o, u64 v, int n)
{
	for (int i = n - 1; i >= 0; i--, v >>= 4)
		o[i] = "0123456789ABCDEF"[v & 15];
	o[n] = 0;
}

static void rw_line(int y, const char *a, u64 v, int digits)
{
	char b[120];
	int k = 0;
	if (!RW_SHOW || (flags & F_NO_MARKS))
		return;
	while (*a)
		b[k++] = *a++;
	if (digits) {
		hex_s(b + k, v, digits);
		k += digits;
	}
	b[k] = 0;
	fb_text_s(y, b, (flags & F_NO_DRAW) ? FB_KEEP : 0x00FFFFFF, 3, 0x01000000);
}

static void rw_wait(u64 sec)
{
	u64 t0 = rdtsc();
	while (rdtsc() - t0 < sec * tsc_hz)
		__asm__ volatile("pause");
}

static void stop_other_cpus(void)
{
	u32 svr = lapic_rd(0xF0);
	lapic_wr(0xF0, svr | 0x100);
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0x000C4500);            /* INIT, level assert, all but me */
	rw_wait(0);
	for (int i = 0; i < 100000 && (lapic_rd(0x300) & 0x1000); i++)
		__asm__ volatile("pause");
	u64 t0 = rdtsc();
	while (rdtsc() - t0 < tsc_hz / 100)
		__asm__ volatile("pause");
	lapic_wr(0x310, 0);
	lapic_wr(0x300, 0x000C8500);            /* INIT de-assert */
	for (int i = 0; i < 100000 && (lapic_rd(0x300) & 0x1000); i++)
		__asm__ volatile("pause");
	lapic_wr(0xF0, svr);
}

/*
 * v28's watch on the PS4: with the other CPUs stopped, 10 pages still
 * changed: a 64 KB ring at 0x184A10000 filling with 16-byte entries and a
 * page at 0x184118000 holding a growing offset = the GPU's interrupt (IH)
 * ring and its write pointer, left running by Linux (switching it off
 * powered the PS4 off). Windows must not get those pages: they go into the
 * HOB list as reserved memory.
 */
#define GPU_REGS 0xE4800000UL
static u64 ih_base, ih_size, ih_wptr, ih_phys, ih_wphys, gpu_fb_base, gpu_fb_off, gart_start;
static u32 ih_cntl, ih_reserved, ih_pages_ok, watch_reserved;

static int hob_reserve(u64 base, u64 len)
{
	u8 *phit = (u8 *)P->hob_list;
	if (!phit || *(u16 *)phit != 1)
		return 0;
	u64 end = *(u64 *)(phit + 48), top = *(u64 *)(phit + 32);
	if (end + 48 + 8 > top || *(u16 *)end != 0xFFFF)
		return 0;
	u8 *h = (u8 *)end;
	for (int i = 0; i < 48; i++)
		h[i] = 0;
	*(u16 *)h = 2;                          /* memory allocation */
	*(u16 *)(h + 2) = 48;
	*(u64 *)(h + 24) = base & ~0xFFFUL;
	*(u64 *)(h + 32) = ((base + len + 0xFFF) & ~0xFFFUL) - (base & ~0xFFFUL);
	*(u32 *)(h + 40) = 0;                   /* EfiReservedMemoryType */
	u8 *e = h + 48;
	for (int i = 0; i < 8; i++)
		e[i] = 0;
	*(u16 *)e = 0xFFFF;
	*(u16 *)(e + 2) = 8;
	*(u64 *)(phit + 48) = (u64)e;           /* EfiEndOfHobList */
	*(u64 *)(phit + 40) = (u64)e + 8;       /* EfiFreeMemoryBottom */
	ih_reserved++;
	return 1;
}

/*
 * v29 on the PS4 showed the IH registers hold GPU addresses (ring 0x209000,
 * write pointer 0x1000): the writes land in RAM through the GPU's GART page
 * table (CIK: VM_CONTEXT0 table base 0x54F, start 0x557, end 0x55F; the
 * table sits in VRAM: MC_VM_FB_LOCATION 0x809, the carve-out's RAM address
 * MC_VM_FB_OFFSET 0x81A << 22). Returns the RAM address, 0 if unknown.
 */
static u64 gpu_to_ram(u64 mc)
{
	volatile u32 *g = (volatile u32 *)GPU_REGS;
	u32 fbloc = g[0x809];
	u64 fb_base = (u64)(fbloc & 0xFFFF) << 24, fb_top = ((u64)(fbloc >> 16) << 24) | 0xFFFFFF;
	u64 fb_off = (u64)g[0x81A] << 22;
	gpu_fb_base = fb_base;
	gpu_fb_off = fb_off;
	if (mc >= fb_base && mc <= fb_top)
		return fb_off + (mc - fb_base);
	u64 st = (u64)g[0x557] << 12, en = ((u64)g[0x55F] << 12) | 0xFFF, pt = (u64)g[0x54F] << 12;
	gart_start = st;
	if (mc < st || mc > en || pt < fb_base || pt > fb_top)
		return 0;
	u64 tab = fb_off + (pt - fb_base);
	if (tab >= (1UL << 40))
		return 0;
	u64 pte = ((volatile u64 *)tab)[(mc - st) >> 12];
	if (!(pte & 1))
		return 0;
	return (pte & 0x000000FFFFFFF000UL) | (mc & 0xFFF);
}

static void gpu_ih_reserve(void)
{
	if (flags & F_NO_MARKS)                 /* not a PS4 */
		return;
	volatile u32 *g = (volatile u32 *)GPU_REGS;
	ih_cntl = g[0xF80];
	u32 base = g[0xF81], hi = g[0xF84], lo = g[0xF85];
	if (ih_cntl == 0xFFFFFFFFu || !base)
		return;
	ih_base = (u64)base << 8;
	ih_size = 4UL << ((ih_cntl >> 1) & 0x1F);
	ih_wptr = ((u64)(hi & 0xFF) << 32) | (lo & ~3u);
	if (ih_size > (1UL << 20) || ih_base >= (1UL << 40))
		return;
	for (u64 o = 0; o < ih_size; o += 0x1000) {
		u64 r = gpu_to_ram(ih_base + o);
		if (!o)
			ih_phys = r;
		if (r) {
			hob_reserve(r, 0x1000);
			ih_pages_ok++;
		}
	}
	if (ih_wptr) {
		ih_wphys = gpu_to_ram(ih_wptr);
		if (ih_wphys)
			hob_reserve(ih_wphys, 4);
	}
	dputs("hv: GPU IH ring ");
	dhex(ih_base);
	dputs(" size ");
	dhex(ih_size);
	dputs(" wptr ");
	dhex(ih_wptr);
	dputs("\n");
}

static void iommu_snapshot(void)
{
	if (!iommu_base || (flags & F_KEEP_SB))
		return;
	linux_dtb = IOMMU(0x00);
	u64 t = linux_dtb & 0x000FFFFFFFFFF000UL, n = ((linux_dtb & 0x1FF) + 1) * 4096 / 32;
	if (!t || n <= 0xA7)
		return;
	linux_a7 = ((volatile u64 *)t)[0xA7 * 4];
	linux_a4i = ((volatile u64 *)t)[0xA4 * 4 + 2];
}

static void ram_watch(void)
{
	u64 secs = (flags & F_NO_MARKS) ? 2 : 10;     /* v56b: old watch, silent (test: run 2 lost GPU interrupts with 2 s) */
	volatile u32 *fb = (volatile u32 *)FB;
	if (RW_SHOW && !(flags & (F_NO_MARKS | F_NO_DRAW)))     /* v64: see mark() */
		for (int i = 0; i < 1920 * 1080; i++)
			fb[i] = 0x00101018;
	stop_other_cpus();
	iommu_snapshot();
	gpu_ih_reserve();
	rw_line(200, "RAM WATCH, PLEASE WAIT ABOUT 25 SECONDS", 0, 0);
	rw_line(260, "GPU INTERRUPT RING ", ih_base, 12);
	rw_line(300, "   IN RAM AT ", ih_phys, 12);
	rw_line(340, "   WRITE POINTER ", ih_wptr, 12);
	rw_line(380, "   IN RAM AT ", ih_wphys, 12);
	rw_line(420, "   PAGES RESERVED FOR WINDOWS ", ih_reserved, 2);
	rw_fill();
	rw_wait(secs);
	rw_check(0);
	rw_line(460, "MB WATCHED ", rw_mb, 6);
	{
		char t[110];
		int k = 0;
		const char *a = "FB ";
		while (*a) t[k++] = *a++;
		hex_s(t + k, gpu_fb_base, 10); k += 10;
		a = " AT ";
		while (*a) t[k++] = *a++;
		hex_s(t + k, gpu_fb_off, 10); k += 10;
		a = " GART ";
		while (*a) t[k++] = *a++;
		hex_s(t + k, gart_start, 10); k += 10;
		t[k] = 0;
		rw_line(950, t, 0, 0);
	}
	rw_line(510, "PAGES CHANGED OUTSIDE THE RESERVED ONES ", rw_pages[0], 8);
	for (int i = 0; i < 4 && i < (int)rw_pages[0]; i++)
		rw_line(560 + 40 * i, "   AT ", rw_first[0][i], 12);
	if (rw_pages[0])
		rw_line(720, "   FIRST NEW VALUE ", rw_val[0], 16);
	/* safety net: whatever still changed, 64 KB around it */
	u64 done[64];
	int nd = 0;
	for (u64 i = 0; i < rw_pages[0] && i < 64; i++) {
		u64 blk = rw_all[i] & ~0xFFFFUL;
		int seen = 0;
		for (int j = 0; j < nd; j++)
			if (done[j] == blk)
				seen = 1;
		if (seen)
			continue;
		done[nd++] = blk;
		if (hob_reserve(blk, 0x10000))
			watch_reserved++;
	}
	rw_line(760, "   64 KB BLOCKS RESERVED BECAUSE THEY CHANGED ", watch_reserved, 2);
	rw_line(820, "PLEASE TAKE A PHOTO. WINDOWS STARTS IN 15 SECONDS.", 0, 0);
	rw_wait((flags & F_NO_MARKS) ? 1 : 15)        /* v61: quiet boot keeps the 15 s (1 s hung once) */;
	dputs("hv: ram watch MB ");
	dhex(rw_mb);
	dputs(" changed ");
	dhex(rw_pages[0]);
	dputs(" / ");
	dhex(rw_pages[1]);
	dputs("\n");
}

int hv_setup(struct params *p, u64 grsp, u64 grip)
{
	u32 a, b, c, d;
	P = p;
	flags = (u32)p->flags;
	wd_at = (u32)(p->flags >> 32);
	tsc_hz = p->tsc_hz ? p->tsc_hz : PS4_TSC;
	wf_setup();
	p->stats = (u64)&st - (u64)p;
	PC(0)->index = 0;
	PC(0)->apic_id = lapic_rd(0x20) >> 24;
	PC(0)->state = 2;
	PC(0)->lvtpc_s = 0x10000;

	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001), "c"(0));
	if (!(c & 4)) {
		mark(0, 0x00FF2020);    /* red: no AMD-V */
		return 0;
	}
	if (rdmsr(0xC0010114) & 0x10) {
		mark(0, 0x00FF9000);    /* orange: AMD-V locked off */
		return 0;
	}
	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x8000000A), "c"(0));
	if (!(d & 1)) {
		mark(0, 0x00FF00FF);    /* pink: no nested paging */
		return 0;
	}
	pause_filter = (d >> 10) & 1;

	ram_watch();

	/* host: SVME, save area, an IDT for NMIs (drained with stgi) and MSR probes */
	wrmsr(0xC0000080, rdmsr(0xC0000080) | 0x1000);
	wrmsr(0xC0010117, (u64)cur_blk() + 0x1000);
	if (flags & F_NO_ACPI)
		acpi_fix(0);
	sb_prepare();
	vd_setup();

	/* RTC from the loader's time */
	const u8 *r = p->rtc;
	struct tm6 t = { bcd2bin(r[0]), bcd2bin(r[1]), bcd2bin(r[2]), bcd2bin(r[3]), bcd2bin(r[4]),
			 bcd2bin(r[6]) * 100 + bcd2bin(r[5]), r[7] };
	if (t.year < 2000)
		t.year = 2026;
	if (!t.day) t.day = 1;
	if (!t.mon) t.mon = 1;
	rtc_set(&t);
	for (int i = 0; i < IOAPIC_PINS; i++)
		redir[i] = 0x10000;

	/* port intercepts */
	iopm[0x70 / 8] |= 1 << (0x70 % 8);
	iopm[0x71 / 8] |= 1 << (0x71 % 8);
	for (u32 port = PM1_EVT; port < PM1_EVT + sizeof acpi_regs; port++)
		iopm[port / 8] |= 1 << (port % 8);      /* ACPI PM1, PM timer, GPE0 */
	iopm[C2_PORT / 8] |= 1 << (C2_PORT % 8);
	iopm[0xCF9 / 8] |= 1 << (0xCF9 % 8);      /* restart */
	lapic_clean();
	if (usb_dev >= 0)
		for (u32 port = 0xCF8; port <= 0xCFF; port++)
			iopm[port / 8] |= 1 << (port % 8);
	/* MSR intercepts: EFER writes; our performance counter */
	msrpm[0x800 + 0x80 * 2 / 8] |= 2 << ((0x80 * 2) % 8);
	msrpm[0x1B * 2 / 8] |= 2 << ((0x1B * 2) % 8);
	if (!(flags & F_NO_PMC)) {
		static const u32 mine[] = { 3, 7, 0x206, 0x207 };
		for (int i = 0; i < 4; i++) {
			u32 bit = mine[i] * 2 + 1;
			msrpm[0x1000 + bit / 8] |= 1 << (bit % 8);
		}
		pmc_period = tsc_hz / 4000;     /* ~250 us of busy CPU */
	}

	/* nested paging: identity 0-1 TB, the I/O APIC page not present */
	for (u64 i = 0; i < 512; i++)
		npt_pdpt[i] = (i << 30) | 0x87;
	npt_pdpt[3] = (u64)npt_pd | 7;
	for (u64 i = 0; i < 512; i++)
		npt_pd[i] = (0xC0000000UL + (i << 21)) | 0x87;
	npt_pd[(IOAPIC - 0xC0000000UL) >> 21] = (u64)npt_pt | 7;
	for (u64 i = 0; i < 512; i++)
		npt_pt[i] = (IOAPIC + (i << 12)) | 7;
	npt_pt[0] = 0;
	npt_pd[(LAPIC - 0xC0000000UL) >> 21] = (u64)npt_pt_lapic | 7;
	for (u64 i = 0; i < 512; i++)
		npt_pt_lapic[i] = (LAPIC + (i << 12)) | 7;
	npt_pt_lapic[0] = 0;
	npt_pml4[0] = (u64)npt_pdpt | 7;
	for (u64 i = 0; i < 512; i++)
		npt_pdpt_hi[i] = ((512 + i) << 30) | 0x87;
	npt_pml4[1] = (u64)npt_pdpt_hi | 7;
	for (u64 i = 0; i < 512; i++) {
		host_pdpt[i] = npt_pdpt[i];
		host_pd[i] = (0xC0000000UL + (i << 21)) | 0x87;
	}
	host_pdpt[3] = (u64)host_pd | 7;
	host_pml4[0] = (u64)host_pdpt | 7;
	for (u64 i = 0; i < 512; i++)
		host_pdpt_hi[i] = npt_pdpt_hi[i];
	host_pml4[1] = (u64)host_pdpt_hi | 7;
	usb_hide();
	if (flags & F_SPLIT_GPU) {              /* the fake VGA's BAR0 -> the frame buffer */
		/*
		 * PS4 Pro only (tested there): AMD's driver owns all of VRAM and put its own textures over the
		 * frame buffer at VRAM + 16 MB (striped screen, scrambled Heaven). Move
		 * the frame buffer into the top 32 MB and tell the driver VRAM is 32 MB
		 * smaller (CONFIG_MEMSIZE, which amdgpu reads as the VRAM size).
		 */
		volatile u32 *g = (volatile u32 *)GPU_REGS;
		u32 ms = g[0x150A], fbloc = g[0x809];
		u64 fbb = (u64)(fbloc & 0xFFFF) << 24, fbt = ((u64)(fbloc >> 16) << 24) | 0xFFFFFF;
		u64 fbo = (u64)g[0x81A] << 22, noff = ((u64)ms << 20) - 2 * (u64)FV_SIZE;
		u64 ram = fbo + noff, mc = fbb + noff;
		if (pci_rd32(1, 0, 0) == 0x99241002 && ms >= 512 && ms <= 0x4000 && fbo && fbb + noff + 2 * (u64)FV_SIZE - 1 <= fbt && !(ram & 0x1FFFFF)) {
			g[0x150A] = ms - 32;
			for (u64 i = 0; i < FV_SIZE >> 21; i++) {
				npt_pd[((FV_BAR - 0xC0000000UL) >> 21) + i] = (ram + (i << 21)) | 0x87;
				host_pd[((FB - 0xC0000000UL) >> 21) + i] = (ram + (i << 21)) | 0x9F;   /* hv's own drawing: uncached */
			}
			g[0x1A07] = (u32)(mc >> 32);
			g[0x1A04] = (u32)mc;
			fb_moved = ram;
			fb_ms = ms;
		} else
			for (u64 i = 0; i < FV_SIZE >> 21; i++)
				npt_pd[((FV_BAR - 0xC0000000UL) >> 21) + i] = (FV_FB + (i << 21)) | 0x87;
	}
	xhci_bar_setup();
	if (vd)
		va_move(va_bar5);

	/* control area */
	/* NMI PAUSE HLT IOIO MSR SHUTDOWN */
	V32(V_MISC1) = (1u << 1) | (1u << 23) | (1u << 24) | (1u << 27) | (1u << 28) | (1u << 31);
	if (pause_filter)
		V16(V_PAUSE_FILTER) = 64;       /* exit after 64 PAUSEs, not every one */
	/* VMRUN VMMCALL VMLOAD VMSAVE STGI CLGI SKINIT (#UD), MONITOR, MWAIT */
	V32(V_MISC2) = 0x7F | (1u << 10) | (1u << 11);
	V32(0x008) |= 1u << 14;                 /* #PF: see page_fault() */
	V64(V_IOPM) = (u64)iopm;
	V64(V_MSRPM) = (u64)msrpm;
	V32(V_ASID) = 1;
	V8(V_TLB_CTL) = 1;
	V64(V_NP_ENABLE) = 1;
	V64(V_NCR3) = (u64)npt_pml4;

	/* guest = the caller */
	u16 sel;
	__asm__ volatile("mov %%es, %0" : "=r"(sel)); set_seg(S_ES, sel);
	__asm__ volatile("mov %%cs, %0" : "=r"(sel)); set_seg(S_CS, sel);
	__asm__ volatile("mov %%ss, %0" : "=r"(sel)); set_seg(S_SS, sel);
	__asm__ volatile("mov %%ds, %0" : "=r"(sel)); set_seg(S_DS, sel);
	__asm__ volatile("mov %%fs, %0" : "=r"(sel)); set_seg(S_FS, sel);
	__asm__ volatile("mov %%gs, %0" : "=r"(sel)); set_seg(S_GS, sel);
	if (!V16(S_SS + 2))
		V16(S_SS + 2) = 0x0C92;
	V16(S_TR + 2) = 0x008B;
	V32(S_TR + 4) = 0x67;
	V64(S_TR + 8) = (u64)tss;
	struct __attribute__((packed)) { u16 lim; u64 base; } dt;
	__asm__ volatile("sgdt %0" : "=m"(dt));
	V32(S_GDTR + 4) = dt.lim;
	V64(S_GDTR + 8) = dt.base;
	/* the guest's IDT: the one before ours (saved by hv_enter) */
	extern u8 guest_idtr[10];
	V32(S_IDTR + 4) = *(u16 *)guest_idtr;
	V64(S_IDTR + 8) = *(u64 *)(guest_idtr + 2);
	V8(S_CPL) = 0;
	V64(S_EFER) = rdmsr(0xC0000080);
	u64 cr;
	__asm__ volatile("mov %%cr0, %0" : "=r"(cr)); V64(S_CR0) = cr;
	__asm__ volatile("mov %%cr3, %0" : "=r"(cr)); V64(S_CR3) = cr;
	__asm__ volatile("mov %%cr4, %0" : "=r"(cr)); V64(S_CR4) = cr;
	V64(S_DR7) = 0x400;
	V64(S_DR6) = 0xFFFF0FF0;
	V64(S_RFLAGS) = 2;              /* hv_enter's popfq restores the caller's */
	V64(S_GPAT) = rdmsr(0x277);
	V64(S_RIP) = grip;
	V64(S_RSP) = grsp;
	V64(S_RAX) = 1;

	/*
	 * Host: own GDT and page tables (identity 0-512 GB, both APIC pages present) in
	 * this reserved image, so nothing the guest frees or reuses is ours.
	 */
	struct __attribute__((packed)) { u16 lim; u64 base; } hg = { 23, (u64)gdt };
	__asm__ volatile("lgdt %0" ::"m"(hg));
	__asm__ volatile("pushq $0x08\n\tleaq 1f(%%rip), %%rax\n\tpushq %%rax\n\tlretq\n1:\n\t"
			 "movl $0x10, %%eax\n\tmovl %%eax, %%ds\n\tmovl %%eax, %%es\n\tmovl %%eax, %%ss"
			 ::: "rax", "memory");
	__asm__ volatile("mov %0, %%cr3" ::"r"((u64)host_pml4) : "memory");
	if (fb_moved) {                         /* the new frame buffer starts black */
		volatile u32 *p = (volatile u32 *)FB;
		for (u32 i = 0; i < 1920u * 1080u; i++)
			p[i] = 0;
		char t[48] = "hv: fb moved, memsize ";
		hex_s(t + 22, fb_ms, 4); t[26] = '\n'; t[27] = 0;
		dputs(t);
	}
	u16 cs;
	__asm__ volatile("mov %%cs, %0" : "=r"(cs));
	for (int v = 0; v < 256; v++)
		idt_set(v, hv_fault_entry, cs);
	idt_set(2, hv_nmi_entry, cs);
	idt_set(13, hv_gp_entry, cs);
	struct __attribute__((packed)) { u16 lim; u64 base; } idtr = { sizeof idt - 1, (u64)idt };
	__asm__ volatile("lidt %0" ::"m"(idtr));


	/* dma-test2: Linux's amdgpu stays loaded for the screen, and its interrupt
	 * ring (IH) and that ring's write pointer live in Linux's RAM, which Windows
	 * reuses: every GPU interrupt was a DMA write into Windows' memory. Switch the
	 * IH off as cik_ih_disable_interrupts does (registers BAR5, CIK); the display
	 * engine is untouched. */
	{
		u64 g = (flags & F_GPU_IH_OFF) ? bar_of(1, 0, 5) : 0;
		if (g && pci_rd32(1, 0, 0) != 0xFFFFFFFFu && (pci_rd32(1, 0, 0) & 0xFFFF) == 0x1002) {
			volatile u32 *r = (volatile u32 *)g;
			r[0xF80] &= ~0x101u;    /* IH_RB_CNTL: RB_ENABLE, WPTR_WRITEBACK_ENABLE */
			r[0xF86] &= ~1u;        /* IH_CNTL: ENABLE_INTR */
			r[0xF82] = 0;           /* IH_RB_RPTR */
			r[0xF83] = 0;           /* IH_RB_WPTR */
		}
	}
	start_aps();
	pmc_arm();
	mark(0, 0x0020E020);            /* green: hypervisor running */
	dputs("hv: started\n");
	return 1;
}
