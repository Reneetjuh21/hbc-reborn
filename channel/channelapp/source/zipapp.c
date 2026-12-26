#include <errno.h>
#include <inttypes.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "../config.h"
#include "unzip.h"
#include "zipapp.h"

#ifdef _WIN32
#define MKDIR(path) mkdir(path)
#else
#define MKDIR(path) mkdir(path, 0777)
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

#define ENTRIES_MAX 1024
// Cave Story in the shop has 4731.
#define SHOP_ENTRIES_MAX 8192
#define NAME_SIZE 256
// The apps folder, a name and ".part".
#define PATH_SIZE (NAME_SIZE + 256)
#define PART ".part"
#define CHUNK (8 * 1024)

// The list of an install that is replacing files, in the apps folder: a line
// "CRC-32 size name" per file, then the CRC-32 of the lines. While it is
// there every file not yet replaced has its new version beside it, whole, as
// NAME.part; zipapp_recover finishes from that after a power cut. Files are
// copied over, not renamed: FAT's rename writes two directory entries, and a
// cut between them can leave two names on one file's data, or none.
// Names are inside the apps folder; under the second head, of a shop's app,
// they are inside the folder that holds the apps folder.
#define LIST_NAME "zip-install.txt"
#define LIST_HEAD "HBC ZIP install 1\n"
#define LIST_HEAD_SHOP "HBC ZIP install 2\n"   // as long
#define LIST_LINE (8 + 1 + 10 + 1 + NAME_SIZE)
#define LIST_MAX (sizeof(LIST_HEAD) + (SHOP_ENTRIES_MAX + 1) * LIST_LINE)

// Names that stay inside the app's folder and mean the same on FAT: no
// ".." or other folder of only dots, no empty one, no absolute path, drive or
// backslash. NAME.part is this file's own.
static bool name_ok(const char *name) {
	size_t len = strlen(name);
	const char *p, *from = name;

	if (!len || name[0] == '/' || strstr(name, "//"))
		return false;
	for (p = name; ; ++p) {
		if (!*p || *p == '/') {
			if (p != from && strspn(from, ".") >= (size_t) (p - from))
				return false;
			from = p + 1;
			if (!*p)
				break;
		} else if ((unsigned char) *p < 0x20 || *p == '\\' || *p == ':')
			return false;
	}
	return len < sizeof(PART) || strcasecmp(name + len - (sizeof(PART) - 1), PART);
}

static int entry_info(unzFile uf, unz_file_info *fi, char *name) {
	return unzGetCurrentFileInfo(uf, fi, name, NAME_SIZE, NULL, 0, NULL, 0) == UNZ_OK ?
			0 : -EBADMSG;
}

bool zipapp_check(const uint8_t *data, size_t data_len, char *dirname, uint32_t *bytes) {
	unz_global_info gi;
	unz_file_info fi;
	char name[NAME_SIZE];
	uint64_t total = 0;
	size_t dir_len = 0;
	int boots = 0;
	bool ret = false;
	uLong i;
	unzFile uf = unzOpen((void *) data, data_len);

	dirname[0] = 0;
	*bytes = 0;
	if (!uf)
		return false;

	if (unzGetGlobalInfo(uf, &gi) != UNZ_OK || gi.number_entry < 2 ||
			gi.number_entry > ENTRIES_MAX)
		goto out;

	for (i = 0; i < gi.number_entry; ++i) {
		if ((i && unzGoToNextFile(uf) != UNZ_OK) || entry_info(uf, &fi, name))
			goto out;
		// Bit 0: encrypted.
		if (!name_ok(name) || (fi.flag & 1)) {
			gprintf("refused entry '%s'\n", name);
			goto out;
		}
		if (!fi.uncompressed_size)
			continue;

		total += fi.uncompressed_size;
		if (!dir_len) {
			const char *p = strchr(name, '/');

			if (!p)
				goto out;
			dir_len = p - name + 1;
			memcpy(dirname, name, dir_len);
			dirname[dir_len] = 0;
		} else if (strncmp(name, dirname, dir_len)) {
			goto out;
		}
		if (!strcasecmp(name + dir_len, "boot.elf") || !strcasecmp(name + dir_len, "boot.dol") ||
				!strcasecmp(name + dir_len, "theme.zip"))
			++boots;
	}

	// The sizes are the ZIP's word, 32 bits each: their sum must not wrap.
	if (dir_len && boots == 1 && total <= UINT32_MAX) {
		dirname[dir_len - 1] = 0;
		*bytes = total;
		ret = true;
	}

out:
	unzClose(uf);
	return ret;
}

typedef struct {
	const char *apps_dir;
	const char *base;       // what the names are inside of
	const char *slug;       // a shop's app: its folder; else NULL
	uint64_t need, largest;
	uint32_t cluster;
	uint8_t *buf;
	char *list;
	size_t list_len, list_size;
	char (*kept)[NAME_SIZE];   // a shop's app: what it brings that is there already
	int kept_count;
	char *made;             // the folders this install made, each with its 0
	size_t made_len;
	zipapp_progress progress;
	void *arg;
	uint64_t done;
} install;

// Remembers a folder made, for a failure to take away again. Without memory
// for it, it stays.
static void note_made(install *in, const char *path) {
	size_t n = strlen(path) + 1;
	char *more = realloc(in->made, in->made_len + n);

	if (!more)
		return;
	in->made = more;
	memcpy(more + in->made_len, path, n);
	in->made_len += n;
}

static void remove_made(install *in) {
	size_t end = in->made_len, at;

	while (end) {   // the last made first: the innermost
		for (at = end - 1; at && in->made[at - 1]; --at)
			;
		rmdir(in->made + at);
		end = at;
	}
	in->made_len = 0;
}

static int make_parents(install *in, char *path) {
	char *p = path + strlen(in->base);
	struct stat st;
	int err = 0;

	while (!err && (p = strchr(p + 1, '/'))) {
		*p = 0;
		if (stat(path, &st)) {
			err = MKDIR(path) ? -(errno ? errno : EIO) : 0;
			if (!err)
				note_made(in, path);
		} else if (!S_ISDIR(st.st_mode))
			err = -ENOTDIR;
		*p = '/';
	}
	return err;
}

static int last_error(int otherwise) {
	return -(errno ? errno : otherwise);
}

static int write_all(int fd, const void *data, size_t len) {
	errno = 0;
	// A full card can also show as a short write without an errno.
	return write(fd, data, len) == (ssize_t) len ? 0 : last_error(ENOSPC);
}

static int create(const char *path) {
	int fd;

	errno = 0;
	fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_BINARY, 0666);
	return fd < 0 ? last_error(EIO) : fd;
}

// Whether path holds exactly these bytes. Read from the card: libdvm says
// nothing of a write that failed as its cache was flushed.
static bool holds(const char *path, uint32_t size, uint32_t crc, uint8_t *buf) {
	uint32_t done = 0;
	uLong sum = crc32(0, NULL, 0);
	struct stat st;
	int n, fd;

	if (stat(path, &st) || !S_ISREG(st.st_mode) || (uint64_t) st.st_size != size)
		return false;
	fd = open(path, O_RDONLY | O_BINARY);
	if (fd < 0)
		return false;
	while ((n = read(fd, buf, CHUNK)) > 0) {
		sum = crc32(sum, buf, n);
		done += n;
	}
	close(fd);
	return !n && done == size && (uint32_t) sum == crc;
}

// Every byte is written twice, first beside its place and then to it.
static void add_progress(install *in, uint32_t n) {
	uint32_t before = in->done / 2;

	in->done += n;
	if (in->progress)
		in->progress(in->arg, in->done / 2 - before);
}

// One entry to path, checked: all its bytes, and their CRC.
static int unpack(unzFile uf, const unz_file_info *fi, const char *path, install *in) {
	uint32_t done = 0;
	int n, fd, err = 0;

	if (unzOpenCurrentFile(uf) != UNZ_OK)
		return -EBADMSG;

	fd = create(path);
	if (fd < 0) {
		unzCloseCurrentFile(uf);
		return fd;
	}

	while ((n = unzReadCurrentFile(uf, in->buf, CHUNK)) > 0) {
		err = write_all(fd, in->buf, n);
		if (err)
			break;
		done += n;
		add_progress(in, n);
	}
	errno = 0;
	if (close(fd) && !err)
		err = last_error(EIO);
	// The CRC is only compared once every byte was read, so count them too.
	if ((unzCloseCurrentFile(uf) != UNZ_OK || n < 0 || done != fi->uncompressed_size) && !err)
		err = -EBADMSG;
	if (!err && !holds(path, fi->uncompressed_size, fi->crc, in->buf))
		err = -EIO;
	return err;
}

static int copy(const char *from, const char *to, install *in) {
	int n, err, out, fd = open(from, O_RDONLY | O_BINARY);

	if (fd < 0)
		return -EIO;
	out = err = create(to);
	if (out >= 0) {
		err = 0;
		while (!err && (n = read(fd, in->buf, CHUNK)) != 0) {
			err = n < 0 ? -EIO : write_all(out, in->buf, n);
			if (!err)
				add_progress(in, n);
		}
		errno = 0;
		if (close(out) && !err)
			err = last_error(EIO);
	}
	close(fd);
	return err;
}

static int make_paths(const install *in, const char *name, char *path, char *part) {
	if ((size_t) snprintf(path, PATH_SIZE, "%s/%s", in->base, name) >=
			PATH_SIZE - sizeof(PART))
		return -ENAMETOOLONG;
	snprintf(part, PATH_SIZE, "%.*s" PART, (int) (PATH_SIZE - sizeof(PART)), path);
	return 0;
}

// Puts NAME.part in its place. The .part goes only once the copy is right,
// so this can be cut off anywhere and done again. -EBADMSG: neither is whole.
static int replace(install *in, const char *name, uint32_t size, uint32_t crc) {
	char path[PATH_SIZE], part[PATH_SIZE];
	struct stat st;
	int err = make_paths(in, name, path, part);

	if (err)
		return err;
	// Replaced before the cut, or the app was deleted or changed since.
	if (stat(part, &st))
		return 0;
	if (!holds(path, size, crc, in->buf)) {
		if (!holds(part, size, crc, in->buf))
			return -EBADMSG;
		err = copy(part, path, in);
		if (!err && !holds(path, size, crc, in->buf))
			err = -EIO;
		if (err)
			return err;
	}
	errno = 0;
	return unlink(part) ? last_error(EIO) : 0;
}

// Every file of the list, which is then removed. After an error the list and
// the .part files stay for the next try, except for a file that is lost.
static int finish(install *in, char *list) {
	char path[PATH_SIZE], name[NAME_SIZE], *line = list + sizeof(LIST_HEAD) - 1, *end;
	int err, lost = 0;

	for (; (end = strchr(line, '\n')); line = end + 1) {
		uint32_t crc, size;
		int at = 0;

		if (sscanf(line, "%8" SCNx32 " %10" SCNu32 "%n", &crc, &size, &at) != 2 ||
				line[at++] != ' ' || end - (line + at) >= NAME_SIZE)
			return -EBADMSG;
		memcpy(name, line + at, end - (line + at));
		name[end - (line + at)] = 0;
		if (!name_ok(name))
			return -EBADMSG;
		err = replace(in, name, size, crc);
		if (err == -EBADMSG)
			lost = err;
		else if (err)
			return err;
	}
	snprintf(path, sizeof(path), "%s/" LIST_NAME, in->apps_dir);
	errno = 0;
	return unlink(path) ? last_error(EIO) : lost;
}

static int write_list(install *in) {
	char path[PATH_SIZE];
	int fd, err;

	in->list_len += snprintf(in->list + in->list_len, in->list_size - in->list_len,
			"%08" PRIx32, (uint32_t) crc32(0, (const Bytef *) in->list, in->list_len));
	snprintf(path, sizeof(path), "%s/" LIST_NAME, in->apps_dir);
	fd = create(path);
	if (fd < 0)
		return fd;
	err = write_all(fd, in->list, in->list_len);
	errno = 0;
	if (close(fd) && !err)
		err = last_error(EIO);
	if (!err && !holds(path, in->list_len, crc32(0, (const Bytef *) in->list, in->list_len),
			in->buf))
		err = -EIO;
	if (err)
		unlink(path);
	return err;
}

// The folder that holds the apps folder.
static int parent_of(const char *apps_dir, char *base) {
	char *p;

	if ((size_t) snprintf(base, PATH_SIZE, "%s", apps_dir) >= PATH_SIZE)
		return -ENAMETOOLONG;
	p = strrchr(base, '/');
	if (!p || strcasecmp(p, "/apps"))
		return -EINVAL;
	*p = 0;
	return 0;
}

int zipapp_recover(const char *apps_dir) {
	install in = { .apps_dir = apps_dir, .base = apps_dir };
	char path[PATH_SIZE], base[PATH_SIZE];
	struct stat st;
	char *list = NULL;
	size_t len, body;
	unsigned long sum;
	int fd, err = -ENOMEM;
	bool good = false;

	snprintf(path, sizeof(path), "%s/" LIST_NAME, apps_dir);
	if (stat(path, &st))
		return 0;
	len = st.st_size;
	in.buf = malloc(CHUNK);
	if (len < LIST_MAX)
		list = malloc(len + 1);
	if (!in.buf || (len < LIST_MAX && !list))
		goto out;

	if (list) {
		err = -EIO;
		fd = open(path, O_RDONLY | O_BINARY);
		if (fd < 0)
			goto out;
		if (read(fd, list, len) != (ssize_t) len) {
			close(fd);
			goto out;
		}
		close(fd);
		list[len] = 0;
		body = len > 8 ? len - 8 : 0;
		if (!strncmp(list, LIST_HEAD_SHOP, sizeof(LIST_HEAD) - 1) && !parent_of(apps_dir, base))
			in.base = base;
		if (body >= sizeof(LIST_HEAD) - 1 &&
				(in.base == base || !memcmp(list, LIST_HEAD, sizeof(LIST_HEAD) - 1)) &&
				list[body - 1] == '\n' && strlen(list) == len) {
			sum = strtoul(list + body, NULL, 16);
			list[body] = 0;
			good = sum == crc32(0, (const Bytef *) list, body);
		}
	}
	if (good) {
		err = finish(&in, list);
		if (!err)
			err = 1;
	} else {
		// Cut off while it was written: nothing had been replaced yet.
		err = unlink(path) ? -EIO : 0;
	}

out:
	free(list);
	free(in.buf);
	return err;
}

// ---- A shop's app ---------------------------------------------------------------

// Where a file of a shop's ZIP belongs.
enum { TO_APP, TO_FOLDER, TO_KEEP, TO_NOWHERE, TO_REFUSE };

// Another way to write a protected folder on FAT: "private." and "private "
// are "private", and HOMEBR~1 is a longer name's.
static bool shop_name_ok(const char *name) {
	const char *p;

	if (!name_ok(name))
		return false;
	for (p = name; *p; ++p)
		if (((*p == '.' || *p == ' ') && (!p[1] || p[1] == '/')) ||
				(*p == '~' && p[1] >= '0' && p[1] <= '9'))
			return false;
	return true;
}

static bool is_top(const char *name, size_t len, const char *const *names) {
	for (; *names; ++names)
		if (strlen(*names) == len && !strncasecmp(name, *names, len))
			return true;
	return false;
}

// TO_KEEP: only where there is nothing yet, as it is another app's or could
// be the user's; unit gets what must not be there: a file at the top, or
// "apps/NAME". unit may be NULL.
static int shop_place(const char *slug, const char *name, char *unit) {
	// Saves, BootMii, HBC's own files, a Wii U's, and an emulated NAND's.
	static const char *const never[] = { "private", "bootmii", "hbc", "wiiu", "title", "ticket",
			"shared1", "shared2", "sys", "import", "meta", "tmp", NULL };
	static const char *const never_file[] = { "apps", "boot.dol", "boot.elf", "bootmini.elf",
			"private", "bootmii", "hbc", NULL };
	static const char *const nothing[] = { "__MACOSX", NULL };
	const char *slash = strchr(name, '/'), *second;
	size_t top = slash ? (size_t) (slash - name) : strlen(name);

	if (!slash) {
		if (is_top(name, top, never_file))
			return TO_REFUSE;
		if (unit)
			strcpy(unit, name);
		return TO_KEEP;
	}
	if (is_top(name, top, nothing))
		return TO_NOWHERE;
	if (is_top(name, top, never))
		return TO_REFUSE;
	if (top != 4 || strncasecmp(name, "apps", 4))
		return TO_FOLDER;
	second = strchr(slash + 1, '/');
	if (!second)
		return TO_REFUSE;   // a file in the apps folder: the install's list
	if (strlen(slug) == (size_t) (second - slash - 1) &&
			!strncasecmp(slash + 1, slug, second - slash - 1))
		return TO_APP;
	if (unit)
		snprintf(unit, NAME_SIZE, "%.*s", (int) (second - name), name);
	return TO_KEEP;
}

// Notes what a shop's ZIP brings that is there already, before anything is
// written: its own files would be there after that.
static int find_kept(unzFile uf, uLong entries, install *in) {
	char name[NAME_SIZE], unit[NAME_SIZE], path[PATH_SIZE];
	unz_file_info fi;
	struct stat st;
	uLong i;
	int k;

	in->kept = malloc(ZIPAPP_KEPT_MAX * sizeof(in->kept[0]));
	if (!in->kept)
		return -ENOMEM;
	if (unzGoToFirstFile(uf) != UNZ_OK)
		return -EBADMSG;
	for (i = 0; i < entries; ++i) {
		if ((i && unzGoToNextFile(uf) != UNZ_OK) || entry_info(uf, &fi, name))
			return -EBADMSG;
		if (!fi.uncompressed_size)
			continue;
		if (!shop_name_ok(name))
			return -EINVAL;
		switch (shop_place(in->slug, name, unit)) {
		case TO_REFUSE:
			return -EPERM;
		case TO_KEEP:
			break;
		default:
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s", in->base, unit);
		for (k = 0; k < in->kept_count && strcasecmp(in->kept[k], unit); ++k)
			;
		if (k < in->kept_count || stat(path, &st))
			continue;
		if (in->kept_count == ZIPAPP_KEPT_MAX)
			return -E2BIG;
		strcpy(in->kept[in->kept_count++], unit);
	}
	return 0;
}

// Whether a file of the ZIP is not installed.
static bool left_out(const install *in, const char *name) {
	char unit[NAME_SIZE];
	int k, to;

	if (!in->slug)
		return false;
	to = shop_place(in->slug, name, unit);
	if (to != TO_KEEP)
		return to == TO_NOWHERE;
	for (k = 0; k < in->kept_count; ++k)
		if (!strcasecmp(in->kept[k], unit))
			return true;
	return false;
}

static bool note_extra(zipapp_shop *info, const char *name, bool folder) {
	char item[NAME_SIZE + 4];
	const char *p;
	size_t used = strlen(info->extra), n;

	n = snprintf(item, sizeof(item), folder ? "/%s/" : "/%s", name);
	for (p = info->extra; (p = strstr(p, item)); p += n)
		if ((p == info->extra || p[-1] == ' ') && (!p[n] || p[n] == ','))
			return true;
	if (used + n + 3 > sizeof(info->extra))
		return false;
	snprintf(info->extra + used, sizeof(info->extra) - used, "%s%s", used ? ", " : "", item);
	return true;
}

int zipapp_shop_check(const uint8_t *data, size_t data_len, const char *slug, zipapp_shop *info) {
	unz_global_info gi;
	unz_file_info fi;
	char name[NAME_SIZE], unit[NAME_SIZE], *p;
	uint64_t total = 0;
	int boots = 0, to, err = -EBADMSG;
	uLong i;
	unzFile uf = unzOpen((void *) data, data_len);

	memset(info, 0, sizeof(*info));
	if (!uf)
		return -EBADMSG;
	if (!strcasecmp(slug, LIST_NAME) || unzGetGlobalInfo(uf, &gi) != UNZ_OK || !gi.number_entry ||
			gi.number_entry > SHOP_ENTRIES_MAX)
		goto out;
	for (i = 0; i < gi.number_entry; ++i) {
		if ((i && unzGoToNextFile(uf) != UNZ_OK) || entry_info(uf, &fi, name))
			goto out;
		if (!shop_name_ok(name) || (fi.flag & 1)) {
			gprintf("refused entry '%s'\n", name);
			goto out;
		}
		if (!fi.uncompressed_size)
			continue;
		to = shop_place(slug, name, unit);
		if (to == TO_REFUSE) {
			snprintf(info->extra, sizeof(info->extra), "/%.190s", name);
			err = -EPERM;
			goto out;
		}
		if (to == TO_NOWHERE)
			continue;
		total += fi.uncompressed_size;
		info->files++;
		if (to == TO_APP) {
			p = strrchr(name, '/') + 1;
			if (p - name == (ptrdiff_t) (5 + strlen(slug) + 1) &&
					(!strcasecmp(p, "boot.dol") || !strcasecmp(p, "boot.elf")))
				++boots;
		} else if (to == TO_FOLDER) {
			*strchr(name, '/') = 0;
			info->more |= !note_extra(info, name, true);
		} else {
			p = strchr(unit, '/');
			if (p && !info->other[0])
				snprintf(info->other, sizeof(info->other), "%s", p + 1);
			info->more |= !note_extra(info, unit, p != NULL);
		}
	}
	if (boots && total <= UINT32_MAX) {
		info->bytes = total;
		err = 0;
	}

out:
	unzClose(uf);
	return err;
}

// What each pass over the ZIP does with a file.
enum { PASS_PREPARE, PASS_UNPACK, PASS_CLEAN };

static int run_pass(unzFile uf, uLong entries, int pass, install *in) {
	unz_file_info fi;
	struct stat st;
	char name[NAME_SIZE], path[PATH_SIZE], part[PATH_SIZE];
	uint64_t size;
	uLong i;
	int err;

	if (unzGoToFirstFile(uf) != UNZ_OK)
		return -EBADMSG;

	for (i = 0; i < entries; ++i) {
		if ((i && unzGoToNextFile(uf) != UNZ_OK) || entry_info(uf, &fi, name))
			return -EBADMSG;
		if (!fi.uncompressed_size)
			continue;
		if (!name_ok(name))
			return -EINVAL;
		if (left_out(in, name))
			continue;
		err = make_paths(in, name, path, part);
		if (err)
			return err;

		switch (pass) {
		case PASS_PREPARE:
			// Refuse what could not be replaced before anything changes.
			if (!stat(path, &st)) {
				if (S_ISDIR(st.st_mode))
					return -EISDIR;
				if (!(st.st_mode & S_IWUSR))
					return -EACCES;
			}
			// From an install that was cut off as it unpacked.
			unlink(part);
			size = ((uint64_t) fi.uncompressed_size + in->cluster - 1) / in->cluster * in->cluster;
			in->need += size;
			in->list_size += 8 + 1 + 10 + 1 + strlen(name) + 1;
			if (size > in->largest)
				in->largest = size;
			break;

		case PASS_UNPACK:
			// PASS_PREPARE left no .part: the ZIP has this name twice.
			if (!stat(part, &st))
				return -EBADMSG;
			err = make_parents(in, part);
			if (!err)
				err = unpack(uf, &fi, part, in);
			if (err)
				return err;
			in->list_len += snprintf(in->list + in->list_len, in->list_size - in->list_len,
					"%08" PRIx32 " %" PRIu32 " %s\n", (uint32_t) fi.crc,
					(uint32_t) fi.uncompressed_size, name);
			break;

		case PASS_CLEAN:
			unlink(part);
			break;
		}
	}
	return 0;
}

static int run_install(const uint8_t *data, size_t data_len, const char *slug,
		const char *apps_dir, const char *base, uint64_t room, uint32_t cluster,
		zipapp_progress progress, void *arg) {
	install in = { .apps_dir = apps_dir, .base = base, .slug = slug,
				   .cluster = cluster ? cluster : 1, .progress = progress, .arg = arg };
	unz_global_info gi;
	unzFile uf;
	// One that a card error stopped earlier comes first: this ZIP may be for
	// the same app. A file it lost is no reason to refuse this one.
	int err = zipapp_recover(apps_dir);

	if (err < 0 && err != -EBADMSG)
		return err;
	uf = unzOpen((void *) data, data_len);
	if (!uf)
		return -EBADMSG;

	if (unzGetGlobalInfo(uf, &gi) != UNZ_OK ||
			gi.number_entry > (slug ? SHOP_ENTRIES_MAX : ENTRIES_MAX)) {
		err = -EBADMSG;
		goto out;
	}
	in.list_size = sizeof(LIST_HEAD) + 8;
	in.buf = malloc(CHUNK);
	if (!in.buf) {
		err = -ENOMEM;
		goto out;
	}
	err = slug ? find_kept(uf, gi.number_entry, &in) : 0;
	if (!err)
		err = run_pass(uf, gi.number_entry, PASS_PREPARE, &in);
	if (err)
		goto out;
	in.list = malloc(in.list_size);
	if (!in.list) {
		err = -ENOMEM;
		goto out;
	}
	strcpy(in.list, slug ? LIST_HEAD_SHOP : LIST_HEAD);
	in.list_len = strlen(in.list);
	// All of it beside the old files, and one more copy at a time.
	if (in.need + in.largest > room) {
		err = -ENOSPC;
		goto out;
	}
	err = run_pass(uf, gi.number_entry, PASS_UNPACK, &in);
	if (!err)
		err = write_list(&in);
	if (err) {
		run_pass(uf, gi.number_entry, PASS_CLEAN, &in);
		remove_made(&in);
		goto out;
	}
	in.list[in.list_len - 8] = 0;   // finish reads lines
	err = finish(&in, in.list);

out:
	free(in.made);
	free(in.kept);
	free(in.list);
	free(in.buf);
	unzClose(uf);
	return err;
}

int zipapp_install(const uint8_t *data, size_t data_len, const char *apps_dir,
				   uint64_t room, uint32_t cluster, zipapp_progress progress, void *arg) {
	return run_install(data, data_len, NULL, apps_dir, apps_dir, room, cluster, progress, arg);
}

int zipapp_shop_install(const uint8_t *data, size_t data_len, const char *slug,
		const char *apps_dir, uint64_t room, uint32_t cluster, zipapp_progress progress,
		void *arg) {
	char base[PATH_SIZE];
	int err = parent_of(apps_dir, base);

	return err ? err : run_install(data, data_len, slug, apps_dir, base, room, cluster, progress,
			arg);
}
