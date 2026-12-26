#include <sys/types.h>
#include <sys/stat.h>
#include <sys/dir.h>
#include <sys/statvfs.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <malloc.h>
#include <errno.h>

#include <ogcsys.h>

#include "../config.h"
#include "appentry.h"
#include "theme.h"
#include "unzip.h"
#include "dialogs.h"
#include "i18n.h"
#include "zipapp.h"
#include "loader.h"

#include "manage.h"

s32 dir_exists(char *dirname) {
	struct stat st;

	if (stat(dirname, &st) != 0)
		return 0;

	if (S_ISDIR(st.st_mode))
		return 1;

	gprintf("'%s' exists, but is no directory\n", dirname);

	return -1;
}

static s32 rmdir_hier_iter(const char *dirname) {
	s32 res = -1;
	DIR* d;
	struct dirent *de;

	gprintf("rmdir_hier_iter '%s'\n", dirname);

	d = opendir(dirname);
	if (!d) {
		gprintf("opendir '%s' failed\n", dirname);
		return -1;
	}

	char newpath[PATH_MAX];

	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;

		strcpy(newpath, dirname);
		if (newpath[strlen(newpath) - 1] != '/')
			strcat(newpath, "/");
		strcat(newpath, de->d_name);

		if (de->d_type == DT_DIR) {
			res = rmdir_hier_iter(newpath);
			if (res)
				goto exit;
		}

		gprintf("unlinking '%s'\n", newpath);
		res = unlink(newpath);
		if (res) {
			gprintf("error unlinking '%s'\n", newpath);
			goto exit;
		}
	}

	res = 0;

exit:
	closedir(d);

	return res;
}

static s32 rmdir_hier(const char *dirname) {
	char buf[PATH_MAX];

	sprintf(buf, "%s/%s", app_path, dirname);

	gprintf("rmdir_hier '%s'\n", buf);
	s32 res = rmdir_hier_iter(buf);
	if (!res) {
		gprintf("unlinking dir '%s'\n", (buf));
		res = unlink(buf);
		if (res)
			gprintf("error unlinking '%s'\n", buf);
	}

	return res;
}

bool manage_is_zip(const u8 *data) {
	return memcmp(data, "PK\x03\x04", 4) == 0;
}

bool manage_check_zip_theme(u8 *data, u32 data_len) {
	unzFile uf;
	int res, i;
	bool ret = false;
	unz_global_info gi;

	if (data_len > MAX_THEME_ZIP_SIZE) {
		gprintf("theme size too big: %u\n", data_len);
		return false;
	}

	uf = unzOpen(data, data_len);
	if (!uf) {
		gprintf("unzOpen failed\n");
		return false;
	}

	res = unzGetGlobalInfo (uf, &gi);
	if (res != UNZ_OK) {
		gprintf("unzGetGlobalInfo failed: %d\n", res);
		goto error;
	}

	if ((gi.number_entry < 1) || (gi.number_entry > 64)) {
		gprintf("invalid file count\n");
		goto error;
	}

	char filename[256];
	unz_file_info fi;
	bool got_xml = false;

	for (i = 0; i < gi.number_entry; ++i) {
		res = unzGetCurrentFileInfo(uf, &fi, filename, sizeof(filename) ,NULL, 0, NULL, 0);
		if (res != UNZ_OK) {
			gprintf("unzGetCurrentFileInfo failed: %d\n", res);
			goto error;
		}

		gprintf("found '%s' %lu -> %lu\n", filename, fi.compressed_size, fi.uncompressed_size);

		if (filename[0] == '/' || strchr(filename, '\\') || strchr(filename, ':') ||
				strstr(filename, "..")) {
			gprintf("invalid char in filename\n");
			goto error;
		}

		if (fi.flag & 1) {
			gprintf("encrypted entry\n");
			goto error;
		}

		if (fi.uncompressed_size > 0) {
			char *p = strchr(filename, '/');
			if (p) {
				gprintf("directories not accepted\n");
				goto error;
			}

			if (!strcasecmp(filename, theme_fn_xml)) {
				got_xml = true;
			} else if (!theme_is_valid_fn(filename)) {
				gprintf("not a valid theme filename\n");
				goto error;
			}
		}

		if (i != gi.number_entry - 1) {
			res = unzGoToNextFile(uf);
			if (res != UNZ_OK) {
				gprintf("unzGoToNextFile failed: %d\n", res);
				goto error;
			}
		}
	}

	if (got_xml)
		ret = true;

error:
	res = unzClose(uf);
	if (res)
		gprintf("unzClose failed: %d\n", res);

	return ret;
}

static lwpq_t manage_queue;
static lwp_t manage_thread;
static u8 manage_stack[MANAGE_THREAD_STACKSIZE] ATTRIBUTE_ALIGN (32);

typedef struct {
	bool running;

	bool extract;

	// extract
	u8 *data;
	u32 data_len;
	mutex_t mutex;
	u32 progress;

	// delete, and the shop's app
	const char *dirname;
	bool shop;

	s32 err;
} manage_zip_arg;

static void extract_progress (void *arg, uint32_t bytes) {
	manage_zip_arg *ta = (manage_zip_arg *) arg;

	LWP_MutexLock (ta->mutex);
	ta->progress += bytes;
	LWP_MutexUnlock (ta->mutex);
}

static s32 manage_extract_zip (manage_zip_arg *ta) {
	char dir[32];
	struct statvfs v;
	u64 room = UINT64_MAX;
	u32 cluster = 1;

	if (!app_entry_get_path(dir))
		return -ENODEV;
	strcat(dir, ":/");
	// Here, not before the question: counting the free space of a big card
	// can take a while. Unknown: the writes themselves say.
	if (!statvfs(dir, &v) && v.f_frsize) {
		room = (u64) v.f_bavail * v.f_frsize;
		cluster = v.f_frsize;
	}
	dir[strlen(dir) - 1] = 0;
	strcat(dir, app_path);

	if (ta->shop)
		return zipapp_shop_install(ta->data, ta->data_len, ta->dirname, dir, room, cluster,
							extract_progress, ta);
	return zipapp_install(ta->data, ta->data_len, dir, room, cluster,
							extract_progress, ta);
}

static void *manage_func (void *arg) {
	manage_zip_arg *ta = (manage_zip_arg *) arg;

	if (ta->extract)
		ta->err = manage_extract_zip(ta);
	else
		ta->err = rmdir_hier(ta->dirname);

	ta->running = false;

	return NULL;
}

static s32 run(view *sub_view, const char *dirname,
				u8 *data, u32 data_len, u32 bytes, bool shop) {
	s32 res;
	u32 progress = 0;
	char caption[PATH_MAX];

	view *v;

	manage_zip_arg ta;

	res = LWP_MutexInit(&ta.mutex, false);
	if (res) {
		gprintf ("error creating mutex: %d\n", res);
		return -ENOMEM;
	}

	ta.running = true;
	ta.data = data;
	ta.data_len = data_len;
	ta.progress = 0;
	ta.dirname = dirname;
	ta.shop = shop;

	ta.extract = data != NULL;

	memset(&manage_stack, 0, MANAGE_THREAD_STACKSIZE);
	LWP_InitQueue(&manage_queue);
	res = LWP_CreateThread(&manage_thread, manage_func, &ta, manage_stack,
							MANAGE_THREAD_STACKSIZE, MANAGE_THREAD_PRIO);

	if (res) {
		gprintf ("error creating thread: %d\n", res);
		LWP_CloseQueue(manage_queue);
		return -ENOMEM;
	}

	const char *text;
	
	if (data) {
		text = _("Extracting");
		sprintf(caption, "%s '%s'...", text, dirname);
		v = dialog_progress(sub_view, caption, NULL, bytes);
		dialog_fade(v, true);
	} else {
		v = sub_view;
		view_show_throbber(true);
	}

	while (true) {
		LWP_MutexLock(ta.mutex);
		if (!ta.running) {
			LWP_MutexUnlock(ta.mutex);
			break;
		}

		progress = ta.progress;

		LWP_MutexUnlock (ta.mutex);

		if (data)
			dialog_set_progress(v, progress);
		else
			view_throbber_tickle();

		view_plot(v, DIALOG_MASK_COLOR, NULL, NULL, NULL);
		// As during a receive: status and HBCW are answered meanwhile.
		loader_signal_threads();
	}

	if (data) {
		dialog_fade(v, false);
		view_free(v);
	} else {
		view_show_throbber(false);
	}

	//LWP_SuspendThread(manage_thread);
	LWP_CloseQueue(manage_queue);

	LWP_MutexDestroy(ta.mutex);

	return ta.err;
}



s32 manage_run(view *sub_view, const char *dirname,
				u8 *data, u32 data_len, u32 bytes) {
	return run(sub_view, dirname, data, data_len, bytes, false);
}

s32 manage_run_shop(view *sub_view, const char *dirname,
				u8 *data, u32 data_len, u32 bytes) {
	return run(sub_view, dirname, data, data_len, bytes, true);
}
