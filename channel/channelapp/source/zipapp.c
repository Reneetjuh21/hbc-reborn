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
#define LIST_NAME "zip-install.txt"
#define LIST_HEAD "HBC ZIP install 1\n"
#define LIST_LINE (8 + 1 + 10 + 1 + NAME_SIZE)
#define LIST_MAX (sizeof(LIST_HEAD) + (ENTRIES_MAX + 1) * LIST_LINE)

// Names that stay inside the app's folder and mean the same on FAT: no
// "..", no empty or "." component, no absolute path, drive or backslash.
// NAME.part is this file's own.
static bool name_ok(const char *name) {
	size_t len = strlen(name);
	const char *p;

	if (!len || name[0] == '/' || strstr(name, "..") || strstr(name, "//") ||
			!strncmp(name, "./", 2) || strstr(name, "/./"))
		return false;
	for (p = name; *p; ++p)
		if ((unsigned char) *p < 0x20 || *p == '\\' || *p == ':')
			return false;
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

static int make_parents(char *path, size_t from) {
	char *p = path + from;
	struct stat st;
	int err = 0;

	while (!err && (p = strchr(p + 1, '/'))) {
		*p = 0;
		if (stat(path, &st))
			err = MKDIR(path) ? -(errno ? errno : EIO) : 0;
		else if (!S_ISDIR(st.st_mode))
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

typedef struct {
	const char *apps_dir;
	uint64_t need, largest;
	bool new_app;   // its folder was not there: a failure takes it away again
	uint32_t cluster;
	uint8_t *buf;
	char *list;
	size_t list_len, list_size;
	zipapp_progress progress;
	void *arg;
	uint64_t done;
} install;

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
	if ((size_t) snprintf(path, PATH_SIZE, "%s/%s", in->apps_dir, name) >=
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

int zipapp_recover(const char *apps_dir) {
	install in = { .apps_dir = apps_dir };
	char path[PATH_SIZE];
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
		if (body >= sizeof(LIST_HEAD) - 1 && !memcmp(list, LIST_HEAD, sizeof(LIST_HEAD) - 1) &&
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
		err = make_paths(in, name, path, part);
		if (err)
			return err;

		switch (pass) {
		case PASS_PREPARE:
			if (!in->need) {
				char *end = strchr(path + strlen(in->apps_dir) + 1, '/');

				if (!end)
					return -EBADMSG;
				*end = 0;
				in->new_app = stat(path, &st) != 0;
				*end = '/';
			}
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
			if (size > in->largest)
				in->largest = size;
			break;

		case PASS_UNPACK:
			// PASS_PREPARE left no .part: the ZIP has this name twice.
			if (!stat(part, &st))
				return -EBADMSG;
			err = make_parents(part, strlen(in->apps_dir));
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
			// Its folders, innermost first: each goes with its last file.
			for (char *p = strrchr(part, '/'); in->new_app && p &&
					(size_t) (p - part) > strlen(in->apps_dir); p = strrchr(part, '/')) {
				*p = 0;
				if (rmdir(part))
					break;
			}
			break;
		}
	}
	return 0;
}

int zipapp_install(const uint8_t *data, size_t data_len, const char *apps_dir,
				   uint64_t room, uint32_t cluster, zipapp_progress progress, void *arg) {
	install in = { .apps_dir = apps_dir, .cluster = cluster ? cluster : 1,
				   .progress = progress, .arg = arg };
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

	if (unzGetGlobalInfo(uf, &gi) != UNZ_OK || gi.number_entry > ENTRIES_MAX) {
		err = -EBADMSG;
		goto out;
	}
	in.list_size = sizeof(LIST_HEAD) + (gi.number_entry + 1) * LIST_LINE;
	in.buf = malloc(CHUNK);
	in.list = malloc(in.list_size);
	if (!in.buf || !in.list) {
		err = -ENOMEM;
		goto out;
	}
	strcpy(in.list, LIST_HEAD);
	in.list_len = strlen(in.list);

	err = run_pass(uf, gi.number_entry, PASS_PREPARE, &in);
	if (err)
		goto out;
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
		goto out;
	}
	in.list[in.list_len - 8] = 0;   // finish reads lines
	err = finish(&in, in.list);

out:
	free(in.list);
	free(in.buf);
	unzClose(uf);
	return err;
}
