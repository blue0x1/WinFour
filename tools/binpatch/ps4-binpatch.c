// Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
// ps4-binpatch SRC PATCH DST: SRC with the patch from mkpatch.py written over it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
static int die(const char *m) { fprintf(stderr, "ps4-binpatch: %s\n", m); return 1; }
int main(int argc, char **argv)
{
	if (argc != 4) return die("usage: ps4-binpatch SRC PATCH DST");
	FILE *s = fopen(argv[1], "rb"), *p = fopen(argv[2], "rb"), *d = fopen(argv[3], "wb+");
	if (!s || !p || !d) return die("cannot open a file");
	char magic[8]; uint64_t size;
	if (fread(magic, 1, 8, p) != 8 || memcmp(magic, "PS4BPAT1", 8) || fread(&size, 8, 1, p) != 1)
		return die("not a patch");
	static char buf[1 << 20]; uint64_t done = 0; size_t r;
	while (done < size && (r = fread(buf, 1, sizeof(buf) < size - done ? sizeof(buf) : size - done, s)) > 0) {
		if (fwrite(buf, 1, r, d) != r) return die("write failed");
		done += r;
	}
	uint64_t off; uint32_t len;
	while (fread(&off, 8, 1, p) == 1) {
		if (fread(&len, 4, 1, p) != 1 || off + len > size) return die("bad record");
		char *b = malloc(len);
		if (!b || fread(b, 1, len, p) != len) return die("short patch");
		if (fseeko(d, off, SEEK_SET) || fwrite(b, 1, len, d) != len) return die("write failed");
		free(b);
	}
	if (ftruncate(fileno(d), size)) return die("truncate failed");
	if (fclose(d)) return die("close failed");
	return 0;
}
