/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/*
 * wifi.c (v43): the PS4's own WiFi chip, a Marvell 88W8897 on the SD host
 * (00:14.3), driven by the hypervisor and shown to Windows as an Intel
 * 82540EM network card (e1000, Windows' own driver) at 00:14.5.
 *
 * Linux (mwifiex_sdio) left the chip with its firmware running (status 0xFEDC)
 * and the SD host clocked, so no firmware download: SDIO "new mode" commands
 * through the command port, data through ports 0..31 (the mwifiex protocol,
 * written here from its description). WPA2-PSK (CCMP) with our own 4-way and
 * group key handshakes; open networks too. The network name and password come
 * from /user/home/windows-wifi.txt (two lines) through the stub (+112).
 *
 * Polled, no interrupts from the chip: wf_poll() runs on the hypervisor's exits.
 * Rows 56/57 on the screen: state | errors << 8 | last command result << 16,
 * frames received (16 bits) | frames sent << 16.
 */

typedef long s64;

static void *memmove(void *d, const void *s, u64 n)
{
	u8 *a = d;
	const u8 *b = s;
	if (a < b)
		for (u64 i = 0; i < n; i++) a[i] = b[i];
	else
		for (u64 i = n; i--;) a[i] = b[i];
	return d;
}

static int memcmp(const void *x, const void *y, u64 n)
{
	const u8 *a = x, *b = y;
	for (u64 i = 0; i < n; i++)
		if (a[i] != b[i])
			return a[i] - b[i];
	return 0;
}

/* ---- SHA-1, HMAC, PBKDF2, PRF, AES ---------------------------------------- */

struct sha1 { u32 h[5]; u64 n; u8 b[64]; };

static u32 rol32(u32 x, int r) { return x << r | x >> (32 - r); }

static void sha1_block(struct sha1 *s, const u8 *p)
{
	u32 w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
	for (int i = 0; i < 16; i++)
		w[i] = (u32)p[4 * i] << 24 | (u32)p[4 * i + 1] << 16 | (u32)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (int i = 16; i < 80; i++)
		w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	for (int i = 0; i < 80; i++) {
		u32 f, k;
		if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
		else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
		else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
		else { f = b ^ c ^ d; k = 0xCA62C1D6; }
		u32 t = rol32(a, 5) + f + e + k + w[i];
		e = d; d = c; c = rol32(b, 30); b = a; a = t;
	}
	s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
	s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
	s->n = 0;
}

static void sha1_add(struct sha1 *s, const u8 *p, u32 len)
{
	while (len--) {
		s->b[s->n++ & 63] = *p++;
		if (!(s->n & 63))
			sha1_block(s, s->b);
	}
}

static void sha1_end(struct sha1 *s, u8 *out)
{
	u64 bits = s->n * 8;
	u8 z = 0x80;
	sha1_add(s, &z, 1);
	z = 0;
	while ((s->n & 63) != 56)
		sha1_add(s, &z, 1);
	for (int i = 7; i >= 0; i--) {
		u8 c = (u8)(bits >> (i * 8));
		sha1_add(s, &c, 1);
	}
	for (int i = 0; i < 20; i++)
		out[i] = (u8)(s->h[i / 4] >> (24 - 8 * (i & 3)));
}

/* HMAC-SHA1 over up to three pieces */
static void hmac_sha1(const u8 *key, u32 klen, const u8 *a, u32 al, const u8 *b, u32 bl, const u8 *c, u32 cl, u8 *out)
{
	u8 k[64], pad[64], ih[20];
	struct sha1 s;
	memset(k, 0, 64);
	if (klen > 64) {
		sha1_init(&s); sha1_add(&s, key, klen); sha1_end(&s, k);
	} else
		memcpy(k, key, klen);
	for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
	sha1_init(&s); sha1_add(&s, pad, 64);
	if (al) sha1_add(&s, a, al);
	if (bl) sha1_add(&s, b, bl);
	if (cl) sha1_add(&s, c, cl);
	sha1_end(&s, ih);
	for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5C;
	sha1_init(&s); sha1_add(&s, pad, 64); sha1_add(&s, ih, 20); sha1_end(&s, out);
}

/* WPA PSK: PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32) */
static void wpa_pmk(const u8 *pass, u32 pl, const u8 *ssid, u32 sl, u8 *pmk)
{
	for (u32 blk = 1; blk <= 2; blk++) {
		u8 cnt[4] = { 0, 0, 0, (u8)blk }, u[20], t[20];
		hmac_sha1(pass, pl, ssid, sl, cnt, 4, 0, 0, u);
		memcpy(t, u, 20);
		for (int i = 1; i < 4096; i++) {
			hmac_sha1(pass, pl, u, 20, 0, 0, 0, 0, u);
			for (int j = 0; j < 20; j++) t[j] ^= u[j];
		}
		memcpy(pmk + (blk - 1) * 20, t, blk == 1 ? 20 : 12);
	}
}

/* AES-128 encrypt / decrypt (one block), with aeskey.c's S-box and key schedule */
static u8 aes_inv[256];
static void aes_tables(void)
{
	if (aes_sbox[0] != 0x63)
		aes_sbox_init();
	for (int i = 0; i < 256; i++)
		aes_inv[aes_sbox[i]] = (u8)i;
}


static void aes_dec(const u8 *w, u8 *s)
{
	for (int i = 0; i < 16; i++) s[i] ^= w[160 + i];
	for (int r = 9; r >= 0; r--) {
		u8 t[16];
		for (int i = 0; i < 16; i++)            /* InvShiftRows + InvSubBytes */
			t[(i + 4 * (i & 3)) & 15] = aes_inv[s[i]];
		for (int i = 0; i < 16; i++) t[i] ^= w[16 * r + i];
		if (r > 0)
			for (int c = 0; c < 4; c++) {
				u8 *q = t + 4 * c, a[4] = { q[0], q[1], q[2], q[3] };
				for (int j = 0; j < 4; j++)
					q[j] = gf_mul(a[j], 14) ^ gf_mul(a[(j + 1) & 3], 11) ^ gf_mul(a[(j + 2) & 3], 13) ^ gf_mul(a[(j + 3) & 3], 9);
			}
		memcpy(s, t, 16);
	}
}

/* RFC 3394 key unwrap: n 64-bit blocks of cipher (+8) -> plain; 0 when the check holds */
static int aes_unwrap(const u8 *kek, const u8 *in, u32 len, u8 *out)
{
	u8 w[176], a[8], b[16];
	u32 n = len / 8 - 1;
	if (len < 24 || (len & 7) || n > 64)
		return -1;
	aes128_expand(kek, w);
	memcpy(a, in, 8);
	memcpy(out, in + 8, n * 8);
	for (int j = 5; j >= 0; j--)
		for (u32 i = n; i >= 1; i--) {
			u64 t = (u64)n * j + i;
			memcpy(b, a, 8);
			for (int k = 0; k < 8; k++) b[7 - k] ^= (u8)(t >> (8 * k));
			memcpy(b + 8, out + (i - 1) * 8, 8);
			aes_dec(w, b);
			memcpy(a, b, 8);
			memcpy(out + (i - 1) * 8, b + 8, 8);
		}
	for (int i = 0; i < 8; i++)
		if (a[i] != 0xA6)
			return -1;
	return 0;
}

static void get_random(u8 *p, u32 n)
{
	static u64 x;
	for (u32 i = 0; i < n; i++) {
		x ^= rdtsc() * 0x9E3779B97F4A7C15ULL;
		x ^= x >> 29;
		x *= 0xBF58476D1CE4E5B9ULL;
		p[i] = (u8)(x >> 32);
	}
}

/* ---- SDIO (CMD52, CMD53) on the SD host ------------------------------------ */

static int sd_wr52(u32 fn, u32 addr, u32 v)
{
	u32 r;
	if (sd_cmd(52, 1u << 31 | fn << 28 | addr << 9 | (v & 0xFF), 0x1A, &r))
		return -1;
	return (r & 0xCB00) ? -2 : 0;
}

static u32 wf_dbg, wf_last_cmd, wf_last_n;
static u16 wf_cmd_wait;

/* the chip does not set the command-port status bit here: its length register says a packet waits.
   The length stays after a read, so it counts as new only while a command waits or when it changed. */
static int wf_cmd_pending(u32 st, u32 n)
{
	if (n <= 4)
		return 0;
	return (st & 0x40) || wf_cmd_wait || n != wf_last_n;
}

static void wf_cmd_consumed(u32 n)
{
	wf_last_n = n;
	sd_wr52(1, 0xB4, 0);                    /* clear the length, if the chip lets us */
	sd_wr52(1, 0xB5, 0);
}
static u32 wf_sd_errs, wf_fail_st, wf_fail_pt, wf_busw;
static void sd_reset_lines(void)
{
	SDR8(0x2F) = 6;                         /* reset the command and data lines */
	for (int i = 0; i < 100000 && (SDR8(0x2F) & 6); i++)
		__asm__ volatile("pause");
}

/* CMD53 on function 1, fixed address: len a multiple of 256 (block mode) or up to 512 (bytes, a multiple of 4) */
static int sd_cmd53(int wr, u32 addr, u8 *buf, u32 len)
{
	int blk = len > 256 && !(len & 255);   /* up to 256 bytes in byte mode, as Linux's SDIO core */
	u32 bsz = blk ? 256 : len, nb = blk ? len / 256 : 1;
	if (!blk && len > 512)
		return -1;
	u64 t0 = rdtsc();
	wf_fail_pt = 1;
	while (SDR32(0x24) & 3)                 /* command and data inhibit */
		if (rdtsc() - t0 > tsc_hz / 100)
			goto fail;
	SDR32(0x30) = 0xFFFFFFFF;
	SDR16(0x04) = (u16)(bsz & 0xFFF);
	SDR16(0x06) = (u16)nb;
	SDR32(0x08) = (wr ? 1u << 31 : 0) | 1u << 28 | (blk ? 1u << 27 : 0) | (addr & 0x1FFFF) << 9 | ((blk ? nb : len) & 0x1FF);
	SDR16(0x0C) = (u16)((wr ? 0 : 0x10) | 2 | (nb > 1 ? 0x20 : 0));
	SDR16(0x0E) = 53 << 8 | 0x3A;
	t0 = rdtsc();
	wf_fail_pt = 2;
	for (;;) {
		u32 st = SDR32(0x30);
		if (st & 0x8000)
			goto fail;
		if (st & 1)
			break;
		if (rdtsc() - t0 > tsc_hz / 100)
			goto fail;
	}
	SDR32(0x30) = 1;
	wf_fail_pt = 3;
	if (SDR32(0x10) & 0xCB00)
		goto fail;
	wf_fail_pt = 4;
	for (u32 k = 0; k < nb; k++) {
		u32 want = wr ? 0x10 : 0x20;
		t0 = rdtsc();
		for (;;) {
			u32 st = SDR32(0x30);
			if (st & 0x8000)
				goto fail;
			if (st & want)
				break;
			if (rdtsc() - t0 > tsc_hz / 100)
				goto fail;
		}
		SDR32(0x30) = want;
		wf_fail_pt = 5;
		u32 *p = (u32 *)(buf + k * bsz);
		for (u32 i = 0; i < bsz / 4; i++) {
			if (wr)
				SDR32(0x20) = p[i];
			else
				p[i] = SDR32(0x20);
		}
	}
	wf_fail_pt = 6;
	t0 = rdtsc();
	for (;;) {
		u32 st = SDR32(0x30);
		if (st & 0x8000)
			goto fail;
		if (st & 2)
			break;
		if (rdtsc() - t0 > tsc_hz / 100)
			goto fail;
	}
	SDR32(0x30) = 2;
	return 0;
fail:
	wf_sd_errs++;
	wf_fail_st = SDR32(0x30);
	SDR32(0x30) = 0xFFFFFFFF;
	sd_reset_lines();
	return -1;
}

/* ---- the chip: mwifiex over SDIO ------------------------------------------ */

#define WF_MEM_PORT 0x10000
#define WF_CMD_PORT (WF_MEM_PORT | 0x8000)
#define WF_REGS     184
#define TXPD        20       /* struct txpd */

enum { WS_OFF, WS_FAIL, WS_IDLE, WS_SCAN, WS_ASSOC, WS_4WAY, WS_UP, WS_WAIT };

static int wf_cfg, wf_state, wf_scan_part, wf_up;
static u8 wf_ssid[32], wf_ssid_len, wf_pass[64], wf_pass_len, wf_pmk[32];
static u8 wf_mac[6], wf_regs[WF_REGS] __attribute__((aligned(8)));
static u32 wf_wr_bitmap, wf_end_port = 32, wf_wr_port;
static u16 wf_seq, wf_cmd_wait, wf_last_result;
static u64 wf_cmd_t0, wf_wait_until, wf_last_poll;
static u32 wf_errs, wf_rx_frames, wf_tx_frames;
static u8 wf_buf[4096] __attribute__((aligned(8)));     /* one SDIO transfer */

/* the network chosen from the scan */
static struct {
	int found;
	u8 bssid[6], chan, band, rssi;
	u16 cap, bcn;
	u8 rates[16], nrates;
	u8 rsn[64], rsn_len;            /* the AP's RSN IE body */
	u8 gcipher;                     /* 4 CCMP, 2 TKIP */
} wf_bss, wf_cand;

/* WPA */
static u8 wf_ie[24], wf_ie_len;         /* our RSN IE (with its header) */
static u8 wf_anonce[32], wf_snonce[32], wf_ptk[48];
static int wf_secure, wf_gtk_set;

static void e1k_link(int up);
static void e1k_rx(const u8 *frame, u32 len);

static int wf_read_regs(void)
{
	return sd_cmd53(0, 0, wf_regs, WF_REGS);
}

/* send a packet (SDIO header added here): type 0 data (to a data port), 1 command */
static int wf_send(u32 type, const u8 *p, u32 len)
{
	u32 total = len + 4, padded = (total + 255) & ~255u;
	if (padded > sizeof wf_buf)
		return -1;
	u32 addr;
	if (type == 1)
		addr = WF_CMD_PORT;
	else {
		u32 port = wf_wr_port, k;
		for (k = 0; k < wf_end_port && !(wf_wr_bitmap & 1u << port); k++)
			port = (port + 1) % wf_end_port;
		if (k == wf_end_port)
			return 1;               /* no free port now */
		wf_wr_bitmap &= ~(1u << port);
		wf_wr_port = (port + 1) % wf_end_port;
		addr = WF_MEM_PORT + port;
	}
	wf_buf[0] = (u8)total; wf_buf[1] = (u8)(total >> 8);
	wf_buf[2] = (u8)type; wf_buf[3] = 0;
	memcpy(wf_buf + 4, p, len);
	memset(wf_buf + total, 0, padded - total);
	if (sd_cmd53(1, addr, wf_buf, padded)) {
		wf_errs++;
		return -1;
	}
	return 0;
}

static u8 wf_cbuf[1024];
static int wf_cmd(u16 cmd, const u8 *body, u32 blen)
{
	if (8 + blen > sizeof wf_cbuf)
		return -1;
	u16 size = (u16)(8 + blen);
	wf_seq++;
	wf_cbuf[0] = (u8)cmd; wf_cbuf[1] = (u8)(cmd >> 8);
	wf_cbuf[2] = (u8)size; wf_cbuf[3] = (u8)(size >> 8);
	wf_cbuf[4] = (u8)wf_seq; wf_cbuf[5] = (u8)(wf_seq >> 8);
	wf_cbuf[6] = 0; wf_cbuf[7] = 0;
	memcpy(wf_cbuf + 8, body, blen);
	if (wf_send(1, wf_cbuf, size))
		return -1;
	wf_cmd_wait = cmd;
	wf_last_cmd = cmd;
	wf_cmd_t0 = rdtsc();
	return 0;
}

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static void put16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

/* wait for one command's answer (start only): reads the command port; data and events in the meantime are handled */
static void wf_handle_packet(u8 *p, u32 len);
static int wf_sync(u16 cmd, const u8 *body, u32 blen, u8 *resp, u32 rmax)
{
	if (wf_cmd(cmd, body, blen))
		return -1;
	u64 t0 = rdtsc();
	while (rdtsc() - t0 < 2 * tsc_hz) {
		udelay(200);
		if (wf_read_regs())                 /* the status is read (and cleared) with the registers, as mwifiex does */
			continue;
		u32 st = wf_regs[3];
		u32 n = wf_regs[0xB4] | wf_regs[0xB5] << 8;
		{
			u32 pr = 0, ip = 0;
			sd_rd52(1, 0x50, &pr);          /* card status: IO ready 8, upload ready 2, download ready 1 */
			sd_rd52(0, 5, &ip);             /* CCCR interrupt pending */
			wf_dbg = (st & 0xFF) | (n & 0xFF) << 8 | (pr & 0xFF) << 16 | (ip & 0xFF) << 24;
		}
		if (wf_cmd_pending(st, n)) {
			u32 rd = (n + 255) & ~255u;
			if (rd <= sizeof wf_buf && !sd_cmd53(0, WF_CMD_PORT, wf_buf, rd)) {
				u32 type = le16(wf_buf + 2);
				wf_cmd_consumed(n);
				if (type == 1 && le16(wf_buf + 4) == (cmd | 0x8000) && le16(wf_buf + 8) == wf_seq) {
					u32 l = le16(wf_buf) - 4;
					if (l > rmax) l = rmax;
					memcpy(resp, wf_buf + 4, l);
					wf_cmd_wait = 0;
					return (int)le16(wf_buf + 10);
				}
			}
		}
		if (st & 2) {
			wf_wr_bitmap = wf_regs[8] | wf_regs[9] << 8 | (u32)wf_regs[10] << 16 | (u32)wf_regs[11] << 24;
		}
	}
	wf_cmd_wait = 0;
	return -2;
}

/* ---- WPA2 handshakes -------------------------------------------------------- */

static void wf_rsn_ie(void)
{
	static const u8 ie[] = { 0x30, 0x14, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 4, 1, 0, 0x00, 0x0F, 0xAC, 2, 0, 0 };
	memcpy(wf_ie, ie, sizeof ie);
	wf_ie[7] = wf_bss.gcipher;
	wf_ie_len = sizeof ie;
}

static void wf_install_key(const u8 *mac, int group, int idx, const u8 *key, int klen, const u8 *rsc)
{
	u8 b[2 + 4 + 52];
	memset(b, 0, sizeof b);
	put16(b, 1);                            /* HostCmd_ACT_GEN_SET */
	put16(b + 2, 0x100 + 156);              /* TLV_TYPE_KEY_PARAM_V2 */
	put16(b + 4, 52);
	memcpy(b + 6, mac, 6);
	b[12] = (u8)idx;
	b[13] = klen == 32 ? 1 : 2;             /* TKIP, AES */
	u16 info = 4;                           /* KEY_ENABLED */
	info |= group ? (1 | 32) : (2 | 16 | 32);
	if (!wf_gtk_set)
		info |= 8;
	put16(b + 14, info);
	if (rsc)
		memcpy(b + 16, rsc, 6);
	put16(b + 24, (u32)klen);
	memcpy(b + 26, key, (u32)klen);
	u8 r[64];
	int rc = wf_sync(0x005E, b, sizeof b, r, sizeof r);
	if (rc)
		wf_errs++;
	if (group)
		wf_gtk_set = 1;
}

/* EAPOL-Key frame to the AP; mic computed */
static void wf_eapol_send(u16 info, const u8 *replay, const u8 *nonce, const u8 *kdata, u32 klen)
{
	u8 f[14 + 99 + 64];
	u32 blen = 95 + klen, flen = 4 + blen;
	if (klen > 64)
		return;
	memset(f, 0, sizeof f);
	memcpy(f, wf_bss.bssid, 6);
	memcpy(f + 6, wf_mac, 6);
	f[12] = 0x88; f[13] = 0x8E;
	u8 *e = f + 14;
	e[0] = 1; e[1] = 3; e[2] = (u8)(blen >> 8); e[3] = (u8)blen;
	e[4] = 2;
	e[5] = (u8)(info >> 8); e[6] = (u8)info;
	memcpy(e + 9, replay, 8);
	if (nonce)
		memcpy(e + 17, nonce, 32);
	e[97] = (u8)(klen >> 8); e[98] = (u8)klen;
	if (klen)
		memcpy(e + 99, kdata, klen);
	u8 mic[20];
	hmac_sha1(wf_ptk, 16, e, flen, 0, 0, 0, 0, mic);
	memcpy(e + 81, mic, 16);
	/* TxPD + the frame */
	static u8 t[TXPD + sizeof f];
	memset(t, 0, TXPD);
	put16(t + 2, 14 + flen);
	put16(t + 4, TXPD);
	memcpy(t + TXPD, f, 14 + flen);
	for (int i = 0; i < 50 && wf_send(0, t, TXPD + 14 + flen) == 1; i++) {
		udelay(200);
		if (!wf_read_regs())
			wf_wr_bitmap = wf_regs[8] | wf_regs[9] << 8 | (u32)wf_regs[10] << 16 | (u32)wf_regs[11] << 24;
	}
}

static void wf_gtk_from(const u8 *kd, u32 n, const u8 *rsc)
{
	for (u32 i = 0; i + 2 <= n;) {
		u32 l = kd[i + 1];
		if (i + 2 + l > n)
			break;
		if (kd[i] == 0xDD && l >= 6 && kd[i + 2] == 0x00 && kd[i + 3] == 0x0F && kd[i + 4] == 0xAC && kd[i + 5] == 1) {
			int glen = (int)l - 6;
			if (glen == 16 || glen == 32) {
				static const u8 bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
				wf_install_key(bc, 1, kd[i + 6] & 3, kd + i + 8, glen, rsc);
			}
		}
		i += 2 + l;
	}
}

static void wf_eapol(const u8 *e, u32 n)
{
	if (n < 99 || e[1] != 3 || e[4] != 2)
		return;
	u16 info = (u16)(e[5] << 8 | e[6]);
	u32 klen = (u32)(e[97] << 8 | e[98]);
	if (99 + klen > n)
		return;
	if ((info & 7) != 2)
		return;                         /* only HMAC-SHA1 + AES key wrap (CCMP) */
	if (info & 8) {                         /* pairwise */
		if ((info & 0x80) && !(info & 0x100)) {         /* message 1 */
			memcpy(wf_anonce, e + 17, 32);
			get_random(wf_snonce, 32);
			u8 d[76];
			const u8 *aa = wf_bss.bssid, *sa = wf_mac;
			int lo = memcmp(aa, sa, 6) < 0;
			memcpy(d, lo ? aa : sa, 6);
			memcpy(d + 6, lo ? sa : aa, 6);
			lo = memcmp(wf_anonce, wf_snonce, 32) < 0;
			memcpy(d + 12, lo ? wf_anonce : wf_snonce, 32);
			memcpy(d + 44, lo ? wf_snonce : wf_anonce, 32);
			static const u8 label[] = "Pairwise key expansion";
			u8 out[60];
			for (u8 i = 0; i < 3; i++) {
				u8 z[2] = { 0, i };
				u8 tail[77];
				memcpy(tail, d, 76);
				tail[76] = i;
				hmac_sha1(wf_pmk, 32, label, sizeof label, tail, 77, 0, 0, out + 20 * i);
				(void)z;
			}
			memcpy(wf_ptk, out, 48);
			wf_eapol_send(0x010A, e + 9, wf_snonce, wf_ie, wf_ie_len);
		} else if ((info & 0x80) && (info & 0x100)) {   /* message 3 */
			u8 m[20], c[256 + 99];
			if (n > sizeof c)
				return;
			memcpy(c, e, n);
			memset(c + 81, 0, 16);
			hmac_sha1(wf_ptk, 16, c, 99 + klen, 0, 0, 0, 0, m);
			if (memcmp(m, e + 81, 16)) {
				wf_errs++;
				return;
			}
			u8 kd[256];
			u32 kn = 0;
			if ((info & 0x1000) && klen >= 24 && klen <= 256 && !aes_unwrap(wf_ptk + 16, e + 99, klen, kd))
				kn = klen - 8;
			wf_eapol_send(0x030A, e + 9, 0, 0, 0);
			udelay(2000);
			wf_install_key(wf_bss.bssid, 0, 0, wf_ptk + 32, 16, 0);
			wf_gtk_from(kd, kn, e + 65);
			wf_state = WS_UP;
			e1k_link(1);
		}
	} else if ((info & 0x80) && (info & 0x100) && (info & 0x1000)) {   /* group message 1 */
		u8 m[20], c[256 + 99];
		if (n > sizeof c || klen < 24 || klen > 256)
			return;
		memcpy(c, e, n);
		memset(c + 81, 0, 16);
		hmac_sha1(wf_ptk, 16, c, 99 + klen, 0, 0, 0, 0, m);
		if (memcmp(m, e + 81, 16))
			return;
		u8 kd[256];
		if (aes_unwrap(wf_ptk + 16, e + 99, klen, kd))
			return;
		wf_eapol_send(0x0302, e + 9, 0, 0, 0);
		wf_gtk_from(kd, klen - 8, e + 65);
	}
}

/* ---- scan, associate -------------------------------------------------------- */

static void wf_scan(int part)
{
	static const u8 ch24[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
	static const u8 ch5a[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112 };
	static const u8 ch5b[] = { 116, 120, 124, 128, 132, 136, 140, 149, 153, 157, 161, 165 };
	const u8 *ch = part == 0 ? ch24 : part == 1 ? ch5a : ch5b;
	u32 nch = part == 0 ? sizeof ch24 : 12;
	u8 b[7 + 4 + 32 + 4 + 7 * 13];
	u32 p = 0;
	memset(b, 0, sizeof b);
	b[p++] = 3;                             /* any BSS */
	p += 6;
	put16(b + p, 0); put16(b + p + 2, wf_ssid_len);         /* SSID TLV */
	memcpy(b + p + 4, wf_ssid, wf_ssid_len);
	p += 4 + wf_ssid_len;
	put16(b + p, 0x101); put16(b + p + 2, 7 * nch);         /* channel list */
	p += 4;
	for (u32 i = 0; i < nch; i++, p += 7) {
		u8 c = ch[i];
		b[p] = part ? 1 : 0;
		b[p + 1] = c;
		b[p + 2] = (c >= 52 && c <= 144) ? 1 : 0;       /* DFS: passive */
		put16(b + p + 3, 0);
		put16(b + p + 5, (c >= 52 && c <= 144) ? 110 : 100);
	}
	if (wf_cmd(0x0006, b, p))
		wf_errs++;
}

static void wf_scan_result(const u8 *r, u32 n)
{
	if (n < 3)
		return;
	u32 size = le16(r), sets = r[2];
	const u8 *p = r + 3, *end = r + 3 + size;
	if (3 + size > n)
		return;
	/* the TLVs after the sets: the channel and band of each set */
	const u8 *bands = 0;
	for (const u8 *t = end; t + 4 <= r + n;) {
		u32 ty = le16(t), l = le16(t + 2);
		if (ty == 0x100 + 42)
			bands = t + 4;
		t += 4 + l;
	}
	for (u32 s = 0; s < sets && p + 2 <= end; s++) {
		u32 bl = le16(p);
		const u8 *b = p + 2, *be = b + bl;
		p = be;
		if (be > end || bl < 19)
			continue;
		memset(&wf_cand, 0, sizeof wf_cand);
		memcpy(wf_cand.bssid, b, 6);
		wf_cand.rssi = b[6];
		wf_cand.bcn = le16(b + 15);
		wf_cand.cap = le16(b + 17);
		wf_cand.band = bands ? bands[2 * s] : 0;
		wf_cand.chan = bands ? bands[2 * s + 1] : 0;
		wf_cand.gcipher = 4;
		int ssid_ok = 0;
		for (const u8 *ie = b + 19; ie + 2 <= be && ie + 2 + ie[1] <= be; ie += 2 + ie[1]) {
			u32 id = ie[0], l = ie[1];
			if (id == 0 && l == wf_ssid_len && !memcmp(ie + 2, wf_ssid, l))
				ssid_ok = 1;
			else if ((id == 1 || id == 50) && wf_cand.nrates + l <= sizeof wf_cand.rates) {
				memcpy(wf_cand.rates + wf_cand.nrates, ie + 2, l);
				wf_cand.nrates += (u8)l;
			} else if (id == 3 && l >= 1 && !wf_cand.chan)
				wf_cand.chan = ie[2];
			else if (id == 48 && l <= sizeof wf_cand.rsn) {
				memcpy(wf_cand.rsn, ie + 2, l);
				wf_cand.rsn_len = (u8)l;
				if (l >= 6)
					wf_cand.gcipher = ie[7];
			}
		}
		if (!ssid_ok || !wf_cand.chan)
			continue;
		if (!wf_bss.found || wf_cand.rssi < wf_bss.rssi) {
			wf_bss = wf_cand;
			wf_bss.found = 1;
		}
	}
}

static void wf_associate(void)
{
	u8 b[256];
	u32 p = 0;
	memset(b, 0, sizeof b);
	memcpy(b, wf_bss.bssid, 6);
	put16(b + 6, wf_bss.cap & 0x3F31u);     /* CAPINFO_MASK: ESS, privacy, short preamble, short slot... */
	if (wf_bss.cap & 0x400) b[7] |= 0x04;
	put16(b + 8, 10);                       /* listen interval */
	put16(b + 10, wf_bss.bcn);
	b[12] = 1;                              /* DTIM */
	p = 13;
	put16(b + p, 0); put16(b + p + 2, wf_ssid_len); memcpy(b + p + 4, wf_ssid, wf_ssid_len); p += 4 + wf_ssid_len;
	put16(b + p, 3); put16(b + p + 2, 1); b[p + 4] = wf_bss.chan; p += 5;
	put16(b + p, 4); put16(b + p + 2, 6); p += 10;
	put16(b + p, 1); put16(b + p + 2, wf_bss.nrates); memcpy(b + p + 4, wf_bss.rates, wf_bss.nrates); p += 4 + wf_bss.nrates;
	put16(b + p, 0x100 + 31); put16(b + p + 2, 2); put16(b + p + 4, 0); p += 6;      /* open system */
	put16(b + p, 0x101); put16(b + p + 2, 7);
	b[p + 4] = wf_bss.band; b[p + 5] = wf_bss.chan; p += 11;
	wf_secure = wf_bss.rsn_len && wf_pass_len;
	if (wf_secure) {
		wf_rsn_ie();
		put16(b + p, 0x30); put16(b + p + 2, wf_ie_len - 2); memcpy(b + p + 4, wf_ie + 2, wf_ie_len - 2u); p += 2 + wf_ie_len;
	}
	wf_gtk_set = 0;
	if (wf_cmd(0x0012, b, p))
		wf_errs++;
}

/* ---- start (synchronous, once) ----------------------------------------------- */

static int wf_start(void)
{
	aes_tables();
	u32 v;
	sd_probe();                             /* status bits latch, clock, timeout; the card selected */
	if (sdp_stage < 2)
		return -3;
	if (!sd_rd52(0, 2, &v) && !(v & 2)) {   /* CCCR I/O enable: function 1 */
		sd_wr52(0, 2, v | 2);
		for (int i = 0; i < 100 && !sd_rd52(0, 3, &v) && !(v & 2); i++)
			udelay(1000);
	}
	sd_wr52(0, 4, 3);                       /* CCCR interrupt enable: master, function 1 */
	if (!sd_rd52(0, 7, &v)) {               /* CCCR bus width -> the host's (4-bit or 1-bit) */
		u8 hc = SDR8(0x28);
		SDR8(0x28) = (u8)((v & 3) == 2 ? hc | 2 : hc & ~2);
		wf_busw = (v & 0xFF) | (u32)SDR8(0x28) << 8;
	}
	sd_wr52(1, 0, 2);                       /* CONFIGURATION_REG: HOST_POWER_UP (out of deep sleep) */
	for (int i = 0; i < 200; i++) {
		u32 lo, hi;
		if (!sd_rd52(1, 0xC0, &lo) && !sd_rd52(1, 0xC1, &hi) && (lo | hi << 8) == 0xFEDC)
			break;
		udelay(1000);
	}
	udelay(50000);                          /* awake */
	sd_wr52(0, 0x110, 0);                   /* function 1 block size 256 */
	sd_wr52(0, 0x111, 1);
	if (!sd_rd52(1, 0xCD, &v)) sd_wr52(1, 0xCD, v | 1);     /* CMD53 new mode */
	if (!sd_rd52(1, 0xB8, &v)) sd_wr52(1, 0xB8, v | 4);     /* command port: length readable */
	if (!sd_rd52(1, 0xB9, &v)) sd_wr52(1, 0xB9, v | 1);     /* command port: auto reset */
	if (!sd_rd52(1, 1, &v)) sd_wr52(1, 1, v | 0xFF);        /* interrupt status: cleared by reading */
	if (!sd_rd52(1, 0xCC, &v)) sd_wr52(1, 0xCC, v | 0x10);  /* auto re-enable */
	sd_wr52(1, 2, 0xC3);                    /* host interrupt mask: up/download, command port */
	if (wf_read_regs())
		return -1;
	wf_wr_bitmap = wf_regs[8] | wf_regs[9] << 8 | (u32)wf_regs[10] << 16 | (u32)wf_regs[11] << 24;
	u8 r[128];
	u8 hw[64];
	memset(hw, 0, sizeof hw);
	int rc = wf_sync(0x0003, hw, 56, r, sizeof r);          /* GET_HW_SPEC */
	if (rc < 0)
		return rc == -1 ? -4 : -2;
	wf_last_result = (u16)rc;
	memcpy(wf_mac, r + 8 + 8, 6);
	u32 ep = le16(r + 8 + 43);
	if (ep && ep <= 32)
		wf_end_port = ep;
	u8 ps[4] = { 0xFE, 0, 0x11, 0 };        /* PS_MODE_ENH: DIS_AUTO_PS, STA PS | auto deep sleep */
	wf_sync(0x00E4, ps, 4, r, sizeof r);
	u8 mc[4] = { 0x13, 0x01, 0x01, 0 };     /* MAC_CONTROL: RX, TX, Ethernet II, all multicast, dynamic BW */
	wf_sync(0x0028, mc, 4, r, sizeof r);
	sd_wr52(1, 0, 0);
	wf_state = WS_IDLE;
	return 0;
}

/* ---- packets from the chip -------------------------------------------------- */

static void wf_disconnected(void)
{
	if (wf_state >= WS_ASSOC) {
		e1k_link(0);
		wf_state = WS_WAIT;
		wf_wait_until = rdtsc() + 2 * tsc_hz;
	}
}

static void wf_rx_data(const u8 *p, u32 len)
{
	if (len < 20)
		return;
	u32 plen = le16(p + 2), poff = le16(p + 4);
	if (poff + plen > len || plen < 14)
		return;
	u8 *f = (u8 *)p + poff;
	/* 802.3 + LLC/SNAP -> Ethernet II */
	if ((f[12] << 8 | f[13]) < 0x600 && plen >= 22 && f[14] == 0xAA && f[15] == 0xAA && f[16] == 3 && !f[17] && !f[18] && (f[19] == 0 || f[19] == 0xF8)) {
		memmove(f + 8, f, 12);
		f += 8;
		plen -= 8;
	}
	if (f[12] == 0x88 && f[13] == 0x8E) {
		if (wf_secure)
			wf_eapol(f + 14, plen - 14);
		return;
	}
	wf_rx_frames++;
	e1k_rx(f, plen);
}

static void wf_cmd_done(u16 cmd, u16 result, const u8 *body, u32 n)
{
	wf_cmd_wait = 0;
	wf_last_result = result;
	if (cmd == 0x0006) {
		if (!result)
			wf_scan_result(body, n);
		if (++wf_scan_part < 3)
			wf_scan(wf_scan_part);
		else if (wf_bss.found) {
			wf_state = WS_ASSOC;
			wf_associate();
		} else {
			wf_state = WS_WAIT;
			wf_wait_until = rdtsc() + 5 * tsc_hz;
		}
	} else if (cmd == 0x0012) {
		if (result || n < 6 || le16(body + 2)) {
			wf_errs++;
			wf_state = WS_WAIT;
			wf_wait_until = rdtsc() + 3 * tsc_hz;
		} else if (wf_secure) {
			wf_state = WS_4WAY;
			wf_wait_until = rdtsc() + 10 * tsc_hz;
		} else {
			wf_state = WS_UP;
			e1k_link(1);
		}
	}
}

static void wf_handle_packet(u8 *p, u32 len)
{
	if (len < 4)
		return;
	u32 n = le16(p), type = le16(p + 2);
	if (n > len || n < 4)
		return;
	if (type == 0)
		wf_rx_data(p + 4, n - 4);
	else if (type == 1 && n >= 12 && wf_cmd_wait && (le16(p + 4) & 0x7FFF) == wf_cmd_wait && le16(p + 8) == wf_seq)
		wf_cmd_done(le16(p + 4) & 0x7FFF, le16(p + 10), p + 12, n - 12);
	else if (type == 3 && n >= 8) {
		u32 ev = p[4] | p[5] << 8 | (u32)p[6] << 16 | (u32)p[7] << 24;
		if (ev == 3 || ev == 8 || ev == 9)
			wf_disconnected();
	}
}

/* ---- the frames Windows sends ------------------------------------------------ */

#define WF_TXQ 32
static u8 wf_txq[WF_TXQ][1600 + TXPD];
static u16 wf_txlen[WF_TXQ];
static u32 wf_txh, wf_txt;

static void wf_tx_frame(const u8 *f, u32 len)
{
	if (wf_state != WS_UP || len < 14 || len > 1600)
		return;
	u32 next = (wf_txt + 1) % WF_TXQ;
	if (next == wf_txh)
		return;                         /* full: dropped */
	u8 *t = wf_txq[wf_txt];
	memset(t, 0, TXPD);
	put16(t + 2, len);
	put16(t + 4, TXPD);
	memcpy(t + TXPD, f, len);
	wf_txlen[wf_txt] = (u16)(TXPD + len);
	wf_txt = next;
}

static void wf_tx_flush(void)
{
	while (wf_txh != wf_txt) {
		int r = wf_send(0, wf_txq[wf_txh], wf_txlen[wf_txh]);
		if (r == 1)
			break;
		wf_txh = (wf_txh + 1) % WF_TXQ;
		if (!r)
			wf_tx_frames++;
	}
}

/* ---- the poll ------------------------------------------------------------------ */

static void wf_poll(void)
{
	if (wf_state < WS_IDLE)
		return;
	u64 now = rdtsc();
	if ((s64)(now - wf_last_poll) < (s64)(tsc_hz / 2000))
		return;
	wf_last_poll = now;
	u32 errs0 = wf_sd_errs;
	if (wf_state == WS_IDLE) {
		memset(&wf_bss, 0, sizeof wf_bss);
		wf_scan_part = 0;
		wf_state = WS_SCAN;
		wf_scan(0);
	} else if (wf_state == WS_WAIT && (s64)(now - wf_wait_until) > 0)
		wf_state = WS_IDLE;
	else if (wf_state == WS_4WAY && (s64)(now - wf_wait_until) > 0) {
		u8 d[8];
		memcpy(d, wf_bss.bssid, 6);
		put16(d + 6, 3);
		wf_cmd(0x0024, d, 8);           /* deauthenticate, then again */
		wf_state = WS_WAIT;
		wf_wait_until = now + 3 * tsc_hz;
	}
	if (wf_cmd_wait && now - wf_cmd_t0 > 8 * tsc_hz) {      /* no answer */
		wf_errs++;
		wf_cmd_wait = 0;
		wf_state = WS_WAIT;
		wf_wait_until = now + 2 * tsc_hz;
	}
	for (int round = 0; round < 8; round++) {
		if (wf_read_regs())
			break;
		u32 st = wf_regs[3];
		u32 n = wf_regs[0xB4] | wf_regs[0xB5] << 8;
		u32 bm = wf_regs[4] | wf_regs[5] << 8 | (u32)wf_regs[6] << 16 | (u32)wf_regs[7] << 24;
		int cmdp = wf_cmd_pending(st, n);
		wf_wr_bitmap = wf_regs[8] | wf_regs[9] << 8 | (u32)wf_regs[10] << 16 | (u32)wf_regs[11] << 24;
		if (!cmdp && !bm)
			break;
		if (cmdp) {
			u32 rd = (n + 255) & ~255u;
			if (rd <= sizeof wf_buf && !sd_cmd53(0, WF_CMD_PORT, wf_buf, rd)) {
				wf_cmd_consumed(n);
				wf_handle_packet(wf_buf, rd);
			}
		}
		if (bm) {
			for (u32 port = 0; port < 32; port++) {
				if (!(bm & 1u << port))
					continue;
				u32 n = wf_regs[0x0C + 2 * port] | wf_regs[0x0D + 2 * port] << 8, rd = (n + 255) & ~255u;
				if (n > 4 && rd <= sizeof wf_buf && !sd_cmd53(0, WF_MEM_PORT + port, wf_buf, rd))
					wf_handle_packet(wf_buf, rd);
			}
		}
	}
	wf_tx_flush();
	if (wf_sd_errs != errs0)
		wf_last_poll = rdtsc() + tsc_hz / 20;   /* SD errors: leave Windows alone for 50 ms */
}

/* ---- the e1000 (82540EM) Windows sees ------------------------------------------ */

#define E1K_BAR_SIZE 0x20000
static u32 e1k_regs[0x6000 / 4];
static u32 e1k_bar = 0xD4100000u;
static u32 e1k_trapped, e1k_cmd = 0, e1k_line = 0xFF, e1k_sizing;
static int e1k_on;
static u32 e1k_io_base, e1k_io_sizing, e1k_ioaddr, e1k_mmios, e1k_last_off;
static u16 e1k_eeprom[64];
static u16 e1k_phy[32];
static struct { u32 val_in, bitnum_in, bitnum_out, reading, old; } e1k_ee;
static u32 e1k_icr_raised;

#define R(o) e1k_regs[(o) >> 2]

static void e1k_irq_update(void)
{
	u32 pend = R(0xC0) & R(0xD0);
	if (pend && (pend & ~e1k_icr_raised)) {
		ioapic_raise(19);
		e1k_icr_raised |= pend;
	}
	if (!pend)
		e1k_icr_raised = 0;
}

static void e1k_cause(u32 c)
{
	R(0xC0) |= c;
	e1k_irq_update();
}

static void e1k_link(int up)
{
	wf_up = up;
	if (up) {
		R(0x08) |= 2;
		e1k_phy[1] |= 0x24;
	} else {
		R(0x08) &= ~2u;
		e1k_phy[1] &= ~0x24;
	}
	e1k_cause(4);                           /* LSC */
}

static void e1k_eeprom_init(void)
{
	static const u16 t[64] = {
		0x0000, 0x0000, 0x0000, 0x0000, 0xffff, 0x0000, 0x0000, 0x0000,
		0x3000, 0x1000, 0x6403, 0x100E, 0x8086, 0x100E, 0x8086, 0x3040,
		0x0008, 0x2000, 0x7e14, 0x0048, 0x1000, 0x00d8, 0x0000, 0x2700,
		0x6cc9, 0x3150, 0x0722, 0x040b, 0x0984, 0x0000, 0xc000, 0x0706,
		0x1008, 0x0000, 0x0f04, 0x7fff, 0x4d01, 0xffff, 0xffff, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
		0x0100, 0x4000, 0x121c, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x0000 };
	memcpy(e1k_eeprom, t, sizeof t);
	for (int i = 0; i < 3; i++)
		e1k_eeprom[i] = (u16)(wf_mac[2 * i] | wf_mac[2 * i + 1] << 8);
	u16 sum = 0;
	for (int i = 0; i < 63; i++)
		sum += e1k_eeprom[i];
	e1k_eeprom[63] = (u16)(0xBABA - sum);
}

static void e1k_reset(void)
{
	memset(e1k_regs, 0, sizeof e1k_regs);
	R(0x00) = 0x00140240;                   /* CTRL: full duplex, speed 1000, set link up */
	R(0x08) = 0x80080781 | (wf_up ? 2 : 0); /* STATUS as QEMU's: FD, 1000 Mb/s, ASDV, MTXCKOK, GIO master */
	R(0x10) = 0x100 | 0x80;                 /* EECD: present, granted */
	R(0x1000) = 0x00100030;                 /* PBA */
	R(0x5404) = 0;
	static const u16 phy[32] = { 0x1140, 0x7949, 0x0141, 0x0c20, 0x0de1, 0x45e1, 0x0001, 0x2001,
		0, 0x0e00, 0x3c00, 0, 0, 0, 0, 0x3000, 0x0360, 0xac00, 0, 0, 0x0d60 };
	memcpy(e1k_phy, phy, sizeof phy);
	if (wf_up)
		e1k_phy[1] |= 0x24;
	for (int i = 0; i < 2; i++)
		R(0x5400) = wf_mac[0] | wf_mac[1] << 8 | (u32)wf_mac[2] << 16 | (u32)wf_mac[3] << 24;
	R(0x5404) = (wf_mac[4] | wf_mac[5] << 8) | 0x80000000u;
	memset(&e1k_ee, 0, sizeof e1k_ee);
	e1k_icr_raised = 0;
}

/* its own 4 KB page tables (a 2 MB mapping is split); 0 when the range is not mapped at all (traps anyway) */
static u64 e1k_pts[4][512] __attribute__((aligned(4096)));
static int e1k_pts_used;
static u64 *e1k_pte(u64 g)
{
	u64 *pd = npt_pd_for(g);
	if (!pd)
		return 0;
	u64 *e = &pd[(g >> 21) & 511];
	if (!(*e & 1))
		return 0;
	if (*e & 0x80) {
		if (e1k_pts_used == 4)
			return 0;
		u64 *pt = e1k_pts[e1k_pts_used++], base = *e & ~0x1FFFFFUL;
		for (u64 i = 0; i < 512; i++)
			pt[i] = (base + (i << 12)) | 7;
		*e = (u64)pt | 7;
	}
	return &((u64 *)(*e & ~0xFFFUL))[(g >> 12) & 511];
}

static void e1k_trap(int on)
{
	for (u32 i = 0; i < E1K_BAR_SIZE >> 12; i++) {
		u64 *e = e1k_pte(e1k_bar + ((u64)i << 12));
		if (e)
			*e = on ? 0 : (e1k_bar + ((u64)i << 12)) | 7;
	}
	e1k_trapped = on;
	__asm__ volatile("mfence" ::: "memory");
	npt_gen++;
	V8(V_TLB_CTL) = 1;
}

static void e1k_retrap(void)
{
	if (e1k_trapped)
		for (u32 i = 0; i < E1K_BAR_SIZE >> 12; i++) {
			u64 *e = e1k_pte(e1k_bar + ((u64)i << 12));
			if (e)
				*e = 0;
		}
}

static int e1k_page(u64 page)
{
	return e1k_on && e1k_trapped && page >= e1k_bar && page < (u64)e1k_bar + E1K_BAR_SIZE;
}

/* the first touch of the card: the chip is started (its MAC goes into the EEPROM) */
static void e1k_need_chip(void)
{
	static int tried;
	if (tried)
		return;
	tried = 1;
	int rc = wf_start();
	if (rc) {
		wf_state = WS_FAIL;
		wf_errs |= 0x80 | (u32)(-rc & 0xF);
		wf_mac[0] = 0x02; wf_mac[1] = 0x50; wf_mac[2] = 0x53; wf_mac[3] = 0x34; wf_mac[4] = 0x00; wf_mac[5] = 0x01;
	}
	e1k_eeprom_init();
	e1k_reset();
}

static void e1k_eecd_write(u32 v)
{
	u32 old = e1k_ee.old;
	R(0x10) = (v & 0x47) | 0x180;
	e1k_ee.old = v & 0x0F;
	if (!(v & 2)) {                         /* CS off */
		e1k_ee.val_in = e1k_ee.bitnum_in = e1k_ee.bitnum_out = e1k_ee.reading = 0;
		return;
	}
	if (!((v ^ old) & 1))
		return;
	if (!(v & 1)) {                         /* falling edge */
		e1k_ee.bitnum_out++;
		return;
	}
	e1k_ee.val_in = e1k_ee.val_in << 1 | ((v >> 2) & 1);
	if (++e1k_ee.bitnum_in == 9 && !e1k_ee.reading) {
		e1k_ee.bitnum_out = ((e1k_ee.val_in & 0x3F) << 4) - 1;
		e1k_ee.reading = ((e1k_ee.val_in >> 6) & 7) == 6;
	}
}

static u32 e1k_eecd_read(void)
{
	u32 r = 0x180 | e1k_ee.old;
	if (!e1k_ee.reading || (e1k_ee.bitnum_out >> 4) >= 64)
		return r;
	if ((e1k_eeprom[e1k_ee.bitnum_out >> 4] >> ((e1k_ee.bitnum_out & 15) ^ 15)) & 1)
		r |= 8;
	return r;
}

/* ones' complement checksum of [css, cse] stored at cso */
static void e1k_putsum(u8 *d, u32 len, u32 css, u32 cso, u32 cse)
{
	if (!cse || cse >= len)
		cse = len - 1;
	if (css > cse || cso + 2 > len)
		return;
	u32 s = 0;
	for (u32 i = css; i <= cse; i += 2)
		s += (u32)d[i] << 8 | (i + 1 <= cse ? d[i + 1] : 0);
	while (s >> 16)
		s = (s & 0xFFFF) + (s >> 16);
	s = ~s & 0xFFFF;
	d[cso] = (u8)(s >> 8);
	d[cso + 1] = (u8)s;
}

static struct {
	u8 ipcss, ipcso, tucss, tucso;
	u16 ipcse, tucse;
	u32 paylen;
	u8 hdrlen, tucmd;
	u16 mss;
} e1k_ctx;
static u8 e1k_pkt[65536 + 256];
static u32 e1k_plen, e1k_popts, e1k_tse;

static void e1k_send_one(u8 *f, u32 len)
{
	if (e1k_popts & 1)
		e1k_putsum(f, len, e1k_ctx.ipcss, e1k_ctx.ipcso, e1k_ctx.ipcse);
	if (e1k_popts & 2)
		e1k_putsum(f, len, e1k_ctx.tucss, e1k_ctx.tucso, e1k_ctx.tucse);
	wf_tx_frame(f, len);
}

static void e1k_send_packet(void)
{
	if (!e1k_tse || e1k_plen <= (u32)e1k_ctx.hdrlen + e1k_ctx.mss || !e1k_ctx.mss) {
		e1k_send_one(e1k_pkt, e1k_plen);
		return;
	}
	/* TCP segmentation: IPv4 */
	u32 h = e1k_ctx.hdrlen, mss = e1k_ctx.mss, pay = e1k_plen - h;
	static u8 seg[1600 + 256];
	if (h > 256)
		return;
	u8 *ip = e1k_pkt + e1k_ctx.ipcss, *tcp = e1k_pkt + e1k_ctx.tucss;
	u16 id0 = (u16)(ip[4] << 8 | ip[5]);
	u32 seq0 = (u32)tcp[4] << 24 | (u32)tcp[5] << 16 | (u32)tcp[6] << 8 | tcp[7];
	u16 ph0 = (u16)(e1k_pkt[e1k_ctx.tucso] << 8 | e1k_pkt[e1k_ctx.tucso + 1]);
	int is_tcp = e1k_ctx.tucmd & 1;
	for (u32 off = 0, k = 0; off < pay; off += mss, k++) {
		u32 n = pay - off < mss ? pay - off : mss;
		if (h + n > sizeof seg)
			return;
		memcpy(seg, e1k_pkt, h);
		memcpy(seg + h, e1k_pkt + h + off, n);
		u8 *sip = seg + e1k_ctx.ipcss, *st = seg + e1k_ctx.tucss;
		if (e1k_ctx.tucmd & 2) {        /* IPv4 */
			u32 tl = h + n - e1k_ctx.ipcss;
			sip[2] = (u8)(tl >> 8); sip[3] = (u8)tl;
			sip[4] = (u8)((id0 + k) >> 8); sip[5] = (u8)(id0 + k);
		}
		u32 tlen = h + n - e1k_ctx.tucss;
		if (is_tcp) {
			u32 sq = seq0 + off;
			st[4] = (u8)(sq >> 24); st[5] = (u8)(sq >> 16); st[6] = (u8)(sq >> 8); st[7] = (u8)sq;
			if (off + n < pay)
				st[13] &= ~0x09;        /* FIN, PSH only on the last */
		} else {
			st[4] = (u8)(tlen >> 8); st[5] = (u8)tlen;
		}
		u32 ph = ph0 + tlen;            /* the pseudo header's length */
		ph = (ph & 0xFFFF) + (ph >> 16);
		seg[e1k_ctx.tucso] = (u8)(ph >> 8);
		seg[e1k_ctx.tucso + 1] = (u8)ph;
		e1k_send_one(seg, h + n);
	}
}

static void e1k_tx(void)
{
	if (!(R(0x400) & 2))
		return;
	u64 base = (u64)R(0x3800) | (u64)R(0x3804) << 32;
	u32 n = R(0x3808) / 16;
	if (!n || !base)
		return;
	u32 sent = 0;
	while (R(0x3810) != R(0x3818) && R(0x3810) < n) {
		u8 *d = (u8 *)(base + 16 * (u64)R(0x3810));
		u64 addr = *(u64 *)d;
		u32 lower = *(u32 *)(d + 8);
		u32 upper = *(u32 *)(d + 12);
		u32 dext = lower & (1u << 29), dtyp = (lower >> 20) & 0xF;
		if (dext && dtyp == 0) {        /* context */
			e1k_ctx.ipcss = d[0]; e1k_ctx.ipcso = d[1]; e1k_ctx.ipcse = (u16)(d[2] | d[3] << 8);
			e1k_ctx.tucss = d[4]; e1k_ctx.tucso = d[5]; e1k_ctx.tucse = (u16)(d[6] | d[7] << 8);
			e1k_ctx.paylen = lower & 0xFFFFF;
			e1k_ctx.tucmd = (u8)(lower >> 24);
			e1k_ctx.hdrlen = d[13];
			e1k_ctx.mss = (u16)(d[14] | d[15] << 8);
		} else {
			u32 len, eop;
			if (dext) {                     /* data */
				len = lower & 0xFFFFF;
				eop = lower & (1u << 24);
				if (!e1k_plen) {
					e1k_popts = (upper >> 8) & 0xFF;
					e1k_tse = lower & (1u << 26);
				}
			} else {                        /* legacy */
				len = lower & 0xFFFF;
				eop = lower & (1u << 24);
				if (!e1k_plen) {
					e1k_popts = 0;
					e1k_tse = 0;
					if (lower & (1u << 26)) {       /* IC: insert checksum at CSO from CSS */
						u32 cso = (lower >> 16) & 0xFF, css = upper >> 8 & 0xFF;
						e1k_ctx.tucss = (u8)css; e1k_ctx.tucso = (u8)cso; e1k_ctx.tucse = 0;
						e1k_popts = 2;
					}
				}
			}
			if (e1k_plen + len <= sizeof e1k_pkt - 256) {
				memcpy(e1k_pkt + e1k_plen, (void *)addr, len);
				e1k_plen += len;
			}
			if (eop) {
				e1k_send_packet();
				e1k_plen = 0;
			}
		}
		d[12] |= 1;                             /* DD */
		R(0x3810) = (R(0x3810) + 1) % n;
		sent++;
	}
	if (sent)
		e1k_cause(1 | 2);               /* TXDW, TXQE */
	wf_tx_flush();
}

static void e1k_rx(const u8 *frame, u32 len)
{
	if (!(R(0x100) & 2) || len > 1600)
		return;
	u64 base = (u64)R(0x2800) | (u64)R(0x2804) << 32;
	u32 n = R(0x2808) / 16;
	if (!n || !base || R(0x2810) == R(0x2818) || R(0x2810) >= n) {
		e1k_cause(0x40);                /* RXO */
		return;
	}
	u32 rctl = R(0x100), bs;
	u32 sz = (rctl >> 16) & 3;
	if (rctl & (1u << 25))
		bs = sz == 1 ? 16384 : sz == 2 ? 8192 : 4096;
	else
		bs = sz == 0 ? 2048 : sz == 1 ? 1024 : sz == 2 ? 512 : 256;
	u32 total = len + ((rctl & (1u << 26)) ? 0 : 4);
	if (total > bs)
		return;
	u8 *d = (u8 *)(base + 16 * (u64)R(0x2810));
	u64 addr = *(u64 *)d;
	memcpy((void *)addr, frame, len);
	if (total > len)
		memset((u8 *)addr + len, 0, 4);
	if (len < 60) {                         /* padded like a real wire */
		memset((u8 *)addr + len, 0, 60 - len);
	}
	*(u16 *)(d + 8) = (u16)(total < 60 ? 60 + (total - len) : total);
	*(u16 *)(d + 10) = 0;
	d[12] = 1 | 2 | 4;                      /* DD, EOP, ignore checksum */
	d[13] = 0;
	*(u16 *)(d + 14) = 0;
	R(0x2810) = (R(0x2810) + 1) % n;
	u32 c = 0x80;                           /* RXT0 */
	u32 free = (R(0x2818) + n - R(0x2810)) % n;
	if (free < n / 8)
		c |= 0x10;                      /* RXDMT0 */
	e1k_cause(c);
}

static u64 e1k_mmio(u32 off, int w, int store, u64 val)
{
	e1k_need_chip();
	off &= E1K_BAR_SIZE - 1;
	e1k_mmios++;
	e1k_last_off = off;
	u32 o = off & ~3u;
	if (!store) {
		u32 v;
		if (o >= sizeof e1k_regs)
			v = 0;
		else if (o == 0x10)
			v = e1k_eecd_read();
		else if (o == 0xC0) {
			v = R(0xC0);
			R(0xC0) = 0;
			e1k_irq_update();
		} else if (o >= 0x4000 && o < 0x4100)
			v = 0;                          /* statistics */
		else
			v = R(o);
		return (v >> (off & 3) * 8) & (w == 1 ? 0xFF : w == 2 ? 0xFFFF : 0xFFFFFFFFu);
	}
	u32 v = (u32)val;
	if (w < 4 && o < sizeof e1k_regs) {
		u32 sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : 0xFFFFu) << sh;
		v = (R(o) & ~m) | (v << sh & m);
	}
	switch (o) {
	case 0x00:
		if (v & (1u << 26)) {           /* RST */
			e1k_reset();
			return 0;
		}
		R(0) = v & ~(1u << 26);
		break;
	case 0x08: break;                       /* STATUS: read only */
	case 0x10: e1k_eecd_write(v); break;
	case 0x14:                              /* EERD */
		if (v & 1) {
			u32 a = (v >> 8) & 0xFF;
			R(0x14) = (a < 64 ? (u32)e1k_eeprom[a] << 16 : 0) | (a << 8) | 0x10;
		}
		break;
	case 0x20: {                            /* MDIC */
		u32 reg = (v >> 16) & 0x1F, op = (v >> 26) & 3;
		if (op == 2)
			v = (v & 0xFFFF0000u) | e1k_phy[reg];
		else if (op == 1 && reg != 1)
			e1k_phy[reg] = (u16)v;
		R(0x20) = v | 0x10000000u;      /* ready */
		break;
	}
	case 0xC0: R(0xC0) &= ~v; e1k_irq_update(); break;
	case 0xC8: e1k_cause(v); break;         /* ICS */
	case 0xD0: R(0xD0) |= v; e1k_irq_update(); break;
	case 0xD8: R(0xD0) &= ~v; e1k_irq_update(); break;
	case 0x3818: R(o) = v; e1k_tx(); break;
	case 0x2818: R(o) = v; break;
	case 0x400: R(o) = v; e1k_tx(); break;
	default:
		if (o < sizeof e1k_regs)
			R(o) = v;
	}
	return 0;
}

/* the I/O BAR's 64 ports trapped (iopm) while it is placed */
static void e1k_io_ports(int on)
{
	if (!e1k_io_base)
		return;
	for (u32 p = e1k_io_base; p < e1k_io_base + 0x40; p++) {
		if (on)
			iopm[p / 8] |= (u8)(1 << (p % 8));
		else
			iopm[p / 8] &= (u8)~(1 << (p % 8));
	}
}

/* IOADDR (+0) selects a register, IODATA (+4) reads or writes it */
static int e1k_io(u32 port, int in, int sz, u64 *v)
{
	if (!e1k_on || !e1k_io_base || port < e1k_io_base || port >= e1k_io_base + 0x40)
		return 0;
	u32 o = port - e1k_io_base;
	if (o < 4) {
		if (in)
			*v = e1k_ioaddr >> o * 8;
		else if (sz == 4 && !o)
			e1k_ioaddr = (u32)*v & 0x1FFFC;
	} else if (o < 8) {
		if (in)
			*v = e1k_mmio(e1k_ioaddr + (o - 4), sz, 0, 0);
		else
			e1k_mmio(e1k_ioaddr + (o - 4), sz, 1, *v);
	} else if (in)
		*v = 0xFFFFFFFFu;
	return 1;
}

static u32 e1k_cfg_dword(u32 o)
{
	switch (o) {
	case 0x00: return 0x100E8086;
	case 0x04: return 0x02300000 | e1k_cmd;
	case 0x08: return 0x02000003;           /* Ethernet controller, rev 3 */
	case 0x0C: return 0;
	case 0x10: return e1k_sizing ? (0x100000000ULL - E1K_BAR_SIZE) & 0xFFFFFFFFu : e1k_bar;
	case 0x14: return e1k_io_sizing ? 0xFFFFFFC1u : e1k_io_base | 1;      /* I/O: IOADDR, IODATA */
	case 0x2C: return 0x001E8086;           /* subsystem: PRO/1000 MT Desktop */
	case 0x34: return 0xDC;
	case 0x3C: return 0x0100 | (e1k_line & 0xFF);   /* INTA */
	case 0xDC: return 0x00220001;           /* power management */
	case 0xE0: return 0;
	default: return 0;
	}
}

static u32 e1k_cfg_read(u32 off, int w)
{
	u32 d = e1k_cfg_dword(off & ~3u) >> (off & 3) * 8;
	return w == 1 ? d & 0xFF : w == 2 ? d & 0xFFFF : d;
}

static void e1k_cfg_write(u32 off, int w, u32 v)
{
	u32 o = off & ~3u, sh = (off & 3) * 8, m = (w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
	u32 d = (e1k_cfg_dword(o) & ~m) | (v << sh & m);
	switch (o) {
	case 0x04: e1k_cmd = d & 0x0407; break;
	case 0x10:
		if ((d & 0xFFFFFFF0u) == 0xFFFFFFF0u)
			e1k_sizing = 1;
		else {
			e1k_sizing = 0;
			u32 nb = d & ~(E1K_BAR_SIZE - 1);
			if (nb && nb != e1k_bar) {
				if (e1k_trapped)
					e1k_trap(0);
				e1k_bar = nb;
				e1k_trap(1);
			}
		}
		break;
	case 0x14:
		if ((d & 0xFFFFFFFCu) == 0xFFFFFFFCu)
			e1k_io_sizing = 1;
		else {
			e1k_io_sizing = 0;
			e1k_io_ports(0);
			e1k_io_base = d & 0xFFC0u;
			e1k_io_ports(1);
		}
		break;
	case 0x3C: e1k_line = d & 0xFF; break;
	}
}

/* at start: the network name and password from the stub; the SD host found */
static void wf_setup(void)
{
	u8 *c = P->wifi;
	if (!c[0] || c[0] > 32 || c[33] > 63)
		return;
	wf_ssid_len = c[0];
	memcpy(wf_ssid, c + 1, wf_ssid_len);
	wf_pass_len = c[33];
	memcpy(wf_pass, c + 34, wf_pass_len);
	if (wf_pass_len >= 8)
		wpa_pmk(wf_pass, wf_pass_len, wf_ssid, wf_ssid_len, wf_pmk);
	else
		wf_pass_len = 0;
	wf_cfg = 1;
}

static void e1k_start(void)
{
	if (!wf_cfg || !sd_bar)
		return;
	e1k_on = 1;
	e1k_trap(1);
}

#undef R
