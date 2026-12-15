/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * ps4-uefi-boot: start UEFI (EDK2 Universal Payload) on the PS4 from Linux.
 *
 *   ps4-uefi-boot [--go|--dry] [--vdisk vdisk.bin] stub.bin UniversalPayload.elf [disk.img]
 *
 * vdisk.bin (from ps4-vdisk): Windows' disks on the PS4 drive, for the
 * hypervisor; it goes to crash region + 16 MB with 1 MB of DMA room after it.
 *
 * disk.img (optional, e.g. a FAT32 image with the Windows boot files) stays in
 * ordinary memory held by this program (pages pinned with mlock); the stub
 * gathers it into one block of RAM after the handover, and UEFI makes it a RAM
 * disk and starts \EFI\BOOT\BOOTX64.EFI from it. So the crash region only
 * holds UEFI itself: crashkernel=32M@512M is enough.
 *
 * --hold: after loading, a child keeps the pages pinned and this program
 * returns; the caller (the Windows distro's init) then runs --handover,
 * which stops device DMA and panics; the kernel jumps to the stub.
 *
 * Loads the stub, the payload and a HOB list (memory map, ACPI, screen) as a
 * crash kexec image inside the "Crash kernel" region (boot Linux with
 * crashkernel=32M@512M). The crash path skips device shutdown, so amdgpu
 * leaves the HDMI output running and UEFI can draw on it.
 * --go then makes the kernel panic (out of memory with vm.panic_on_oom=1),
 * which jumps to the stub. In the Multiboot init, exiting PID 1 does the same.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "vdisk.h"

#define KEXEC_ON_CRASH      0x00000001
#define KEXEC_ARCH_X86_64   (62 << 16)

#define OFF_STUB  0x000000
#define OFF_UPL   0x100000
#define OFF_FV    0x200000
#define OFF_HOB   0x7F0000
#define HOB_SIZE  0x010000
#define REGION_MIN 0x1000000
#define OFF_LIST  0x800000     /* copy list for the stub, up to 8 MB */
#define LIST_MAX  0x800000
#define OFF_VDISK 0x1000000    /* vdisk.h: VD_AREA bytes */

#define FB_BASE   0xE1000000ULL      /* VRAM BAR + 16 MB, as in stub.asm */
#define FB_W 1920
#define FB_H 1080

struct kexec_segment { const void *buf; size_t bufsz; uint64_t mem; size_t memsz; };

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } guid_t;
static const guid_t G_EXTRA = {0x15a5baf6, 0x1c91, 0x467d, {0x9d, 0xfb, 0x31, 0x9d, 0x17, 0x8d, 0x4b, 0xb4}};
static const guid_t G_ACPI  = {0x9f9a9506, 0x5597, 0x4515, {0xba, 0xb6, 0x8b, 0xcd, 0xe7, 0x84, 0xba, 0x87}};
static const guid_t G_DISK  = {0x5053342d, 0x5244, 0x4953, {0x4b, 0x2d, 0x50, 0x53, 0x34, 0x2d, 0x57, 0x31}};
static const guid_t G_GFX   = {0x39f62cce, 0x6825, 0x4669, {0xbb, 0x56, 0x54, 0x1a, 0xba, 0x75, 0x3a, 0x07}};

static void die(const char *m) { perror(m); exit(1); }

static uint8_t *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) die(path);
	fseek(f, 0, SEEK_END);
	*len = ftell(f);
	rewind(f);
	uint8_t *b = malloc(*len);
	if (fread(b, 1, *len, f) != *len) die(path);
	fclose(f);
	return b;
}

/* --- HOB list ------------------------------------------------------------ */
static uint8_t hob[HOB_SIZE];
static size_t hob_len;

static void *hob_add(uint16_t type, size_t len)
{
	len = (len + 7) & ~7UL;
	if (hob_len + len + 8 > sizeof(hob)) { fprintf(stderr, "HOB list full\n"); exit(1); }
	uint8_t *h = hob + hob_len;
	memset(h, 0, len);
	*(uint16_t *)h = type;
	*(uint16_t *)(h + 2) = len;
	hob_len += len;
	return h;
}

static void hob_resource(uint32_t type, uint32_t attr, uint64_t start, uint64_t len)
{
	uint8_t *h = hob_add(3, 48);
	*(uint32_t *)(h + 24) = type;
	*(uint32_t *)(h + 28) = attr;
	*(uint64_t *)(h + 32) = start;
	*(uint64_t *)(h + 40) = len;
}

static void hob_alloc(uint64_t base, uint64_t len, uint32_t memtype)
{
	uint8_t *h = hob_add(2, 48);
	*(uint64_t *)(h + 24) = base;
	*(uint64_t *)(h + 32) = len;
	*(uint32_t *)(h + 40) = memtype;
}

static uint8_t *hob_guid(const guid_t *g, size_t datalen)
{
	uint8_t *h = hob_add(4, 24 + datalen);
	memcpy(h + 8, g, 16);
	return h + 24;
}

/* --- system facts -------------------------------------------------------- */
struct range { uint64_t s, e; };

static int iomem(const char *name, int top_only, struct range *out, int max)
{
	FILE *f = fopen("/proc/iomem", "r");
	char line[256];
	int n = 0;
	if (!f) die("/proc/iomem");
	while (fgets(line, sizeof line, f) && n < max) {
		if (top_only && line[0] == ' ')
			continue;
		unsigned long long s, e;
		char *colon = strstr(line, " : ");
		if (!colon || sscanf(line, " %llx-%llx", &s, &e) != 2)
			continue;
		if (strncmp(colon + 3, name, strlen(name)))
			continue;
		out[n].s = s;
		out[n].e = e + 1;
		n++;
	}
	fclose(f);
	return n;
}

static uint64_t find_rsdp(void)
{
	int fd = open("/dev/mem", O_RDONLY);
	if (fd < 0) die("/dev/mem");
	static uint8_t lo[0x20000];
	if (pread(fd, lo, sizeof lo, 0xE0000) != sizeof lo) die("read 0xE0000");
	close(fd);
	for (size_t i = 0; i + 8 <= sizeof lo; i += 16)
		if (!memcmp(lo + i, "RSD PTR ", 8))
			return 0xE0000 + i;
	fprintf(stderr, "no RSDP\n");
	exit(1);
}

/* --- payload ELF --------------------------------------------------------- */
struct upl {
	uint8_t *image; size_t image_len; uint64_t entry;     /* entry relative to image */
	struct { char id[16]; const uint8_t *data; size_t len; } fv[8];
	int nfv;
};

static void load_upl(uint8_t *elf, size_t len, uint64_t base, struct upl *u)
{
	Elf64_Ehdr *eh = (Elf64_Ehdr *)elf;
	if (len < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_machine != EM_X86_64) {
		fprintf(stderr, "not an x86-64 ELF\n");
		exit(1);
	}
	Elf64_Phdr *ph = (Elf64_Phdr *)(elf + eh->e_phoff);
	uint64_t top = 0;
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > top)
			top = ph[i].p_vaddr + ph[i].p_memsz;
	u->image_len = (top + 0xfff) & ~0xfffUL;
	u->image = calloc(1, u->image_len);
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD)
			memcpy(u->image + ph[i].p_vaddr, elf + ph[i].p_offset, ph[i].p_filesz);
	u->entry = eh->e_entry;

	Elf64_Shdr *sh = (Elf64_Shdr *)(elf + eh->e_shoff);
	const char *names = (const char *)elf + sh[eh->e_shstrndx].sh_offset;
	for (int i = 0; i < eh->e_shnum; i++) {
		const char *n = names + sh[i].sh_name;
		if (sh[i].sh_type == SHT_RELA && !strcmp(n, ".rela")) {
			Elf64_Rela *r = (Elf64_Rela *)(elf + sh[i].sh_offset);
			for (size_t k = 0; k < sh[i].sh_size / sizeof *r; k++) {
				if (ELF64_R_TYPE(r[k].r_info) != R_X86_64_RELATIVE) {
					fprintf(stderr, "relocation type %lu not handled\n", ELF64_R_TYPE(r[k].r_info));
					exit(1);
				}
				*(uint64_t *)(u->image + r[k].r_offset) = base + r[k].r_addend;
			}
		}
		if (!strncmp(n, ".upld.", 6) && u->nfv < 8) {
			strncpy(u->fv[u->nfv].id, n + 6, 15);
			u->fv[u->nfv].data = elf + sh[i].sh_offset;
			u->fv[u->nfv].len = sh[i].sh_size;
			u->nfv++;
		}
	}
	/* uefi_fv must be first */
	for (int i = 1; i < u->nfv; i++)
		if (!strcmp(u->fv[i].id, "uefi_fv")) {
			typeof(u->fv[0]) t = u->fv[0]; u->fv[0] = u->fv[i]; u->fv[i] = t;
		}
	if (!u->nfv || strcmp(u->fv[0].id, "uefi_fv")) {
		fprintf(stderr, "no .upld.uefi_fv section\n");
		exit(1);
	}
}

/* --- RAM disk in pinned pages ------------------------------------------- */
struct run { uint64_t src, dst, len; };
static struct run *runs;
static size_t nruns;

static void sysctl(const char *path, const char *v)
{
	int fd = open(path, O_WRONLY);
	if (fd >= 0) {
		if (write(fd, v, strlen(v)) < 0) {}
		close(fd);
	}
}

/* Reads the disk image into pinned pages outside [dst, dst + size) and lists
 * where each piece is and where it goes. */
static void load_disk(const char *path, uint64_t dst, size_t *len_out)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) die(path);
	off_t size = lseek(fd, 0, SEEK_END);
	size_t pages = (size + 4095) / 4096;
	int pm = open("/proc/self/pagemap", O_RDONLY);
	if (pm < 0) die("pagemap");
	runs = malloc(LIST_MAX);
	sysctl("/proc/sys/vm/compact_unevictable_allowed", "0");   /* pinned pages must not move */

	size_t done = 0;
	const size_t CH = 2 << 20;
	while (done < pages) {
		uint8_t *c = mmap(NULL, CH, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (c == MAP_FAILED) die("mmap");
		madvise(c, CH, MADV_NOHUGEPAGE);
		if (mlock(c, CH)) die("mlock");
		for (size_t o = 0; o < CH && done < pages; o += 4096) {
			uint64_t e;
			if (pread(pm, &e, 8, ((uintptr_t)(c + o) / 4096) * 8) != 8 || !(e >> 63)) die("pagemap entry");
			uint64_t phys = (e & ((1ULL << 55) - 1)) * 4096;
			if (!phys) { fprintf(stderr, "pagemap gives no addresses (not root?)\n"); exit(1); }
			if (phys >= dst && phys < dst + pages * 4096)
				continue;                     /* inside the destination: keep it unused */
			if (pread(fd, c + o, 4096, done * 4096) < 0) die(path);
			uint64_t to = dst + done * 4096;
			struct run *r = nruns ? &runs[nruns - 1] : NULL;
			if (r && r->src + r->len == phys && r->dst + r->len == to)
				r->len += 4096;
			else {
				if ((nruns + 1) * sizeof *runs > LIST_MAX) { fprintf(stderr, "RAM disk too scattered\n"); exit(1); }
				runs[nruns++] = (struct run){phys, to, 4096};
			}
			done++;
		}
	}
	close(pm);
	close(fd);
	*len_out = size;
}

/*
 * Devices Linux leaves running keep writing into RAM (network and USB
 * receive rings) after the handover, over memory UEFI and Windows then use:
 * Windows' boot manager found its saved UEFI table pointer overwritten.
 * Let their drivers stop them cleanly (unbind). Turning off bus mastering
 * instead made the controllers fail and the PS4 powered off seconds later.
 * The GPU, its HDMI audio and the disk stay as they are.
 */
static void quiesce(void)
{
	/* sky2 is the Aeolia/Belize network, mts the Baikal one (same receive ring problem).
	 * USB last: the PS4 kernel oopses while freeing its IRQs (ps4sb_free_irqs),
	 * and with panic_on_oops set (go_panic) that oops is the handover */
	static const char *drivers[] = { "sky2", "mts", "sdhci-pci", "xhci_aeolia" };
	for (unsigned i = 0; i < sizeof drivers / sizeof *drivers; i++) {
		char dir[160];
		snprintf(dir, sizeof dir, "/sys/bus/pci/drivers/%s", drivers[i]);
		DIR *d = opendir(dir);
		struct dirent *e;
		int tries = 0;
		if (!d) continue;
		while ((e = readdir(d)) && tries++ < 16) {
			if (!strchr(e->d_name, ':')) continue;    /* devices are 0000:00:14.x */
			char path[200];
			snprintf(path, sizeof path, "%s/unbind", dir);
			int fd = open(path, O_WRONLY);
			if (fd >= 0) {
				write(fd, e->d_name, strlen(e->d_name));
				close(fd);
			}
			rewinddir(d);
		}
		closedir(d);
	}
}

/* Run the handover on the boot CPU (APIC ID 0). The kernel's crash path starts
 * the stub on the CPU that panics, and the hypervisor then starts the others
 * with INIT/SIPI. APIC 0 carries the BSP flag: on INIT it resets instead of
 * waiting for a SIPI, so it could never join Windows (7 CPUs). On APIC 0
 * ourselves, all 7 others are plain APs: Windows gets 8. */
static void pin_boot_cpu(void)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	char line[256];
	long cpu = 0, want = -1;
	if (f) {
		while (fgets(line, sizeof line, f)) {
			if (!strncmp(line, "processor", 9) && strchr(line, ':'))
				cpu = strtol(strchr(line, ':') + 1, NULL, 10);
			else if (!strncmp(line, "apicid", 6) && strchr(line, ':') &&
			         strtol(strchr(line, ':') + 1, NULL, 10) == 0) {
				want = cpu;
				break;
			}
		}
		fclose(f);
	}
	if (want < 0)
		want = 0;
	uint64_t mask[16] = {0};
	mask[want / 64] = 1ULL << (want % 64);
	if (syscall(SYS_sched_setaffinity, 0, sizeof mask, mask))
		fprintf(stderr, "handover: cannot pin to cpu %ld\n", want);
	syscall(SYS_sched_yield);
	unsigned now = ~0u;
	syscall(SYS_getcpu, &now, NULL, NULL);
	fprintf(stderr, "handover: on cpu %u (boot CPU = cpu %ld)\n", now, want);
}

static void go_panic(void)
{
	pin_boot_cpu();
	sync();
	mlockall(MCL_CURRENT | MCL_FUTURE);
	sysctl("/proc/sys/kernel/panic_on_oops", "1");
	sysctl("/proc/sys/vm/panic_on_oom", "2");   /* 2: also inside a cgroup limit (webOS) */
	quiesce();
	/* the distro's init: PID 1 ending panics at once */
	if (getpid() == 1) exit(0);
	/* straight to the crash path; out of memory if there is no sysrq */
	int sr = open("/proc/sysrq-trigger", O_WRONLY);
	if (sr >= 0) write(sr, "c", 1);
	for (;;) {
		char *p = mmap(NULL, 64 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED) continue;
		for (size_t i = 0; i < (64 << 20); i += 4096) p[i] = 1;
	}
}

int main(int argc, char **argv)
{
	int go = 0, dry = 0, hold = 0;
	if (argc > 1 && !strcmp(argv[1], "--handover")) go_panic();   /* after --hold */
	if (argc > 1 && !strcmp(argv[1], "--go")) { go = 1; argv++; argc--; }
	if (argc > 1 && !strcmp(argv[1], "--hold")) { hold = 1; argv++; argc--; }
	if (argc > 1 && !strcmp(argv[1], "--dry")) { dry = 1; argv++; argc--; }   /* check only, writes hobs.bin */
	const char *vdisk = NULL;
	if (argc > 2 && !strcmp(argv[1], "--vdisk")) { vdisk = argv[2]; argv += 2; argc -= 2; }
	if (argc != 3 && argc != 4) {
		fprintf(stderr, "usage: %s [--go|--hold|--dry] [--vdisk vdisk.bin] stub.bin UniversalPayload.elf [disk.img]\n", argv[0]);
		return 2;
	}

	struct range crash[1], ram[32];
	if (dry) {
		crash[0].s = 0x20000000;
		crash[0].e = 0x28000000;
	} else if (iomem("Crash kernel", 0, crash, 1) != 1) {
		fprintf(stderr, "no crash kernel region: boot Linux with crashkernel=32M@512M\n");
		return 1;
	}
	uint64_t R = crash[0].s;
	if (crash[0].e - R < REGION_MIN) { fprintf(stderr, "crash region too small\n"); return 1; }
	size_t vd_len = 0;
	uint8_t *vd = NULL;
	if (vdisk) {
		vd = slurp(vdisk, &vd_len);
		struct vd_cfg *c = (struct vd_cfg *)vd;
		if (vd_len < sizeof *c || c->magic != VD_MAGIC || c->version != VD_VERSION || vd_len > VD_CFG_MAX) {
			fprintf(stderr, "%s: not a vdisk map (or too big)\n", vdisk);
			return 1;
		}
		if (crash[0].e - R < OFF_VDISK + VD_AREA) { fprintf(stderr, "crash region too small for the disks: crashkernel=32M@512M\n"); return 1; }
	}
	int nram = iomem("System RAM", 1, ram, 32);

	size_t stub_len, elf_len;
	uint8_t *stub = slurp(argv[1], &stub_len);
	uint8_t *elf = slurp(argv[2], &elf_len);
	/* The RAM disk's final place: the largest RAM range, away from the crash region. */
	size_t disk_len = 0;
	uint64_t disk_at = 0;
	int disk = argc == 4;
	if (disk) {
		uint64_t best = 0;
		for (int i = 0; i < nram; i++) {
			uint64_t s0 = (ram[i].s + 0x1fffff) & ~0x1fffffULL, e0 = ram[i].e;
			if (s0 < crash[0].e && e0 > R)       /* skip ranges holding the crash region */
				continue;
			if (e0 > s0 && e0 - s0 > best) { best = e0 - s0; disk_at = s0; }
		}
		struct stat st;
		if (stat(argv[3], &st)) die(argv[3]);
		if (!disk_at || (uint64_t)st.st_size > best) { fprintf(stderr, "no room for the RAM disk\n"); return 1; }
		/* At the top of that range, not its bottom: the GPU's interrupt ring and
		 * its write pointer, left running by Linux, sit just above 6 GB
		 * (0x184118000, 0x184A10000 on v28) and kept writing into Setup's
		 * boot.wim there (CACHE_MANAGER while copying, 22H2). */
		{
			uint64_t sz = ((uint64_t)st.st_size + 0x1fffff) & ~0x1fffffULL, top = disk_at + best;
			uint64_t at = (top - sz) & ~0x1fffffULL;
			const uint64_t gs = 0x184000000ULL, ge = 0x185000000ULL;
			/* v41: just above that hole, next to v39's place (0x180000000, which
			 * reached Setup); the top of RAM (v40, 0x24DE00000) froze 22H2 at the logo. */
			if (disk_at <= ge && ge + sz <= top)
				disk_at = ge;
			else if (at >= disk_at && !(at < ge && at + sz > gs))
				disk_at = at;
		}
		if (!dry)
			load_disk(argv[3], disk_at, &disk_len);
		else
			disk_len = st.st_size;
	}
	struct upl u = {0};
	load_upl(elf, elf_len, R + OFF_UPL, &u);
	if (stub_len > OFF_UPL || u.image_len > OFF_FV - OFF_UPL) { fprintf(stderr, "stub/payload too big\n"); return 1; }

	/* FVs one after another from OFF_FV */
	uint64_t fv_at[8], at = R + OFF_FV;
	for (int i = 0; i < u.nfv; i++) {
		fv_at[i] = at;
		at += (u.fv[i].len + 0xfff) & ~0xfffUL;
	}
	if (at > R + OFF_HOB) { fprintf(stderr, "FVs too big\n"); return 1; }

	/* HOB list */
	uint64_t hob_base = R + OFF_HOB;
	uint8_t *phit = hob_add(1, 56);
	*(uint32_t *)(phit + 8) = 9;                         /* EFI_HOB_HANDOFF_TABLE_VERSION */
	*(uint32_t *)(phit + 12) = 0;                        /* BOOT_WITH_FULL_CONFIGURATION */
	uint8_t *cpu = hob_add(6, 16);
	cpu[8] = 40;                                         /* physical address bits */
	cpu[9] = 16;
	const uint32_t RAM_ATTR = 0x07 | 0x400 | 0x800 | 0x1000 | 0x2000;
	for (int i = 0; i < nram; i++)
		hob_resource(0 /* system memory */, RAM_ATTR, ram[i].s, ram[i].e - ram[i].s);
	hob_resource(1 /* MMIO */, 0x07 | 0x400, 0x80000000ULL, 0x7C000000ULL);   /* PCI MMIO */
	hob_resource(5 /* reserved */, 0x07 | 0x400, 0x100000000ULL, 0x80000000ULL); /* VRAM */
	/* our own pieces stay put until UEFI is done with them */
	/* the stub stays: it holds the hypervisor that serves Windows' timer */
	hob_alloc(R, OFF_UPL, 0 /* EfiReservedMemoryType */);
	hob_alloc(R + OFF_UPL, OFF_HOB - OFF_UPL, 4 /* EfiBootServicesData */);
	if (vd)
		hob_alloc(R + OFF_VDISK, VD_AREA, 0 /* EfiReservedMemoryType: the hypervisor's */);
	if (disk) {
		hob_alloc(disk_at, (disk_len + 0xfff) & ~0xfffUL, 4);
		uint64_t *dd = (uint64_t *)hob_guid(&G_DISK, 16);
		dd[0] = disk_at;
		dd[1] = disk_len;
	}

	uint8_t *ex = hob_guid(&G_EXTRA, 8 + 32 * u.nfv);
	ex[0] = 1;
	*(uint16_t *)(ex + 2) = 8 + 32 * u.nfv;
	*(uint32_t *)(ex + 4) = u.nfv;
	for (int i = 0; i < u.nfv; i++) {
		uint8_t *e = ex + 8 + 32 * i;
		memcpy(e, u.fv[i].id, 16);
		*(uint64_t *)(e + 16) = fv_at[i];
		*(uint64_t *)(e + 24) = u.fv[i].len;
	}
	uint8_t *acpi = hob_guid(&G_ACPI, 12);
	acpi[0] = 1;
	*(uint16_t *)(acpi + 2) = 12;
	uint64_t rsdp = find_rsdp();
	memcpy(acpi + 4, &rsdp, 8);
	uint8_t *gfx = hob_guid(&G_GFX, 48);
	/* split GPU (hv F_SPLIT_GPU 524288): the screen belongs to the fake VGA 00:03.0,
	 * whose BAR0 (0xF6000000) the hypervisor maps onto the same frame buffer */
	*(uint64_t *)gfx = (getenv("HV_FLAGS") && (strtoull(getenv("HV_FLAGS"), NULL, 0) & 524288)) ? 0xF6000000ULL : FB_BASE;
	*(uint32_t *)(gfx + 8) = FB_W * FB_H * 4;
	uint32_t *mode = (uint32_t *)(gfx + 12);
	mode[0] = 0;          /* version */
	mode[1] = FB_W;
	mode[2] = FB_H;
	mode[3] = 1;          /* PixelBlueGreenRedReserved8BitPerColor */
	mode[8] = FB_W;       /* pixels per scan line */
	hob_add(0xFFFF, 8);

	uint64_t end = hob_base + hob_len;
	*(uint64_t *)(phit + 16) = hob_base + HOB_SIZE;      /* EfiMemoryTop */
	*(uint64_t *)(phit + 24) = hob_base;                 /* EfiMemoryBottom */
	*(uint64_t *)(phit + 32) = hob_base + HOB_SIZE;      /* EfiFreeMemoryTop */
	*(uint64_t *)(phit + 40) = end;                      /* EfiFreeMemoryBottom */
	*(uint64_t *)(phit + 48) = end - 8;                  /* EfiEndOfHobList */

	/* stub parameters */
	*(uint64_t *)(stub + 8) = hob_base;
	*(uint64_t *)(stub + 16) = R + OFF_UPL + u.entry;
	*(uint64_t *)(stub + 32) = R + OFF_LIST;
	*(uint64_t *)(stub + 40) = nruns;
	if (vd) {
		*(uint64_t *)(stub + 96) = R + OFF_VDISK;
		*(uint64_t *)(stub + 104) = R + OFF_VDISK + VD_DMA_OFF;
	}
	/* hypervisor flags (hv.c F_*), e.g. 8192 = one CPU only */
	if (getenv("HV_FLAGS"))
		*(uint64_t *)(stub + 64) = strtoull(getenv("HV_FLAGS"), NULL, 0);
	{	/* v43: the PS4's WiFi for Windows (hv wifi.c): +112 SSID length, SSID, password length, password */
		const char *ss = getenv("HV_WIFI_SSID"), *pw = getenv("HV_WIFI_PASS");
		size_t sl = ss ? strlen(ss) : 0, pl = pw ? strlen(pw) : 0;
		if (sl && sl <= 32 && pl <= 63) {
			uint8_t *w = (uint8_t *)stub + 112;
			memset(w, 0, 128);
			w[0] = (uint8_t)sl;
			memcpy(w + 1, ss, sl);
			w[33] = (uint8_t)pl;
			memcpy(w + 34, pw, pl);
		}
	}
	/* clock chip (CMOS RTC) values the hypervisor answers with: now, UTC, BCD */
	{
		time_t t = time(NULL);
		struct tm tm;
		gmtime_r(&t, &tm);
#define BCD(v) ((uint8_t)((((v) / 10) << 4) | ((v) % 10)))
		uint8_t *rtc = stub + 48;
		rtc[0] = BCD(tm.tm_sec); rtc[1] = BCD(tm.tm_min); rtc[2] = BCD(tm.tm_hour);
		rtc[3] = BCD(tm.tm_mday); rtc[4] = BCD(tm.tm_mon + 1); rtc[5] = BCD(tm.tm_year % 100);
		rtc[6] = BCD((tm.tm_year + 1900) / 100); rtc[7] = (uint8_t)(tm.tm_wday + 1);
#undef BCD
	}

	struct kexec_segment seg[16];
	int n = 0;
	seg[n++] = (struct kexec_segment){stub, stub_len, R + OFF_STUB, (stub_len + 0xfff) & ~0xfffUL};
	seg[n++] = (struct kexec_segment){u.image, u.image_len, R + OFF_UPL, u.image_len};
	for (int i = 0; i < u.nfv; i++)
		seg[n++] = (struct kexec_segment){u.fv[i].data, u.fv[i].len, fv_at[i], (u.fv[i].len + 0xfff) & ~0xfffUL};
	seg[n++] = (struct kexec_segment){hob, HOB_SIZE, hob_base, HOB_SIZE};
	if (vd)
		seg[n++] = (struct kexec_segment){vd, vd_len, R + OFF_VDISK, (vd_len + 0xfff) & ~0xfffUL};
	if (nruns) {
		size_t lb = nruns * sizeof *runs;
		seg[n++] = (struct kexec_segment){runs, lb, R + OFF_LIST, (lb + 0xfff) & ~0xfffUL};
	}

	printf("crash region %#lx-%#lx, RSDP %#lx, %d RAM ranges\n", R, crash[0].e, rsdp, nram);
	printf("entry %#lx, payload %#lx (+%#lx)\n", R, R + OFF_UPL, u.entry);
	for (int i = 0; i < u.nfv; i++)
		printf("fv %-8s %#lx %#zx\n", u.fv[i].id, fv_at[i], u.fv[i].len);
	printf("HOBs %#lx (%zu bytes)\n", hob_base, hob_len);
	if (vd)
		printf("vdisk %#lx (%zu bytes), DMA %#lx\n", R + OFF_VDISK, vd_len, R + OFF_VDISK + VD_DMA_OFF);
	if (disk)
		printf("disk %#lx (%zu MB, %zu pieces)\n", disk_at, disk_len >> 20, nruns);

	if (dry) {
		FILE *f = fopen("hobs.bin", "wb");
		fwrite(hob, 1, hob_len, f);
		fclose(f);
		f = fopen("image.bin", "wb");
		fwrite(u.image, 1, u.image_len, f);
		fclose(f);
		printf("dry run: wrote hobs.bin and image.bin\n");
		return 0;
	}
	if (syscall(SYS_kexec_load, R + OFF_STUB, n, seg, KEXEC_ON_CRASH | KEXEC_ARCH_X86_64)) die("kexec_load");
	printf("loaded\n");
	if (go)
		go_panic();
	if (hold && fork() == 0) {
		/* keep the pinned pages until the handover */
		setsid();
		for (;;)
			pause();
	}
	return 0;
}
