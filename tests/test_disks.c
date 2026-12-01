/*
 * test_disks.c - the Mac's disks (main/disks.c): a disk coming in, in every
 * form it's taken in and every way it's turned down; the list and which disk
 * starts up the Mac; mounting; and deleting at the next start
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "disks.h"
#include "downloads.h"
#include "images.h"
#include "stubs.h"
#include "test.h"

#define K800 (800 * 1024)
#define OURS DISK_NAME ".hda"

/* ---------------------------------------------------------------- the card */

static char *on_card(const char *file)
{
	static char path[300];
	snprintf(path, sizeof(path), "card/%s", file);
	return path;
}

static void card_put(const char *file, const uint8_t *d, size_t n)
{
	FILE *f = fopen(on_card(file), "wb");
	fwrite(d, 1, n, f);
	fclose(f);
}

static bool card_has(const char *file)
{
	struct stat st;
	return stat(on_card(file), &st) == 0;
}

/* Whether a file on the card is exactly these bytes */
static bool card_is(const char *file, const uint8_t *d, size_t n)
{
	FILE *f = fopen(on_card(file), "rb");
	if (!f) return false;
	uint8_t *got = malloc(n + 1);
	size_t len = fread(got, 1, n + 1, f);
	fclose(f);
	bool same = len == n && memcmp(got, d, n) == 0;
	free(got);
	return same;
}

static int card_count(void)
{
	int n = 0;
	DIR *dir = opendir("card");
	struct dirent *e;
	while ((e = readdir(dir))) n += e->d_name[0] != '.';
	closedir(dir);
	return n;
}

/* An empty card, and nothing remembered */
static void card_wipe(void)
{
	DIR *dir = opendir("card");
	struct dirent *e;
	while ((e = readdir(dir)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlink(on_card(e->d_name));
	closedir(dir);
	stub_nvs_reset();
	stub_card = CARD_OK;
	stub_free_mb = 8000;
	stub_dma_free = 1024 * 1024;
}

/* ---------------------------------------------------------------- a disk coming in */

static char why[160];

/* Bring a file in, a piece at a time. size is what the page says the file's
 * size is (0: it doesn't say); packed is the browser's own compression. */
static bool bring_in(const char *name, const uint8_t *d, size_t n, uint64_t size, bool packed, size_t piece)
{
	why[0] = 0;
	disks_job_claim(JOB_UPLOAD, name, size);
	bool ok = disks_in_begin(name, size, packed, why, sizeof(why));
	for (size_t at = 0; ok && at < n; at += piece) ok = disks_in_feed(d + at, n - at < piece ? n - at : piece, why, sizeof(why));
	ok = ok && disks_in_end(why, sizeof(why));
	if (!ok) disks_in_abort();
	disks_job_finish(ok, why);
	return ok;
}

static bool upload(const char *name, const uint8_t *d, size_t n)
{
	return bring_in(name, d, n, n, false, 4096);
}

/* Turned down, saying so, and nothing of it left on the card */
#define CHECK_REFUSED(ok, part) \
	do { \
		CHECK(!(ok)); \
		CHECK_SAYS(why, part); \
		CHECK(card_count() == 0); \
	} while (0)

/* However the bytes are cut up on the way, the same disk lands on the card */
static void plain_disks(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false);
	const size_t pieces[] = {1, 7, 2304, 4096, 65536, K800};
	for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
		card_wipe();
		CHECK(bring_in("Games.dsk", disk, K800, K800, false, pieces[i]));
		CHECK(card_is("Games.dsk", disk, K800));
		CHECK(card_count() == 1);	/* and no .part */
		CHECK_STR(disk_job.file, "Games.dsk");
		CHECK(disk_job.state == JOB_DONE);
	}

	/* The page doesn't always know the size (a link without a length) */
	card_wipe();
	CHECK(bring_in("Games.dsk", disk, K800, 0, false, 4096));
	CHECK(card_is("Games.dsk", disk, K800));

	/* With little on-chip memory free, the write buffer comes from elsewhere */
	card_wipe();
	stub_dma_free = 1000;
	CHECK(upload("Games.dsk", disk, K800) && card_is("Games.dsk", disk, K800));

	/* A hard disk image */
	card_wipe();
	uint8_t *hard = partitioned_disk(2 * K800, "Macintosh HD", true);
	CHECK(upload("hard.img", hard, 2 * K800) && card_is("hard.img", hard, 2 * K800));

	/* An HFS+ volume */
	uint8_t *plus = hfsplus_disk(K800, false);
	CHECK(upload("plus.dsk", plus, K800) && card_is("plus.dsk", plus, K800));
	free(disk), free(hard), free(plus);
}

/* The name it gets on the card */
static void names(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false), *hard = partitioned_disk(K800, "HD", false);
	const struct { const char *from, *to; bool hard; } cases[] = {
		{"Games.dsk", "Games.dsk", false},
		{"Games.DSK", "Games.DSK", false},
		{"Games.hfv", "Games.hfv", false},
		{"Games", "Games.dsk", false},			/* a bare volume: .dsk */
		{"Games.image", "Games.dsk", false},
		{"Games.bin", "Games.dsk", false},
		{"HD", "HD.hda", true},				/* partitioned: .hda */
		{"HD.img", "HD.img", true},			/* its own suffix stays */
		{"System 7.5.3", "System 7.5.3.dsk", false},	/* not a suffix: part of the name */
		{"folder/In Folder.dsk", "In Folder.dsk", false},
		{"a:b*c?d.dsk", "a-b-c-d.dsk", false},		/* what FAT can't hold */
		{"Caf\xc3\xa9.dsk", "Caf--.dsk", false},
		{".hidden.dsk", "-hidden.dsk", false},		/* never a hidden file */
		{"  spaced  .dsk", "- spaced.dsk", false},
		{".dsk", "Disk.dsk", false},
		{"0123456789012345678901234567890123456789012345678901234567890123456789.dsk",	/* cut to fit */
		 "01234567890123456789012345678901234567890123456789012345678.dsk", false},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		card_wipe();
		CHECK(upload(cases[i].from, cases[i].hard ? hard : disk, K800));
		CHECK_STR(disk_job.file, cases[i].to);
		CHECK(card_has(cases[i].to) && card_count() == 1);
		CHECK(disks_valid_file(disk_job.file));
	}

	/* A second and third of the same name don't replace the first */
	card_wipe();
	CHECK(upload("Games.dsk", disk, K800) && upload("Games.dsk", hard, K800) && upload("Games.dsk", disk, K800));
	CHECK(card_is("Games.dsk", disk, K800) && card_is("Games 2.dsk", hard, K800) && card_is("Games 3.dsk", disk, K800));
	free(disk), free(hard);
}

/* A DiskCopy 4.2 image: the disk inside is what's kept */
static void diskcopy(void)
{
	uint8_t *disk = hfs_disk(K800, "Floppy", false);
	buf_t image = dc42(disk, K800, 9600);
	const size_t pieces[] = {1, 83, 4096, image.n};
	for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
		card_wipe();
		CHECK(bring_in("Floppy.image", image.d, image.n, image.n, false, pieces[i]));
		CHECK(card_is("Floppy.dsk", disk, K800) && card_count() == 1);
	}

	card_wipe();
	CHECK_REFUSED(upload("Floppy.image", image.d, image.n - 9600 - 1000), "cut short");

	/* A 400K floppy from before HFS */
	set_be16(image.d + 84 + 1024, 0xd2d7);
	CHECK_REFUSED(upload("Floppy.image", image.d, image.n), "400K floppy");
	free(disk), free(image.d);
}

static void not_disks(void)
{
	uint8_t *junk = calloc(1, K800);
	card_wipe();
	CHECK_REFUSED(upload("letter.txt", junk, K800), "isn't a Mac disk image");
	CHECK(disk_job.state == JOB_FAILED);
	CHECK_SAYS(disk_job.why, "isn't a Mac disk image");
	CHECK_REFUSED(upload("tiny.dsk", junk, 3), "isn't a Mac disk image");
	CHECK_REFUSED(upload("empty.dsk", junk, 0), "isn't a Mac disk image");
	CHECK_REFUSED(upload("Mac OS X.dmg", junk, K800), "Mac OS X");
	CHECK_REFUSED(upload("Install.iso", junk, K800), "CD image");
	CHECK_REFUSED(upload("Install.toast", junk, K800), "CD image");
	CHECK_REFUSED(upload("Games.sit", junk, K800), "StuffIt");
	memcpy(junk, "SIT!", 4);
	CHECK_REFUSED(upload("Games", junk, K800), "StuffIt");
	memcpy(junk, "\x1f\x8b\x08\x00", 4);
	CHECK_REFUSED(upload("Games.dsk.gz", junk, K800), "compressed archive");
	memcpy(junk, "Rar!", 4);
	CHECK_REFUSED(upload("Games.rar", junk, K800), "compressed archive");
	free(junk);

	/* A real disk, too small to be one, or not all there */
	uint8_t *disk = hfs_disk(K800, "Games", false);
	CHECK_REFUSED(upload("Games.dsk", disk, 300 * 1024), "cut short");
	CHECK_REFUSED(bring_in("Games.dsk", disk, K800 - 5000, K800, false, 4096), "upload stopped");
	free(disk);
}

static void no_room(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false);
	card_wipe();
	stub_free_mb = 12;	/* 16 MB is always left free */
	CHECK_REFUSED(upload("Games.dsk", disk, K800), "12 MB free");
	CHECK_SAYS(why, "needs 800 KB");
	CHECK_REFUSED(bring_in("Huge.dsk", disk, K800, 4ULL * 1024 * 1024 * 1024, false, 4096), "bigger than 4 GB");

	/* In a zip, it's the disk's own size that counts */
	zip_t z = {0};
	zip_add(&z, "Games.dsk", disk, K800, ZIP_DEFLATED);
	zip_end(&z);
	CHECK_REFUSED(upload("Games.zip", z.file.d, z.file.n), "12 MB free");
	stub_free_mb = 17;
	CHECK(upload("Games.zip", z.file.d, z.file.n));
	zip_free(&z);
	free(disk);
}

/* A zip: the first disk in it is taken, whatever else is in there */
static void zips(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false), *other = hfs_disk(K800, "Other", false), *junk = calloc(1, K800);
	const uint8_t readme[] = "Drag the disk onto the Mini.";
	const size_t pieces[] = {1, 29, 4096, 1 << 20};

	for (int how = ZIP_STORED; how <= ZIP_STREAMED; how++) {
		zip_t z = {0};
		zip_add(&z, "Games/", NULL, 0, ZIP_STORED);
		zip_add(&z, "__MACOSX/Games/._Games.dsk", disk, K800, how);	/* a Mac's zip has these beside each file */
		zip_add(&z, "Games/.DS_Store", disk, K800, how);
		zip_add(&z, "Games/README.txt", readme, sizeof(readme), how);
		zip_add(&z, "Games/Manual.pdf", junk, K800, how);	/* big enough, and not a disk */
		zip_add(&z, "Games/Games.img", disk, K800, how);
		zip_add(&z, "Games/Other.dsk", other, K800, how);	/* only the first is taken */
		zip_end(&z);
		for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
			card_wipe();
			CHECK(bring_in("download.zip", z.file.d, z.file.n, z.file.n, false, pieces[i]));
			CHECK(card_is("Games.img", disk, K800) && card_count() == 1);
			CHECK_STR(disk_job.file, "Games.img");
		}
		/* Not all of it arrived */
		card_wipe();
		CHECK_REFUSED(bring_in("download.zip", z.file.d, z.file.n / 2, z.file.n, false, 4096), "stopped part way");
		zip_free(&z);
	}

	/* A DiskCopy image in a zip */
	buf_t image = dc42(disk, K800, 9600);
	zip_t z = {0};
	zip_add(&z, "Floppy.image", image.d, image.n, ZIP_DEFLATED);
	zip_end(&z);
	card_wipe();
	CHECK(upload("floppy.zip", z.file.d, z.file.n) && card_is("Floppy.dsk", disk, K800));
	zip_free(&z);
	free(image.d);

	/* Nothing in it to take */
	card_wipe();
	zip_add(&z, "README.txt", readme, sizeof(readme), ZIP_DEFLATED);
	zip_end(&z);
	CHECK_REFUSED(upload("notes.zip", z.file.d, z.file.n), "doesn't have a Mac disk image");
	zip_free(&z);

	zip_end(&z);	/* an empty zip isn't one to the Mini: it starts with the end */
	CHECK_REFUSED(upload("empty.zip", z.file.d, z.file.n), "isn't a Mac disk image");
	zip_free(&z);

	/* What's in it is something else: say what */
	zip_add(&z, "Mac OS X.dmg", junk, K800, ZIP_DEFLATED);
	zip_end(&z);
	CHECK_REFUSED(upload("osx.zip", z.file.d, z.file.n), "Mac OS X");
	zip_free(&z);

	zip_add(&z, "Games.dsk", disk, K800, ZIP_OTHER);
	zip_end(&z);
	CHECK_REFUSED(upload("bzip.zip", z.file.d, z.file.n), "can't open");
	zip_free(&z);

	/* Damaged on the way */
	zip_add(&z, "README.txt", readme, sizeof(readme), ZIP_STORED);
	zip_add(&z, "Games.dsk", disk, K800, ZIP_DEFLATED);
	zip_end(&z);
	memcpy(z.file.d + 30 + strlen("README.txt") + sizeof(readme), "oops", 4);	/* where the second header is */
	CHECK_REFUSED(upload("bad.zip", z.file.d, z.file.n), "zip file is damaged");
	zip_free(&z);
	free(disk), free(other), free(junk);
}

/* The page packs an upload itself (CompressionStream), whatever the file is */
static void packed_uploads(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false);
	buf_t packed = pack(disk, K800);
	const size_t pieces[] = {1, 4096, packed.n};
	for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
		card_wipe();
		CHECK(bring_in("Games.dsk", packed.d, packed.n, K800, true, pieces[i]));
		CHECK(card_is("Games.dsk", disk, K800) && card_count() == 1);
	}
	card_wipe();
	CHECK_REFUSED(bring_in("Games.dsk", packed.d, packed.n - 100, K800, true, 4096), "upload stopped");
	packed.d[0] |= 6;	/* a kind of block there isn't */
	CHECK_REFUSED(bring_in("Games.dsk", packed.d, packed.n, K800, true, 4096), "damaged on the way");
	free(packed.d);

	zip_t z = {0};
	zip_add(&z, "Games.dsk", disk, K800, ZIP_STREAMED);
	zip_end(&z);
	packed = pack(z.file.d, z.file.n);
	CHECK(bring_in("Games.zip", packed.d, packed.n, z.file.n, true, 4096));
	CHECK(card_is("Games.dsk", disk, K800) && card_count() == 1);
	free(packed.d), free(disk);
	zip_free(&z);
}

/* Giving up part way leaves nothing, and the next one starts clean */
static void giving_up(void)
{
	uint8_t *disk = hfs_disk(K800, "Games", false);
	card_wipe();
	CHECK(disks_in_begin("Games.dsk", K800, false, why, sizeof(why)));
	CHECK(disks_in_feed(disk, 100000, why, sizeof(why)));
	CHECK(card_has("Games.dsk.part"));
	disks_in_abort();
	CHECK(card_count() == 0);
	CHECK(!disks_in_feed(disk, 100, why, sizeof(why)));
	CHECK(!disks_in_end(why, sizeof(why)));

	/* One begun while another was coming in takes its place */
	CHECK(disks_in_begin("First.dsk", K800, false, why, sizeof(why)));
	CHECK(disks_in_feed(disk, 100000, why, sizeof(why)));
	CHECK(upload("Second.dsk", disk, K800));
	CHECK(card_has("Second.dsk") && card_count() == 1);

	/* What a power cut left is cleared at the next start */
	card_put("Left.dsk.part", disk, 1000);
	disks_clean_up();
	CHECK(card_has("Second.dsk") && card_count() == 1);

	/* One job at a time */
	CHECK(disks_job_claim(JOB_UPLOAD, "a", 0));
	uint32_t id = disk_job.id;
	CHECK(!disks_job_claim(JOB_LINK, "b", 0));
	disks_job_finish(false, "It stopped.");
	CHECK(disk_job.state == JOB_FAILED);
	CHECK_STR(disk_job.why, "It stopped.");
	CHECK(disks_job_claim(JOB_LINK, "b", 0) && disk_job.id != id && !disk_job.why[0]);
	disks_job_finish(true, NULL);
	free(disk);
}

/* ---------------------------------------------------------------- the list */

static disk_info_t list[DISKS_MAX];
static int count;

static disk_info_t *listed(const char *file)
{
	count = disks_list(list, DISKS_MAX);
	for (int i = 0; i < count; i++)
		if (strcmp(list[i].file, file) == 0) return &list[i];
	return NULL;
}

/* The files in the order the list gives them, as "a, b, c" */
static const char *order(void)
{
	static char text[600];
	text[0] = 0;
	count = disks_list(list, DISKS_MAX);
	for (int i = 0; i < count; i++) snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s%s", i ? ", " : "", list[i].file);
	return text;
}

static const char *startup(void)
{
	static char file[80];
	disks_startup(file, sizeof(file));
	return file;
}

static void put_disk(const char *file, const char *name, bool boots)
{
	uint8_t *d = hfs_disk(K800, name, boots);
	card_put(file, d, K800);
	free(d);
}

static void what_counts_as_a_disk(void)
{
	card_wipe();
	CHECK(disks_list(list, DISKS_MAX) == 0 && !disks_any_bootable());
	CHECK_STR(startup(), "");

	uint8_t *junk = calloc(1, K800), *hard = partitioned_disk(K800, "Macintosh HD", true), *plus = hfsplus_disk(K800, true);
	put_disk("games.dsk", "Games", false);
	card_put("hard.HDA", hard, K800);
	card_put("plus.img", plus, K800);
	card_put("pc.img", junk, K800);			/* a PC's disk image */
	card_put("PERFORMA.ROM", junk, K800);
	put_disk("games.txt", "Games", false);		/* not a disk's name */
	put_disk("._games.dsk", "Games", false);	/* a Mac's hidden file */
	card_put("small.dsk", hard, 300 * 1024);	/* smaller than any floppy */
	mkdir(on_card("folder.dsk"), 0755);
	CHECK(disks_set_startup("hard.HDA"));
	CHECK_STR(order(), "hard.HDA, games.dsk, plus.img");
	rmdir(on_card("folder.dsk"));

	disk_info_t *d = listed("hard.HDA");
	CHECK(d && d->boots && d->startup && d->mounted && !d->ours && !d->marked && d->size == K800);
	CHECK_STR(d->name, "Macintosh HD");
	d = listed("games.dsk");
	CHECK(d && !d->boots && !d->startup && d->mounted);
	CHECK_STR(d->name, "Games");
	d = listed("plus.img");	/* its own name is out of reach: the file's stands in */
	CHECK(d && d->boots);
	CHECK_STR(d->name, "plus");

	/* The Mac's own letters, as the page shows them; nothing it can't show */
	put_disk("names.dsk", "Caf\x8e \xa5 \xb9\x01\x7f", false);
	CHECK_STR(listed("names.dsk")->name, "Caf\xc3\xa9 \xe2\x80\xa2 \xcf\x80");
	put_disk("long.dsk", "A volume name of 27 letters and then some more", false);
	CHECK_STR(listed("long.dsk")->name, "A volume name of 27 letters");

	CHECK(disks_valid_file("games.dsk") && disks_valid_file("hard.HDA") && disks_valid_file("pc.img"));
	CHECK(!disks_valid_file("") && !disks_valid_file("gone.dsk") && !disks_valid_file("games.txt"));
	CHECK(!disks_valid_file("._games.dsk") && !disks_valid_file("../card/games.dsk") && !disks_valid_file("PERFORMA.ROM"));

	/* No card, no disks */
	stub_card = CARD_MISSING;
	CHECK(disks_list(list, DISKS_MAX) == 0 && !disks_any_bootable());
	stub_card = CARD_OK;

	/* More disks than the list holds: it stops, and doesn't run over */
	card_wipe();
	char file[32];
	for (int i = 0; i < DISKS_MAX + 4; i++) {
		snprintf(file, sizeof(file), "disk%02d.dsk", i);
		put_disk(file, file, false);
	}
	CHECK(disks_list(list, DISKS_MAX) == DISKS_MAX);
	CHECK(disks_list(list, 3) == 3);
	free(junk), free(hard), free(plus);
}

static void startup_disk(void)
{
	card_wipe();
	put_disk("zebra.dsk", "Zebra", true);
	put_disk("apple.dsk", "apple", true);
	put_disk("Banana.dsk", "Banana", false);
	put_disk("cherry.dsk", "Cherry", false);

	/* Nothing chosen: the first that can */
	CHECK(disks_any_bootable());
	CHECK(listed(startup())->boots);

	/* Ours, when it's there; then the rest by the Mac's names, either case */
	put_disk(OURS, "Macintosh HD", true);
	CHECK_STR(order(), OURS ", apple.dsk, Banana.dsk, cherry.dsk, zebra.dsk");
	CHECK(listed(OURS)->ours && listed(OURS)->startup && !listed("apple.dsk")->startup);

	/* The owner's choice */
	CHECK(disks_set_startup("zebra.dsk"));
	CHECK_STR(order(), "zebra.dsk, " OURS ", apple.dsk, Banana.dsk, cherry.dsk");
	CHECK_STR(startup(), "zebra.dsk");
	CHECK(!listed(OURS)->startup);

	/* A choice that can't start the Mac, or isn't there any more, doesn't count */
	CHECK(disks_set_startup("Banana.dsk"));
	CHECK_STR(startup(), OURS);
	CHECK(disks_set_startup("gone.dsk"));
	CHECK_STR(startup(), OURS);
	CHECK(disks_set_startup(NULL) && disks_set_startup(NULL));
	CHECK_STR(startup(), OURS);

	/* Removing the chosen disk forgets the choice: a new disk of its name isn't chosen */
	CHECK(disks_set_startup("zebra.dsk"));
	CHECK(disks_remove("zebra.dsk") && !card_has("zebra.dsk"));
	put_disk("zebra.dsk", "Zebra", true);
	CHECK_STR(startup(), OURS);
	CHECK(!disks_remove("gone.dsk") && !disks_remove("../card/apple.dsk") && card_has("apple.dsk"));

	/* No disk that can start the Mac */
	card_wipe();
	put_disk("Banana.dsk", "Banana", false);
	CHECK(!disks_any_bootable());
	CHECK_STR(startup(), "");
}

static void mounting(void)
{
	card_wipe();
	put_disk(OURS, "Macintosh HD", true);
	put_disk("apple.dsk", "Apple", true);
	put_disk("banana.dsk", "Banana", false);
	put_disk("cherry.dsk", "Cherry", false);

	/* Unmounted disks go last, and stay on the card */
	CHECK(disks_set_mounted("banana.dsk", false));
	CHECK_STR(order(), OURS ", apple.dsk, cherry.dsk, banana.dsk");
	CHECK(!listed("banana.dsk")->mounted && listed("cherry.dsk")->mounted && card_has("banana.dsk"));
	CHECK(disks_set_mounted("banana.dsk", false));	/* again changes nothing */
	CHECK(disks_set_mounted("cherry.dsk", false));
	CHECK_STR(order(), OURS ", apple.dsk, banana.dsk, cherry.dsk");
	CHECK(disks_set_mounted("banana.dsk", true) && disks_set_mounted("banana.dsk", true));
	CHECK_STR(order(), OURS ", apple.dsk, banana.dsk, cherry.dsk");
	CHECK(listed("banana.dsk")->mounted && !listed("cherry.dsk")->mounted);

	/* A name that starts another's isn't taken for it */
	put_disk("cherry.dsk 2.dsk", "Cherry 2", false);
	put_disk("herry.dsk", "Herry", false);
	CHECK(listed("cherry.dsk 2.dsk")->mounted && listed("herry.dsk")->mounted);
	unlink(on_card("cherry.dsk 2.dsk")), unlink(on_card("herry.dsk"));

	/* An unmounted disk doesn't start up the Mac, chosen or not */
	CHECK(disks_set_startup("apple.dsk"));
	CHECK_STR(startup(), "apple.dsk");
	CHECK(disks_set_mounted("apple.dsk", false));
	CHECK_STR(startup(), OURS);
	CHECK(!listed("apple.dsk")->mounted && !listed("apple.dsk")->startup);

	/* ...unless no mounted one can: a Mac beats no Mac */
	CHECK(disks_set_mounted(OURS, false));
	CHECK_STR(startup(), OURS);
	CHECK(listed(OURS)->mounted && listed(OURS)->startup);
	unlink(on_card(OURS));
	CHECK_STR(startup(), "apple.dsk");

	/* A disk that comes in is mounted, even one named as a disk unmounted before */
	uint8_t *disk = hfs_disk(K800, "Cherry", false);
	unlink(on_card("cherry.dsk"));
	CHECK(upload("cherry.dsk", disk, K800));
	CHECK(listed("cherry.dsk")->mounted);
	/* and so is one of a removed disk's name */
	CHECK(disks_set_mounted("cherry.dsk", false) && disks_remove("cherry.dsk"));
	put_disk("cherry.dsk", "Cherry", false);
	CHECK(listed("cherry.dsk")->mounted);
	free(disk);

	/* Every disk the list can hold, unmounted and mounted again */
	card_wipe();
	char file[100];
	for (int i = 0; i < DISKS_MAX; i++) {
		snprintf(file, sizeof(file), "%072d-%02d.dsk", 0, i);	/* as long as a name can be */
		CHECK(strlen(file) == 79);
		put_disk(file, "Disk", false);
		CHECK(disks_set_mounted(file, false));
	}
	count = disks_list(list, DISKS_MAX);
	CHECK(count == DISKS_MAX);
	for (int i = 0; i < count; i++) CHECK(!list[i].mounted);
	for (int i = 0; i < DISKS_MAX; i++) {
		snprintf(file, sizeof(file), "%072d-%02d.dsk", 0, i);
		CHECK(disks_set_mounted(file, true));
	}
	count = disks_list(list, DISKS_MAX);
	for (int i = 0; i < count; i++) CHECK(list[i].mounted);
}

/* What the Mac was given at its start tells what a restart would change.
 * (Once told, it stays told: this test comes after the ones above.) */
static void pending(void)
{
	card_wipe();
	put_disk(OURS, "Macintosh HD", true);
	put_disk("apple.dsk", "Apple", false);
	put_disk("banana.dsk", "Banana", false);
	CHECK(disks_set_mounted("banana.dsk", false));

	/* Before the Mac starts nothing is pending, and any disk may be open */
	CHECK(!listed("apple.dsk")->pending && !listed("banana.dsk")->pending);
	CHECK(disks_is_open("apple.dsk") && disks_is_open("banana.dsk"));

	disks_given(NULL);
	disks_given(OURS);
	disks_given("apple.dsk");
	CHECK(disks_is_open(OURS) && disks_is_open("apple.dsk") && !disks_is_open("banana.dsk"));
	CHECK(!listed(OURS)->pending && !listed("apple.dsk")->pending && !listed("banana.dsk")->pending);

	CHECK(disks_set_mounted("apple.dsk", false) && disks_set_mounted("banana.dsk", true));
	CHECK(listed("apple.dsk")->pending && listed("banana.dsk")->pending && !listed(OURS)->pending);
	CHECK(disks_is_open("apple.dsk") && !disks_is_open("banana.dsk"));	/* until the restart */

	CHECK(disks_set_mounted("apple.dsk", true) && disks_set_mounted("banana.dsk", false));
	CHECK(!listed("apple.dsk")->pending && !listed("banana.dsk")->pending);
}

/* ---------------------------------------------------------------- deleting at the next start */

static void marks(void)
{
	card_wipe();
	put_disk(OURS, "Macintosh HD", true);
	put_disk("apple.dsk", "Apple", true);
	put_disk("banana.dsk", "Banana", false);
	put_disk("cherry.dsk", "Cherry", false);
	CHECK(!disks_marked_any());

	CHECK(disks_mark("banana.dsk", true));
	CHECK(disks_marked_any() && listed("banana.dsk")->marked && !listed("apple.dsk")->marked);
	CHECK(card_has("banana.dsk") && card_has(".delete/banana.dsk"));
	CHECK(disks_mark("banana.dsk", false) && disks_mark("banana.dsk", false));
	CHECK(!disks_marked_any() && !listed("banana.dsk")->marked);
	CHECK(!disks_mark("gone.dsk", true) && !disks_mark("../card/apple.dsk", true) && !disks_marked_any());

	/* Four marked. One is the startup disk and unmounted; one is replaced by
	 * another disk of its name before the restart; one is taken off the card. */
	CHECK(disks_set_startup("apple.dsk") && disks_set_mounted("apple.dsk", false));
	CHECK(disks_mark("apple.dsk", true) && disks_mark("banana.dsk", true) && disks_mark("cherry.dsk", true));
	uint8_t *bigger = hfs_disk(K800 + 512, "Banana", false);
	card_put("banana.dsk", bigger, K800 + 512);
	free(bigger);
	CHECK(!listed("banana.dsk")->marked && listed("cherry.dsk")->marked);
	unlink(on_card("cherry.dsk"));
	CHECK(disks_mark(OURS, true) && disks_mark(OURS, false));	/* thought better of */

	/* No card yet: nothing happens, and it isn't counted as done */
	stub_card = CARD_MISSING;
	disks_delete_marked();
	stub_card = CARD_OK;
	CHECK(card_has("apple.dsk"));

	disks_delete_marked();
	CHECK(!card_has("apple.dsk") && card_has("banana.dsk") && card_has(OURS));
	CHECK(!card_has(".delete"));
	CHECK_STR(order(), OURS ", banana.dsk");
	CHECK(!listed("banana.dsk")->marked);

	/* The deleted disk's choices went with it */
	put_disk("apple.dsk", "Apple", true);
	CHECK_STR(startup(), OURS);
	CHECK(listed("apple.dsk")->mounted);

	/* Only once a start: a disk marked after that waits for the next */
	CHECK(disks_mark("banana.dsk", true));
	disks_delete_marked();
	CHECK(card_has("banana.dsk") && listed("banana.dsk")->marked && disks_marked_any());
}

static void sizes(void)
{
	const struct { uint64_t bytes; const char *text; } cases[] = {
		{0, "0 KB"},
		{400 * 1024, "400 KB"},
		{1024 * 1024 - 1, "1023 KB"},
		{1024 * 1024, "1 MB"},
		{500ULL * 1024 * 1024, "500 MB"},
		{1024ULL * 1024 * 1024 - 1, "1023 MB"},
		{1024ULL * 1024 * 1024, "1.0 GB"},
		{1843ULL * 1024 * 1024, "1.8 GB"},
		{32ULL * 1024 * 1024 * 1024, "32.0 GB"},
	};
	char text[24];
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		disks_size_text(cases[i].bytes, text, sizeof(text));
		CHECK_STR(text, cases[i].text);
	}
}

int main(void)
{
	RUN(plain_disks);
	RUN(names);
	RUN(diskcopy);
	RUN(not_disks);
	RUN(no_room);
	RUN(zips);
	RUN(packed_uploads);
	RUN(giving_up);
	RUN(what_counts_as_a_disk);
	RUN(startup_disk);
	RUN(mounting);
	RUN(pending);
	RUN(marks);
	RUN(sizes);
	return DONE();
}
