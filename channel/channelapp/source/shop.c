// The shop: see shop.h. The apps come from the Open Shop Channel's Repository
// Manager (https://docs.oscwii.org/), over HTTP: not encrypted, so nothing in
// an answer is trusted (shoplist.c, http.c, zipapp.c).
//
// One thread does all that uses the network: the list, one icon at a time, a
// ZIP. The menu's thread gives it a job, draws, and takes the result; so it
// never waits for IOS, which can take long over the server's name. The thread
// stays when the shop is closed, and the list too, until HBC ends.

#include <errno.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ogcsys.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/semaphore.h>

#include "../config.h"
#include "appentry.h"
#include "blob.h"
#include "browser_nav.h"
#include "controls.h"
#include "dialogs.h"
#include "font.h"
#include "fpurelease.h"
#include "gfx.h"
#include "httpnet.h"
#include "i18n.h"
#include "loader.h"
#include "manage.h"
#include "netlog.h"
#include "panic.h"
#include "shop.h"
#include "shopkeys.h"
#include "shoplist.h"
#include "tex.h"
#include "theme.h"
#include "view.h"
#include "widgets.h"
#include "xml.h"
#include "zipapp.h"

// A test build can name another server: EXTRA_CFLAGS='-DSHOP_HOST=\"10.0.0.2\" -DSHOP_PORT=8000'
#ifndef SHOP_HOST
#define SHOP_HOST "hbb1.oscwii.org"
#endif
#ifndef SHOP_PORT
#define SHOP_PORT 80
#endif

#define LIST_MAX (4 * 1024 * 1024)
#define ICON_MAX (256 * 1024)
#define SEARCH_MAX 25

#define COLUMNS (widescreen ? 5 : 4)
#define ROWS 3
#define MAX_TILES 15
#define PAGE (COLUMNS * ROWS)
#define BAR_Y 40
#define BAR_H 36
#define BAR_KEYS (SHOP_CATEGORIES + 1)      // the categories, then Search
#define TILES_Y 84
#define NOTE_Y 384
#define ARROW 40
#define ARROW_Y 412
#define PAGE_W 60
#define ICONS_MAX 48        // kept, some 24 KB each

// The shop's widgets.
#define W_TITLE 0
#define W_PREV 1
#define W_NEXT 2
#define W_PAGE 3
#define W_NOTE 4
#define W_TEXT 5
#define W_BAR 6
#define W_TILE (W_BAR + BAR_KEYS)
#define WIDGETS (W_TILE + MAX_TILES)

// ---- The thread ------------------------------------------------------------------

#define STACK (32 * 1024)
#define PRIO 40             // under the menu, over the avatar

enum { JOB_NONE, JOB_LIST, JOB_ICON, JOB_ZIP, JOB_CLOSE, JOB_EXIT };

static struct {
	volatile int kind;      // JOB_NONE once it is done
	volatile int result;    // 0, an HTTP status, or -errno
	char path[2 * SHOP_SLUG_MAX + 40];
	u8 *data;               // JOB_ICON and JOB_ZIP: where it goes
	u32 size;
	volatile u32 got;
	shoplist *list;         // JOB_LIST: made by the thread
	gfx_entity *icon;       // JOB_ICON
} job;

static lwp_t thread = LWP_THREAD_NULL;
static sem_t wake;
static u8 stack[STACK] ATTRIBUTE_ALIGN(32);

static int to_list(void *arg, const uint8_t *data, size_t size) {
	job.got += size;
	return shoplist_feed((shoplist *) arg, data, size);
}

static int to_memory(void *arg, const uint8_t *data, size_t size) {
	(void) arg;
	if (size > job.size - job.got)
		return -EFBIG;
	memcpy(job.data + job.got, data, size);
	job.got += size;
	return 0;
}

static void *worker_body(void *arg) __attribute__((noinline));
static void *worker(void *arg) {
	void *r = worker_body(arg);

	fpu_release();
	return r;
}

static void *worker_body(void *arg) {
	static http_conn conn = { .io = &httpnet_io, .host = SHOP_HOST, .port = SHOP_PORT };
	int kind, r;

	(void) arg;
	while (true) {
		LWP_SemWait(wake);
		kind = job.kind;
		r = 0;
		switch (kind) {
		case JOB_LIST:
			job.list = shoplist_new();
			r = job.list ? http_get(&conn, job.path, LIST_MAX, NULL, to_list, job.list) : -ENOMEM;
			if (!r)
				r = shoplist_end(job.list);
			if (r) {
				shoplist_free(job.list);
				job.list = NULL;
			}
			break;

		case JOB_ICON:
			r = http_get(&conn, job.path, job.size, NULL, to_memory, NULL);
			if (!r)
				job.icon = tex_from_png(job.data, job.got, APP_ENTRY_ICON_WIDTH,
						APP_ENTRY_ICON_HEIGHT);
			break;

		case JOB_ZIP:
			r = http_get(&conn, job.path, job.size, NULL, to_memory, NULL);
			break;

		case JOB_CLOSE:
		case JOB_EXIT:
			http_close(&conn);
			break;
		}
		job.result = r;
		job.kind = JOB_NONE;
		if (kind == JOB_EXIT)
			return NULL;
	}
}

static bool idle(void) {
	return job.kind == JOB_NONE;
}

// Only when idle.
static void start(int kind) {
	job.got = 0;
	job.icon = NULL;
	job.list = NULL;
	httpnet_cancel(false);
	job.kind = kind;
	LWP_SemPost(wake);
}

// Until the thread has nothing to do; false when it did not finish in time.
static bool settle(u32 ms) {
	u64 begin = gettime();

	while (!idle()) {
		if (ticks_to_millisecs(diff_ticks(begin, gettime())) >= ms)
			return false;
		usleep(5 * 1000);
	}
	return true;
}

static bool thread_ready(void) {
	if (thread != LWP_THREAD_NULL)
		return true;
	if (LWP_SemInit(&wake, 0, 1))
		return false;
	if (LWP_CreateThread(&thread, worker, NULL, stack, STACK, PRIO)) {
		LWP_SemDestroy(wake);
		thread = LWP_THREAD_NULL;
		return false;
	}
	return true;
}

// ---- What is shown -----------------------------------------------------------------

typedef enum { ST_NETWORK, ST_LOADING, ST_ERROR, ST_READY } shop_state;

static shoplist *list;
static shop_state state;
static int last_error;
static u64 error_at;
static uint16_t found[SHOP_APPS_MAX];
static int found_count, page;
static shop_category category;
static char search[SEARCH_MAX];

typedef struct {
	int app;                // -1: free
	gfx_entity *icon;       // NULL: it has none
	u32 used;
} icon_slot;
static icon_slot icons[ICONS_MAX];
static u32 use_count;
static int icon_app = -1;   // the job's
static u8 *icon_data;

static view *v;
static app_entry tile_app[MAX_TILES];
static meta_info tile_meta[MAX_TILES];
static gfx_entity bar_pic, bar_focus, key_pic, key_focus, wide_pic, wide_focus, arrows[4];

// What HBCS shows.
static volatile bool open_now;
static volatile int installs;
static const char *volatile doing = "closed";
static char detail_slug[SHOP_SLUG_MAX + 1];

static int pages(void) {
	return found_count ? (found_count + PAGE - 1) / PAGE : 1;
}

static int on_page(void) {
	int n = found_count - page * PAGE;

	return n < 0 ? 0 : n > PAGE ? PAGE : n;
}

static icon_slot *slot_of(int app) {
	int i;

	for (i = 0; i < ICONS_MAX; ++i)
		if (icons[i].app == app)
			return &icons[i];
	return NULL;
}

static bool shown(int app) {
	int i;

	for (i = 0; i < on_page(); ++i)
		if (found[page * PAGE + i] == app)
			return true;
	return false;
}

static void size_text(char *out, size_t size, u32 bytes) {
	if (bytes / 1024 > 999)
		snprintf(out, size, "%u.%u MB", (unsigned) (bytes >> 20),
				(unsigned) ((bytes & 0xfffff) * 10 >> 20));
	else
		snprintf(out, size, "%u KB", (unsigned) (bytes + 1023) / 1024);
}

static const char *category_name(int c) {
	switch (c) {
	case SHOP_ALL: return _("All");
	case SHOP_GAMES: return _("Games");
	case SHOP_EMULATORS: return _("Emulators");
	case SHOP_UTILITIES: return _("Utilities");
	case SHOP_MEDIA: return _("Media");
	case SHOP_DEMOS: return _("Demos");
	default: return _("Search");
	}
}

static void label(int i, s16 x, s16 y, const char *text, u16 w, font_xalign align, font_id font) {
	widget_free(&v->widgets[i]);
	if (text[0])
		widget_label(&v->widgets[i], x, y, 1, text, w, align, FA_EM_CENTERED, font);
}

static void draw_bar(void) {
	int i, step = (view_width - 32) / BAR_KEYS;
	s8 focus = v->focus;

	for (i = 0; i < BAR_KEYS; ++i) {
		widget *w = &v->widgets[W_BAR + i];
		bool on = i < SHOP_CATEGORIES ? i == (int) category : search[0] != 0;

		widget_free(w);
		widget_picture_button(w, 16 + (view_width - 32 - step * BAR_KEYS) / 2 + i * step, BAR_Y, 1,
				&bar_pic, &bar_focus, on ? FONT_LABEL : FONT_HINT, category_name(i));
		if (focus == W_BAR + i)
			widget_set_flag(w, WF_FOCUSED, true);
	}
}

static void draw_tile(int cell) {
	widget *w = &v->widgets[W_TILE + cell];
	int n = page * PAGE + cell;
	const shop_app *a;
	app_entry *e = &tile_app[cell];
	icon_slot *slot;

	widget_free(w);
	if (cell >= on_page())
		return;
	a = shoplist_get(list, found[n]);
	memset(e, 0, sizeof(*e));
	memset(&tile_meta[cell], 0, sizeof(tile_meta[cell]));
	e->type = AET_BOOT_DOL;
	e->dirname = (char *) a->slug;
	e->meta = &tile_meta[cell];
	e->meta->name = (char *) a->name;
	e->run_state = app_entry_find(e->dirname) ? APP_RUN_INSTALLED : APP_RUN_UNCHANGED;
	slot = slot_of(found[n]);
	if (slot) {
		slot->used = ++use_count;
		e->icon = slot->icon;
	}
	widget_grid_app_entry(w, (view_width - COLUMNS * GRID_TILE_W) / 2 + (cell % COLUMNS) * GRID_TILE_W,
			TILES_Y + (cell / COLUMNS) * GRID_TILE_H, 0, e);
	if (v->focus == W_TILE + cell)
		widget_set_flag(w, WF_FOCUSED, true);
	if (v->cursor == W_TILE + cell)
		widget_set_flag(w, WF_CURSOR, true);
}

static void draw_page(void) {
	char text[96];
	int i, left = v->widgets[W_PREV].coords.x;

	for (i = 0; i < MAX_TILES; ++i)
		draw_tile(i);
	text[0] = 0;
	if (state == ST_READY && pages() > 1)
		snprintf(text, sizeof(text), "%d/%d", page + 1, pages());
	label(W_PAGE, left + ARROW, ARROW_Y + ARROW / 2, text, PAGE_W, FA_CENTERED, FONT_APPDESC);
	widget_set_flag(&v->widgets[W_PREV], WF_VISIBLE, state == ST_READY && page > 0);
	widget_set_flag(&v->widgets[W_NEXT], WF_VISIBLE, state == ST_READY && page < pages() - 1);
	if (state != ST_READY)
		snprintf(text, sizeof(text), "%s", _("Shop"));
	else if (search[0])
		snprintf(text, sizeof(text), _("Shop: %d found for \"%s\""), found_count, search);
	else
		snprintf(text, sizeof(text), _("Shop: %d apps"), found_count);
	label(W_TITLE, 32, 28, text, view_width - 64, FA_CENTERED, FONT_DLGTITLE);
}

// The line in the middle, when there are no tiles.
static void draw_text(void) {
	char text[160] = "";

	switch (state) {
	case ST_NETWORK:
		if (netlog_trouble())
			snprintf(text, sizeof(text), _("No network: %s. Trying again..."), netlog_trouble());
		else
			snprintf(text, sizeof(text), "%s", _("Waiting for the network..."));
		break;
	case ST_LOADING:
		snprintf(text, sizeof(text), "%s", _("Getting the list of apps..."));
		break;
	case ST_ERROR:
		snprintf(text, sizeof(text), _("The shop did not answer (%d). Press A to try again."),
				last_error);
		break;
	case ST_READY:
		if (!found_count)
			snprintf(text, sizeof(text), "%s", _("No apps found."));
		break;
	}
	label(W_TEXT, 32, 220, text, view_width - 64, FA_CENTERED, FONT_APPNAME);
}

static void set_state(shop_state to) {
	static const char *const names[] = { "network", "loading", "error", "ready" };

	state = to;
	doing = names[to];
	view_show_throbber(to == ST_LOADING);
	draw_page();
	draw_text();
}

static void find(void) {
	page = 0;
	found_count = list ? shoplist_find(list, category, search, found, SHOP_APPS_MAX) : 0;
	if (v->focus >= W_TILE)
		view_set_focus(v, W_TILE);
	draw_bar();
	draw_page();
	draw_text();
}

static void turn(int by) {
	int f = v->focus;

	if (state != ST_READY || page + by < 0 || page + by >= pages())
		return;
	page += by;
	draw_page();
	if (f >= W_TILE + on_page())
		view_set_focus(v, W_TILE + on_page() - 1);
}

// ---- Icons -------------------------------------------------------------------------

static void take_icon(void) {
	icon_slot *s = NULL;
	int i, cell;

	if (icon_app < 0 || !idle())
		return;
	// The page may have turned since; the icon is kept all the same. One that
	// did not come counts as none, so a bad network is not asked each frame.
	for (i = 0; i < ICONS_MAX; ++i)
		if (icons[i].app < 0) {
			s = &icons[i];
			break;
		} else if (!shown(icons[i].app) && (!s || icons[i].used < s->used))
			s = &icons[i];
	if (s->app >= 0)
		tex_free(s->icon);
	s->app = icon_app;
	s->icon = job.icon;
	s->used = ++use_count;
	job.icon = NULL;
	icon_app = -1;
	for (cell = 0; cell < on_page(); ++cell)
		if (found[page * PAGE + cell] == s->app && s->icon)
			draw_tile(cell);
}

static void next_icon(void) {
	int i;

	if (!idle() || icon_app >= 0 || !icon_data)
		return;
	for (i = 0; i < on_page(); ++i) {
		int app = found[page * PAGE + i];

		if (slot_of(app))
			continue;
		snprintf(job.path, sizeof(job.path), "/api/contents/%s/icon.png",
				shoplist_get(list, app)->slug);
		job.data = icon_data;
		job.size = ICON_MAX;
		icon_app = app;
		start(JOB_ICON);
		return;
	}
}

static void drop_icons(void) {
	int i;

	for (i = 0; i < ICONS_MAX; ++i) {
		if (icons[i].app >= 0)
			tex_free(icons[i].icon);
		icons[i].app = -1;
		icons[i].icon = NULL;
	}
}

// ---- Each frame ----------------------------------------------------------------------

// The network's side, between frames.
static void work(void) {
	static const char *trouble;

	loader_signal_threads();
	switch (state) {
	case ST_NETWORK:
		if (loader_tcp_initialized() && idle()) {
			snprintf(job.path, sizeof(job.path), "/api/v4/contents");
			start(JOB_LIST);
			set_state(ST_LOADING);
		} else if (trouble != netlog_trouble()) {
			trouble = netlog_trouble();
			draw_text();
		}
		break;
	case ST_LOADING:
		view_throbber_tickle();
		if (!idle())
			break;
		if (job.list) {
			list = job.list;
			job.list = NULL;
			hlog("Shop: %d apps, %u bytes\n", shoplist_count(list), (unsigned) job.got);
			state = ST_READY;
			find();
			set_state(ST_READY);
			view_set_focus(v, W_TILE);
		} else {
			last_error = job.result;
			error_at = gettime();
			hlog("Shop: no list (%d)\n", last_error);
			set_state(ST_ERROR);
		}
		break;
	case ST_ERROR:
		break;
	case ST_READY:
		take_icon();
		next_icon();
		break;
	}
}

// ---- Search --------------------------------------------------------------------------

#define KEYS_Y 212
#define KEY_H 38

static void keys_text(view *k) {
	char text[96];

	snprintf(text, sizeof(text), "%s_   (%d)", search, found_count);
	widget_free(&k->widgets[1]);
	widget_label(&k->widgets[1], 32, 20, 2, text, k->widgets[0].width - 64, FA_CENTERED,
			FA_EM_CENTERED, FONT_APPNAME);
}

// The keyboard, under the first tiles: they follow as the text grows.
static void show_keys(void) {
	static gfx_entity back;
	static browser_repeat repeat;
	const u32 dark = 0x202428f0;
	int i, key = SK_COLUMNS, key_w = 56, w = key_w * SK_COLUMNS + 24;
	view *k = view_new(2 + SK_KEYS, v, (view_width - w) / 2, KEYS_Y, TEX_LAYER_DIALOGS, PADS_B);
	u32 bd, bh, bu;

	gfx_gen_gradient(&back, w, 40 + (SK_ROWS + 1) * KEY_H + 12, dark, dark, dark, dark);
	widget_image(&k->widgets[0], 0, 0, 0, &back, NULL, false, NULL);
	for (i = 0; i < SK_CHARS; ++i) {
		char text[2] = { shopkeys_char(i), 0 };

		widget_picture_button(&k->widgets[2 + i], 12 + i % SK_COLUMNS * key_w,
				40 + i / SK_COLUMNS * KEY_H, 1, &key_pic, &key_focus, FONT_LABEL, text);
	}
	widget_picture_button(&k->widgets[2 + SK_SPACE], 12, 40 + SK_ROWS * KEY_H, 1, &wide_pic,
			&wide_focus, FONT_LABEL, _("Space"));
	widget_picture_button(&k->widgets[2 + SK_DELETE], 12 + (w - 24 - wide_pic.w) / 2,
			40 + SK_ROWS * KEY_H, 1, &wide_pic, &wide_focus, FONT_LABEL, _("Delete"));
	widget_picture_button(&k->widgets[2 + SK_DONE], w - 12 - wide_pic.w, 40 + SK_ROWS * KEY_H, 1,
			&wide_pic, &wide_focus, FONT_LABEL, _("Done"));
	// Through every category, as whoever types a name does not know its.
	if (category != SHOP_ALL) {
		category = SHOP_ALL;
		find();
	}
	keys_text(k);
	view_set_focus(k, 2 + key);
	doing = "search";
	repeat.held = 0;

	while (true) {
		unsigned go;

		view_plot(k, 0x10101040, &bd, &bh, &bu);
		work();
		if (main_exit_asked() || loader_handshaked() || view_back(k, bu))
			break;
		go = browser_repeat_step(&repeat, (bd & PADS_UP ? BN_UP : 0) | (bd & PADS_RIGHT ? BN_RIGHT : 0) |
				(bd & PADS_DOWN ? BN_DOWN : 0) | (bd & PADS_LEFT ? BN_LEFT : 0),
				(bh & PADS_UP ? BN_UP : 0) | (bh & PADS_RIGHT ? BN_RIGHT : 0) |
				(bh & PADS_DOWN ? BN_DOWN : 0) | (bh & PADS_LEFT ? BN_LEFT : 0),
				ticks_to_millisecs(gettime()));
		if (go)
			view_set_focus(k, 2 + shopkeys_move(k->focus - 2, go));
		if (bd & PADS_PLUS)
			break;
		if (bd & (PADS_A | PADS_MINUS)) {
			key = bd & PADS_MINUS ? SK_DELETE : k->focus - 2;
			if (key == SK_DONE)
				break;
			if (key >= 0 && shopkeys_press(search, sizeof(search), key)) {
				find();
				keys_text(k);
			}
		}
	}
	view_free(k);
	doing = "ready";
	if (found_count)
		view_set_focus(v, W_TILE);
}

// ---- Installing ------------------------------------------------------------------------

static void say(dialog_message_type type, const char *text) {
	show_message(v, type, DLGB_OK, text, 0);
}

// The ZIP, into job.data. False when it did not come, which was said, or B.
static bool download(const shop_app *a) {
	char text[256];
	view *d;
	u32 bu;
	bool canceled = false;

	snprintf(text, sizeof(text), "%s '%s'...", _("Downloading"), a->slug);
	d = dialog_progress(v, text, _("B: cancel"), a->zip_size);
	dialog_fade(d, true);
	doing = "download";
	snprintf(job.path, sizeof(job.path), "/api/contents/%s/%s.zip", a->slug, a->slug);
	start(JOB_ZIP);
	while (!idle()) {
		dialog_set_progress(d, job.got);
		view_plot(d, DIALOG_MASK_COLOR, NULL, NULL, &bu);
		loader_signal_threads();
		if (!canceled && ((bu & PADS_B) || main_exit_asked())) {
			canceled = true;
			httpnet_cancel(true);
		}
	}
	dialog_fade(d, false);
	view_free(d);
	hlog("Shop: %s, %u of %u bytes (%d)\n", a->slug, (unsigned) job.got, (unsigned) a->zip_size,
			job.result);
	if (!job.result)
		return !canceled;
	last_error = job.result;
	if (!canceled) {
		if (job.result == -EFBIG)
			snprintf(text, sizeof(text), "%s", _("This app has changed in the shop since the list "
					"was read. Restart the Homebrew Channel and try again."));
		else
			snprintf(text, sizeof(text), _("The download failed (%d). Nothing was installed."),
					job.result);
		say(DLGMT_ERROR, text);
	}
	return false;
}

// The ZIP is in data: asks, and installs it.
static bool unpack(const shop_app *a, u8 *data, u32 size) {
	char text[1024], amount[24];
	zipapp_shop info;
	int r = zipapp_shop_check(data, size, a->slug, &info), n;

	doing = "install";
	if (r) {
		last_error = r;
		if (r == -EPERM)
			snprintf(text, sizeof(text), _("This app wants to write a protected file:\n%s\n\n"
					"Nothing was installed."), info.extra);
		else
			snprintf(text, sizeof(text), "%s", _("The ZIP file is damaged or not one app. Nothing "
					"was installed."));
		say(DLGMT_ERROR, text);
		return false;
	}
	size_text(amount, sizeof(amount), info.bytes);
	n = snprintf(text, sizeof(text), _("Install %s?\n%s of free space are required."), a->name, amount);
	if (info.extra[0])
		n += snprintf(text + n, sizeof(text) - n, _("\n\nIt also comes with files outside its own folder:\n%s%s"),
				info.extra, info.more ? ", ..." : "");
	if (app_entry_find((char *) a->slug))
		snprintf(text + n, sizeof(text) - n, "\n\n%s", _("It is installed already: its files are "
				"replaced. Files it made, such as saves, stay."));
	if (show_message(v, DLGMT_CONFIRM, DLGB_YESNO, text, 0) != 0)
		return false;
	r = manage_run_shop(v, a->slug, data, size, info.bytes);
	hlog("Shop: %s installed (%d)\n", a->slug, r);
	if (!r)
		return true;
	last_error = r;
	if (r == -ENOSPC)
		snprintf(text, sizeof(text), "%s", _("Not enough free space to extract the ZIP file"));
	else if (r == -EACCES)
		snprintf(text, sizeof(text), "%s", _("A file of this app is write-protected on the card."));
	else
		snprintf(text, sizeof(text), _("The app could not be installed (%d)."), r);
	say(DLGMT_ERROR, text);
	return false;
}

static bool install(const shop_app *a) {
	char root[16];
	u8 *data;
	bool ok;

	if (app_entry_is_loading() || !app_entry_get_path(root)) {
		say(DLGMT_ERROR, _("There is no SD card or USB drive to install to."));
		return false;
	}
	// An icon on its way first: the thread does one thing at a time.
	httpnet_cancel(true);
	if (!settle(3000)) {
		say(DLGMT_ERROR, _("The network does not respond. Try again later."));
		return false;
	}
	icon_app = -1;
	tex_free(job.icon);
	job.icon = NULL;
	data = blob_alloc(a->zip_size);
	if (!data) {
		say(DLGMT_ERROR, _("This app is too big for the shop: its ZIP file does not fit in the "
				"Wii's memory. Install it with a computer."));
		return false;
	}
	job.data = data;
	job.size = a->zip_size;
	ok = download(a) && unpack(a, data, job.got);
	blob_free(data);
	if (ok) {
		app_entry_add(a->slug);
		installs++;
	}
	return ok;
}

// ---- An app's page -----------------------------------------------------------------------

enum { D_BACK_PIC, D_NAME, D_ICON, D_VERSION, D_AUTHOR, D_MEMO, D_MEMO_1, D_MEMO_2, D_INSTALL,
		D_CLOSE, D_WIDGETS };

static view *details(int app, char *text, size_t size) {
	const shop_app *a = shoplist_get(list, app);
	icon_slot *slot = slot_of(app);
	u16 dw = theme_gfx[THEME_DIALOG]->w, bw = theme_gfx[THEME_BUTTON_TINY]->w;
	u16 yb = theme_gfx[THEME_DIALOG]->h - theme_gfx[THEME_BUTTON_TINY]->h - 16;
	u16 ym = 48 + APP_ENTRY_ICON_HEIGHT + 8, gap = (dw - bw * 2) / 3;
	view *d = view_new(D_WIDGETS, v, (view_width - dw) / 2, 44, TEX_LAYER_DIALOGS, PADS_B);
	char line[SHOP_NAME_MAX + 32], zip[24], whole[24];

	widget_image(&d->widgets[D_BACK_PIC], 0, 0, 0, theme_gfx[THEME_DIALOG], NULL, false, NULL);
	widget_label(&d->widgets[D_NAME], 32, 16, 1, a->name, dw - 64, FA_CENTERED, FA_ASCENDER,
			FONT_DLGTITLE);
	if (slot && slot->icon)
		widget_image(&d->widgets[D_ICON], 32, 48, 1, slot->icon, NULL, false, NULL);
	snprintf(line, sizeof(line), _("Version: %s"), a->version);
	widget_label(&d->widgets[D_VERSION], 48 + APP_ENTRY_ICON_WIDTH, 72, 1, line,
			dw - 72 - APP_ENTRY_ICON_WIDTH, FA_LEFT, FA_DESCENDER, FONT_LABEL);
	snprintf(line, sizeof(line), _("Author: %s"), a->author);
	widget_label(&d->widgets[D_AUTHOR], 48 + APP_ENTRY_ICON_WIDTH, 72, 1, line,
			dw - 72 - APP_ENTRY_ICON_WIDTH, FA_LEFT, FA_ASCENDER, FONT_LABEL);
	size_text(zip, sizeof(zip), a->zip_size);
	size_text(whole, sizeof(whole), a->size);
	snprintf(text, size, _("Download: %s, installed: %s\n%s%s\n%s"), zip, whole,
			a->nand ? _("WARNING: this app can change the Wii's own memory (NAND). Make a backup first.\n") : "",
			a->deprecated ? _("The shop says this app is outdated.\n") : "",
			a->description[0] ? a->description : a->about);
	widget_memo_deco(&d->widgets[D_MEMO], 32, ym, 1, dw - 64, yb - ym - 8, text, FA_LEFT);
	widget_button(&d->widgets[D_INSTALL], gap, yb, 1, BTN_TINY,
			app_entry_find((char *) a->slug) ? _("Reinstall") : _("Install"));
	widget_button(&d->widgets[D_CLOSE], gap * 2 + bw, yb, 1, BTN_TINY, _("Back"));
	view_set_focus(d, D_INSTALL);
	return d;
}

// True when the app was installed.
static bool show_app(int cell) {
	int app = found[page * PAGE + cell];
	const shop_app *a = shoplist_get(list, app);
	size_t size = SHOP_DESC_MAX + 512;
	char *text = malloc(size);
	u8 fhw = font_get_y_spacing(FONT_MEMO);
	bool go = false, ok;
	u32 bd, bu;
	view *d;

	if (!text)
		return false;
	d = details(app, text, size);
	strcpy(detail_slug, a->slug);
	doing = "app";
	dialog_fade(d, true);
	while (true) {
		s16 move = 0;

		view_plot(d, DIALOG_MASK_COLOR, &bd, NULL, &bu);
		// Not work(): an icon that comes in could take this one's place.
		loader_signal_threads();
		if (view_back(d, bu) || main_exit_asked() || loader_handshaked())
			break;
		if (bd & PADS_LEFT)
			view_set_focus_prev(d);
		if (bd & PADS_RIGHT)
			view_set_focus_next(d);
		if (bd & PADS_UP)
			move += fhw;
		if (bd & PADS_DOWN)
			move -= fhw;
		move += controls_sticky() / 8;
		if (d->drag && d->drag_widget == D_MEMO_1)
			move += -d->drag_y / 32;
		widget_scroll_memo_deco(&d->widgets[D_MEMO], move);
		if (bd & PADS_A) {
			go = d->focus == D_INSTALL;
			if (go || d->focus == D_CLOSE)
				break;
		}
	}
	dialog_fade(d, false);
	view_free(d);
	free(text);
	ok = go && install(a);
	if (ok) {
		draw_tile(cell);
		say(DLGMT_INFO, _("Installed. You find it in the list of apps."));
	}
	detail_slug[0] = 0;
	doing = "ready";
	return ok;
}

// ---- The shop ------------------------------------------------------------------------------

static void make_view(void) {
	static const int pics[4] = { THEME_ARROW_LEFT, THEME_ARROW_LEFT_FOCUS, THEME_ARROW_RIGHT,
			THEME_ARROW_RIGHT_FOCUS };
	gfx_entity *tiny = theme_gfx[THEME_BUTTON_TINY], *tiny_focus = theme_gfx[THEME_BUTTON_TINY_FOCUS];
	int i, x, bar_w = (view_width - 32) / BAR_KEYS - 4;

	gfx_resized(&bar_pic, tiny, bar_w, BAR_H);
	gfx_resized(&bar_focus, tiny_focus, bar_w, BAR_H);
	gfx_resized(&key_pic, tiny, 52, KEY_H - 2);
	gfx_resized(&key_focus, tiny_focus, 52, KEY_H - 2);
	gfx_resized(&wide_pic, tiny, 176, KEY_H - 2);
	gfx_resized(&wide_focus, tiny_focus, 176, KEY_H - 2);
	for (i = 0; i < 4; ++i)
		gfx_resized(&arrows[i], theme_gfx[pics[i]], ARROW, ARROW);

	v = view_new(WIDGETS, NULL, 0, 0, 0, PADS_B);
	// Where the app list has them (browser.c).
	x = (theme_gfx[THEME_LOGO]->w + view_width - 32 - theme_gfx[THEME_GECKO_ACTIVE]->w -
			theme_gfx[THEME_LAN_ACTIVE]->w - PAGE_W) / 2 - ARROW;
	widget_image(&v->widgets[W_PREV], x, ARROW_Y, 0, &arrows[0], NULL, true, &arrows[1]);
	widget_image(&v->widgets[W_NEXT], x + ARROW + PAGE_W, ARROW_Y, 0, &arrows[2], NULL, true, &arrows[3]);
	label(W_NOTE, 32, NOTE_Y, _("Open Shop Channel client - oscwii.org"), view_width - 64, FA_CENTERED,
			FONT_HINT);
	draw_bar();
}

// Up and down between the bar and the tiles, and turning the page at a side.
static void move(unsigned go) {
	int f = v->focus, cell = f - W_TILE, n = on_page(), column;

	if (f >= W_BAR && f < W_TILE) {
		column = f - W_BAR;
		if (go == BN_LEFT)
			column = (column + BAR_KEYS - 1) % BAR_KEYS;
		else if (go == BN_RIGHT)
			column = (column + 1) % BAR_KEYS;
		else if (go == BN_DOWN && n) {
			cell = column * COLUMNS / BAR_KEYS;
			view_set_focus(v, W_TILE + (cell < n ? cell : n - 1));
			return;
		}
		view_set_focus(v, W_BAR + column);
		return;
	}
	if (cell < 0 || cell >= n) {
		view_set_focus(v, n ? W_TILE : W_BAR);
		return;
	}
	column = cell % COLUMNS;
	switch (go) {
	case BN_UP:
		if (cell < COLUMNS) {
			view_set_focus(v, W_BAR + (column * BAR_KEYS + COLUMNS / 2) / COLUMNS);
			return;
		}
		cell -= COLUMNS;
		break;
	case BN_DOWN:
		if (cell + COLUMNS < n)
			cell += COLUMNS;
		else if (cell / COLUMNS < (n - 1) / COLUMNS)
			cell = n - 1;
		break;
	case BN_LEFT:
		if (column)
			--cell;
		else if (page > 0) {
			turn(-1);
			cell += COLUMNS - 1;
		}
		break;
	case BN_RIGHT:
		if (column < COLUMNS - 1 && cell + 1 < n)
			++cell;
		else if (page < pages() - 1) {
			turn(1);
			cell -= column;
			if (cell >= on_page())
				cell = on_page() - 1;
		}
		break;
	}
	view_set_focus(v, W_TILE + cell);
}

static bool press(char *dirname, size_t size) {
	s8 at = view_widget_at_ir(v);
	int f = v->focus;

	if (at == W_PREV || at == W_NEXT) {
		turn(at == W_PREV ? -1 : 1);
	} else if (state == ST_ERROR) {
		if (diff_msec(error_at, gettime()) > 500)
			set_state(ST_NETWORK);
	} else if (state != ST_READY) {
		;
	} else if (f == W_BAR + SHOP_CATEGORIES) {
		show_keys();
	} else if (f >= W_BAR && f < W_TILE) {
		category = f - W_BAR;
		find();
	} else if (f >= W_TILE && f < W_TILE + on_page()) {
		const char *slug = shoplist_get(list, found[page * PAGE + f - W_TILE])->slug;

		if (show_app(f - W_TILE)) {
			snprintf(dirname, size, "%s", slug);
			return true;
		}
	}
	return false;
}

bool shop_show(char *dirname, size_t size) {
	static browser_repeat repeat;
	bool installed = false;
	u32 bd, bh, bu;
	int i;

	if (!thread_ready())
		return false;
	for (i = 0; i < ICONS_MAX; ++i)
		icons[i].app = -1;
	icon_app = -1;
	icon_data = memalign(32, ICON_MAX);
	page = found_count = 0;
	category = SHOP_ALL;
	search[0] = 0;
	repeat.held = 0;
	make_view();
	open_now = true;
	if (list) {
		state = ST_READY;
		find();
		set_state(ST_READY);
		view_set_focus(v, W_TILE);
	} else {
		set_state(ST_NETWORK);
	}

	if (!settings.shop_note) {
		show_message(v, DLGMT_INFO, DLGB_OK, _("These apps come from the Open Shop Channel "
				"(oscwii.org), made by the homebrew community.\n\n"
				"The connection is not encrypted: use the shop only on a network you trust."), 0);
		settings.shop_note = 1;
	}

	while (true) {
		view_plot(v, DIALOG_MASK_COLOR, &bd, &bh, &bu);
		work();
		if (view_back(v, bu) || main_exit_asked() || loader_handshaked())
			break;
		i = browser_repeat_step(&repeat, (bd & PADS_UP ? BN_UP : 0) | (bd & PADS_RIGHT ? BN_RIGHT : 0) |
				(bd & PADS_DOWN ? BN_DOWN : 0) | (bd & PADS_LEFT ? BN_LEFT : 0),
				(bh & PADS_UP ? BN_UP : 0) | (bh & PADS_RIGHT ? BN_RIGHT : 0) |
				(bh & PADS_DOWN ? BN_DOWN : 0) | (bh & PADS_LEFT ? BN_LEFT : 0),
				ticks_to_millisecs(gettime()));
		if (i)
			move(i);
		if (bd & PADS_MINUS)
			turn(-1);
		if (bd & PADS_PLUS)
			turn(1);
		if (bd & PADS_2 && state == ST_READY)
			show_keys();
		else if (bd & PADS_A)
			installed |= press(dirname, size);
	}

	view_show_throbber(false);
	view_free(v);
	v = NULL;
	// The connection is not left open. A thread that IOS holds up is left to
	// finish: what it writes to stays.
	httpnet_cancel(true);
	if (settle(1000)) {
		tex_free(job.icon);
		job.icon = NULL;
		if (job.list) {   // it came just now
			list = job.list;
			job.list = NULL;
		}
		start(JOB_CLOSE);
		free(icon_data);
	} else {
		hlog("Shop: closed while the network did not respond\n");
	}
	icon_data = NULL;
	icon_app = -1;
	drop_icons();
	open_now = false;
	doing = "closed";
	return installed;
}

void shop_deinit(void) {
	if (thread == LWP_THREAD_NULL)
		return;
	httpnet_cancel(true);
	if (!settle(1000))
		return;
	start(JOB_EXIT);
	if (!settle(1000))
		return;
	LWP_JoinThread(thread, NULL);
	thread = LWP_THREAD_NULL;
	LWP_SemDestroy(wake);
	shoplist_free(list);
	list = NULL;
}

int shop_status_json(char *buf, int size) {
	return snprintf(buf, size, ",\"shop\":{\"open\":%s,\"doing\":\"%s\",\"apps\":%d,\"found\":%d,"
			"\"page\":%d,\"search\":\"%s\",\"category\":%d,\"app\":\"%s\",\"got\":%u,\"error\":%d,"
			"\"installs\":%d}",
			open_now ? "true" : "false", doing, open_now && list ? shoplist_count(list) : 0,
			open_now ? found_count : 0, page + 1, search, category, detail_slug,
			(unsigned) job.got, last_error, installs);
}
