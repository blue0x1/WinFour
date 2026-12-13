/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* AES-128 key expansion (FIPS-197), no tables to type: the S-box is computed. Freestanding. */
static unsigned char aes_sbox[256];

static unsigned char gf_mul(unsigned char a, unsigned char b)
{
	unsigned char p = 0;
	while (b) {
		if (b & 1)
			p ^= a;
		a = (unsigned char)((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
		b >>= 1;
	}
	return p;
}

static void aes_sbox_init(void)
{
	for (int x = 0; x < 256; x++) {
		unsigned char inv = 0;
		if (x)                          /* x^254 = 1/x */
			for (int y = 1; y < 256; y++)
				if (gf_mul((unsigned char)x, (unsigned char)y) == 1) {
					inv = (unsigned char)y;
					break;
				}
		unsigned char s = inv;
		for (int r = 1; r < 5; r++)
			s ^= (unsigned char)((inv << r) | (inv >> (8 - r)));
		aes_sbox[x] = s ^ 0x63;
	}
}

/* 16-byte key -> 11 round keys (176 bytes) */
static void aes128_expand(const unsigned char *k, unsigned char *w)
{
	unsigned char rcon = 1;
	for (int i = 0; i < 16; i++)
		w[i] = k[i];
	for (int i = 16; i < 176; i += 4) {
		unsigned char t[4] = { w[i - 4], w[i - 3], w[i - 2], w[i - 1] };
		if (i % 16 == 0) {
			unsigned char x = t[0];
			t[0] = aes_sbox[t[1]] ^ rcon;
			t[1] = aes_sbox[t[2]];
			t[2] = aes_sbox[t[3]];
			t[3] = aes_sbox[x];
			rcon = (unsigned char)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
		}
		for (int j = 0; j < 4; j++)
			w[i + j] = w[i - 16 + j] ^ t[j];
	}
}
