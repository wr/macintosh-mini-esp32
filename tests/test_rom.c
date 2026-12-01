/*
 * test_rom.c - checking a ROM the owner gives the Mini (rom_extract in
 * main/downloads.c): raw or in a zip, and what it says about a wrong one
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "downloads.h"
#include "images.h"
#include "test.h"

#define K512 (512 * 1024)
#define M1 (1024 * 1024)
#define M4 (4 * 1024 * 1024)

/* A file of a ROM's size whose first four bytes are the sum of the rest, as a
 * Mac ROM's are */
static uint8_t *rom(size_t size)
{
	uint8_t *d = malloc(size);
	noise(d, size);
	uint32_t sum = 0;
	for (size_t i = 4; i + 1 < size; i += 2) sum += (uint32_t)(d[i] << 8 | d[i + 1]);
	set_be32(d, sum);
	return d;
}

static char why[160];
static const uint8_t *got;
static size_t got_len;

static bool extract(const uint8_t *d, size_t n)
{
	got = NULL, got_len = 0;
	return rom_extract(d, n, &got, &got_len, why, sizeof(why));
}

static void raw_roms(void)
{
	uint8_t *small = rom(K512), *big = rom(M1);
	CHECK(extract(small, K512) && got == small && got_len == K512);
	CHECK(extract(big, M1) && got == big && got_len == M1);

	small[1000] ^= 1;
	CHECK(!extract(small, K512));
	CHECK_SAYS(why, "checksum");

	uint8_t *blank = calloc(1, K512);	/* sums to its own first four bytes, and is no ROM */
	CHECK(!extract(blank, K512));
	CHECK_SAYS(why, "checksum");

	uint8_t *ppc = calloc(1, M4);
	CHECK(!extract(ppc, M4));
	CHECK_SAYS(why, "PowerPC");

	CHECK(!extract(big, M1 - 1));
	CHECK_SAYS(why, "isn't a Mac ROM");
	CHECK(!extract(big, 0));
	CHECK_SAYS(why, "isn't a Mac ROM");
	free(small), free(big), free(blank), free(ppc);
}

static void zipped_roms(void)
{
	uint8_t *small = rom(K512), *big = rom(M1), *bad = rom(M1), *ppc = calloc(1, M4);
	bad[5000] ^= 0x40;
	const uint8_t readme[] = "A ROM from my own Performa.";

	for (int how = ZIP_STORED; how <= ZIP_DEFLATED; how++) {
		zip_t z = {0};
		zip_add(&z, "README.txt", readme, sizeof(readme), how);
		zip_add(&z, "roms/PERFORMA.ROM", big, M1, how);
		zip_end(&z);
		CHECK(extract(z.file.d, z.file.n));
		CHECK(got && got != z.file.d && got_len == M1 && memcmp(got, big, M1) == 0);
		free((void *)got);
		zip_free(&z);
	}

	/* The largest good one wins, whatever order they're in, and a damaged one is passed over */
	zip_t z = {0};
	zip_add(&z, "small.rom", small, K512, ZIP_DEFLATED);
	zip_add(&z, "damaged.rom", bad, M1, ZIP_DEFLATED);
	zip_add(&z, "big.rom", big, M1, ZIP_DEFLATED);
	zip_end(&z);
	CHECK(extract(z.file.d, z.file.n) && got_len == M1 && memcmp(got, big, M1) == 0);
	free((void *)got);
	zip_free(&z);

	zip_add(&z, "damaged.rom", bad, M1, ZIP_DEFLATED);
	zip_add(&z, "small.rom", small, K512, ZIP_STORED);
	zip_end(&z);
	CHECK(extract(z.file.d, z.file.n) && got_len == K512 && memcmp(got, small, K512) == 0);
	free((void *)got);
	zip_free(&z);

	zip_add(&z, "README.txt", readme, sizeof(readme), ZIP_STORED);
	zip_end(&z);
	CHECK(!extract(z.file.d, z.file.n));
	CHECK_SAYS(why, "doesn't have a Mac ROM");
	zip_free(&z);

	zip_add(&z, "damaged.rom", bad, M1, ZIP_STORED);
	zip_end(&z);
	CHECK(!extract(z.file.d, z.file.n));
	CHECK_SAYS(why, "doesn't have a Mac ROM");
	zip_free(&z);

	zip_add(&z, "newworld.rom", ppc, M4, ZIP_DEFLATED);
	zip_end(&z);
	CHECK(!extract(z.file.d, z.file.n));
	CHECK_SAYS(why, "PowerPC");
	zip_free(&z);
	free(small), free(big), free(bad), free(ppc);
}

/* A zip that's cut short, or whose numbers point outside it, is turned down
 * without reading past its end (the build's address checker watches) */
static void broken_zips(void)
{
	uint8_t *big = rom(M1);
	zip_t z = {0};
	zip_add(&z, "big.rom", big, M1, ZIP_STORED);
	zip_end(&z);
	size_t n = z.file.n;
	uint8_t *copy = malloc(n);	/* exactly its size, so one byte past the end is caught */

	memcpy(copy, z.file.d, n);
	CHECK(!extract(copy, n - 30));	/* no end */
	CHECK_SAYS(why, "damaged");
	CHECK(!extract(copy, 3));
	CHECK(!extract(copy, 4));

	uint8_t *end = copy + n - 22, *line = end - 46 - strlen("big.rom");
	const struct { uint8_t *at; uint32_t value; } wrong[] = {
		{end + 16, 0xfffffff0},		/* the directory is past the end */
		{end + 16, (uint32_t)n - 10},	/* the directory runs off the end */
		{line + 42, 0xffffffe0},	/* the entry is past the end */
		{line + 42, (uint32_t)n - 8},	/* the entry's header runs off the end */
		{line + 42, (uint32_t)n - 52},	/* the entry's data runs off the end */
		{line + 20, 0xffffffff},	/* the entry's data is longer than the zip */
	};
	for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		memcpy(copy, z.file.d, n);
		for (int b = 0; b < 4; b++) wrong[i].at[b] = wrong[i].value >> (8 * b) & 255;
		CHECK(!extract(copy, n));
	}

	/* A packed entry that says it's a ROM's size and isn't */
	memcpy(copy, z.file.d, n);
	line[10] = 8;
	CHECK(!extract(copy, n));
	free(copy), free(big);
	zip_free(&z);
}

int main(void)
{
	RUN(raw_roms);
	RUN(zipped_roms);
	RUN(broken_zips);
	return DONE();
}
