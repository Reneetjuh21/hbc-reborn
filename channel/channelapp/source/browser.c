#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <math.h>

#include <ogcsys.h>
#include <ogc/lwp_watchdog.h>

#include "../config.h"
#include "theme.h"
#include "view.h"
#include "controls.h"
#include "i18n.h"

#include "browser.h"
#include "browser_nav.h"
#include "devnet.h"
#include "devfile.h"
#include "avatar.h"
#include "tex.h"
#include "shop_png.h"

#define AE_OFFSET 5
#define TRANS_STEPS 20
// The list is one column of LIST_ROWS; the grid fills the screen above the
// logo, 5 columns at 16:9 and 4 at 4:3.
#define LIST_ROWS 5
#define GRID_ROWS 4
#define GRID_COLUMNS (widescreen ? 5 : 4)
#define MAX_TILES 20
#define LIST_Y 64
#define GRID_Y 32
// The grid's page arrows and page number, between the logo and the icons.
#define GRID_ARROW 40
#define GRID_ARROW_Y 412
#define GRID_PAGE_W 60

static bool first_set = true;
static u16 top_offset = 0;

static view *v_browser = NULL;

static int columns_current = 1;
static int columns_new = 1;

static gfx_entity small_arrows[4];
static bool arrows_grid;           // the arrows are the grid's
static bool page_less, page_more;  // there is a page before, after

// The first place is the shop's (shop.c), then come the apps: item 0 is not in
// entries[], so nothing that sorts, deletes or launches apps meets it.
static meta_info shop_meta;
static app_entry shop_item = { .type = AET_BOOT_DOL, .run_state = APP_RUN_UNCHANGED, .dirname = "",
		.meta = &shop_meta };
static bool page_shown;            // not taken away (BA_REMOVE)

static u32 item_count(void) {
	return entry_count + 1;
}

static app_entry *item(u32 i) {
	return i ? entries[i - 1] : &shop_item;
}

static int rows_of(int columns) {
	return columns == 1 ? LIST_ROWS : GRID_ROWS;
}

static int tile_w(int columns) {
	return columns == 1 ? theme_gfx[THEME_APP_ENTRY]->w : GRID_TILE_W;
}

static int tile_h(int columns) {
	return columns == 1 ? theme_gfx[THEME_APP_ENTRY]->h : GRID_TILE_H;
}

static bool inited_widgets = false;
static browser_repeat nav_repeat;

view * browser_init(void) {
	v_browser = view_new (AE_OFFSET + MAX_TILES * 2, NULL,
							0, 0, 0, 0);
	shop_item.icon = tex_from_png(shop_png, shop_png_size, APP_ENTRY_ICON_WIDTH,
							APP_ENTRY_ICON_HEIGHT);
	browser_theme_reinit();

	return v_browser;
}

void browser_deinit(void) {
	view_free(v_browser);
	tex_free(shop_item.icon);
	shop_item.icon = NULL;
	inited_widgets = false;
	v_browser = NULL;
}

// The page arrows, hidden: beside the list, or small under the grid.
static void browser_place_arrows(bool grid) {
	static const int pics[4] = { THEME_ARROW_LEFT, THEME_ARROW_LEFT_FOCUS,
			THEME_ARROW_RIGHT, THEME_ARROW_RIGHT_FOCUS };
	gfx_entity *g[4];
	int i, x1 = 24, x2 = view_width - 24 - theme_gfx[THEME_ARROW_RIGHT]->w, y = 192;

	for (i = 0; i < 4; ++i) {
		g[i] = theme_gfx[pics[i]];
		if (grid) {
			gfx_resized(&small_arrows[i], g[i], GRID_ARROW, GRID_ARROW);
			g[i] = &small_arrows[i];
		}
	}
	if (grid) {
		int left = theme_gfx[THEME_LOGO]->w;
		int right = view_width - 32 - theme_gfx[THEME_GECKO_ACTIVE]->w -
				theme_gfx[THEME_LAN_ACTIVE]->w;

		x1 = (left + right - GRID_PAGE_W) / 2 - GRID_ARROW;
		x2 = x1 + GRID_ARROW + GRID_PAGE_W;
		y = GRID_ARROW_Y;
	}
	widget_free(&v_browser->widgets[0]);
	widget_free(&v_browser->widgets[1]);
	widget_image (&v_browser->widgets[0], x1, y, 0, g[0], NULL, true, g[1]);
	widget_image (&v_browser->widgets[1], x2, y, 0, g[2], NULL, true, g[3]);
	widget_set_flag (&v_browser->widgets[0], WF_VISIBLE, false);
	widget_set_flag (&v_browser->widgets[1], WF_VISIBLE, false);
	arrows_grid = grid;
}

// "2/3" between the grid's arrows, when there is more than one page. left:
// where the left arrow stands when it is not sliding.
static void browser_page_number(int left) {
	int size = columns_new * rows_of(columns_new);
	widget *w = &v_browser->widgets[4];
	char text[16];

	widget_free(w);
	if (!arrows_grid || (!page_less && !page_more))
		return;
	snprintf(text, sizeof(text), "%d/%d", top_offset / size + 1, ((int) item_count() + size - 1) / size);
	widget_label(w, left + GRID_ARROW, GRID_ARROW_Y + GRID_ARROW / 2, 0,
				text, GRID_PAGE_W, FA_CENTERED, FA_EM_CENTERED, FONT_APPDESC);
}

// The transfer line (view.c) is drawn where the grid's arrows are: they
// make room for it.
static void browser_show_arrows(void) {
	const char *name;
	u32 done, total;
	bool room = !arrows_grid || !devfile_progress(&name, &done, &total);

	widget_set_flag (&v_browser->widgets[0], WF_VISIBLE, page_less && room);
	widget_set_flag (&v_browser->widgets[1], WF_VISIBLE, page_more && room);
	if (v_browser->widgets[4].layer_count)
		widget_set_flag (&v_browser->widgets[4], WF_VISIBLE, room);
}

void browser_frame(void) {
	browser_show_arrows();
}

void browser_theme_reinit(void) {
	int i;
	if (inited_widgets)
		for (i = 0; i < v_browser->widget_count; ++i)
			widget_free(&v_browser->widgets[i]);

	shop_meta.name = (char *) _("Shop");
	shop_meta.short_description = (char *) _("Find and install apps");
	browser_place_arrows(columns_current > 1);
	widget_image (&v_browser->widgets[2],
					view_width - 32 - theme_gfx[THEME_GECKO_ACTIVE]->w -
					theme_gfx[THEME_LAN_ACTIVE]->w, 412, 0,
					theme_gfx[THEME_GECKO_ACTIVE], theme_gfx[THEME_GECKO],
					false, NULL);
	widget_image (&v_browser->widgets[3],
					view_width - 32 - theme_gfx[THEME_GECKO_ACTIVE]->w, 412, 0,
					theme_gfx[THEME_LAN_ACTIVE], theme_gfx[THEME_LAN],
					false, NULL);
	widget_set_flag (&v_browser->widgets[2], WF_ENABLED, false);
	widget_set_flag (&v_browser->widgets[3], WF_ENABLED, false);

	inited_widgets = true;
}

static void browser_set_top_offset(const app_entry *app) {
	u32 i;

	if (!app) {
		top_offset = 0;
		return;
	}

	for (i = 0; i < item_count(); ++i)
		if (item(i) == app) {
			top_offset = i;
			break;
		}

	top_offset /= columns_new * rows_of(columns_new);
	top_offset *= columns_new * rows_of(columns_new);

	if (top_offset > item_count() - 1)
		top_offset -= columns_new * rows_of(columns_new);
}

// The new page takes over: its arrows, its page number, and the avatar,
// which has no room beside the grid.
static void browser_half_way(s16 *xal, s16 *xar) {
	bool grid = columns_new > 1;

	if (grid != arrows_grid) {
		browser_place_arrows(grid);
		*xal = v_browser->widgets[0].coords.x;
		*xar = v_browser->widgets[1].coords.x;
	}
	browser_page_number(*xal);
	browser_show_arrows();
	avatar_show(!grid);
}

void browser_gen_view(browser_action action, const app_entry *app) {
	app_entry *entry;
	s8 focus;

	u32 i, j;
	u16 y;

	u8 o1, o2;
	s16 xal, xar, x1, x2;
	int w1, w2;
	float xm;
	float vala = 0;
	float val1[MAX_TILES];
	float val2[MAX_TILES];
	float stepa = M_TWOPI / TRANS_STEPS;
	float step = M_PI / (TRANS_STEPS - 6);
	s16 s;
	float f1, f2;

	switch (action) {
	case BA_REMOVE:
		break;

	case BA_ADD:
	case BA_REFRESH:
		browser_set_top_offset(app);
		break;

	case BA_RELOAD:
		if (app)
			browser_set_top_offset(app);
		else if (top_offset >= item_count())
			browser_set_top_offset(NULL);
		break;

	case BA_NEXT:
		if (item_count() <= top_offset + (columns_new * rows_of(columns_new)))
			return;
		top_offset += columns_current * rows_of(columns_current);
		break;

	case BA_PREV:
		if (top_offset < 1)
			return;
		if (top_offset < columns_current * rows_of(columns_current))
			return;
		top_offset -= columns_current * rows_of(columns_current);
		break;
	}

	if (action == BA_REMOVE) {
		page_less = false;
		page_more = false;
	} else {
		page_less = top_offset > 0;
		page_more = item_count() > top_offset + (columns_new * rows_of(columns_new));
	}

	memset(val1, 0, sizeof(float) * MAX_TILES);
	memset(val2, 0, sizeof(float) * MAX_TILES);

	if (first_set) {
		o1 = AE_OFFSET;
		o2 = AE_OFFSET + MAX_TILES;
	} else {
		o1 = AE_OFFSET + MAX_TILES;
		o2 = AE_OFFSET;
	}

	first_set = !first_set;
	focus = o2;
	page_shown = action != BA_REMOVE;
	// With no app to go to, the first app and not the shop before it.
	if (!app && !top_offset && entry_count)
		++focus;

	xal = v_browser->widgets[0].coords.x;
	xar = v_browser->widgets[1].coords.x;

	w1 = tile_w(columns_current);
	w2 = tile_w(columns_new);
	x1 = (view_width - w1 * columns_current) / 2;
	x2 = (view_width - w2 * columns_new) / 2;

	if (action == BA_PREV) {
		xm = view_width / 2;
		x2 = -view_width + x2;
	} else {
		xm = -view_width / 2;
		x2 = view_width + x2;
	}

	y = columns_new == 1 ? LIST_Y : GRID_Y;

	for (i = 0; i < MAX_TILES; ++i)
		widget_free(&v_browser->widgets[o2 + i]);

	if (action != BA_REMOVE)
		for (i = 0; i < (columns_new * rows_of(columns_new)); ++i) {
			if (item_count() > top_offset + i) {
				entry = item(top_offset + i);

				if (entry && (entry == app))
					focus += i;

				if (columns_new == 1)
					widget_app_entry(&v_browser->widgets[o2 + i],
									x2, y, 0, entry);
				else
					widget_grid_app_entry(&v_browser->widgets[o2 + i],
											x2 + (i % columns_new) * w2,
											y, 0, entry);
			}

			if (((i+1) % columns_new) == 0)
				y += tile_h(columns_new);
		}

	if (action == BA_RELOAD) {
		// The new page where the slide would end, the old one gone at once.
		x2 -= view_width;
		for (j = 0; j < MAX_TILES; ++j)
			v_browser->widgets[o2 + j].coords.x = x2 +
					(j % columns_new) * w2;
		v_browser->widgets[0].coords.x = xal;
		v_browser->widgets[1].coords.x = xar;
		browser_half_way(&xal, &xar);
		view_set_focus (v_browser, focus);
	}

	for (i = 0; action != BA_RELOAD && i < TRANS_STEPS; ++i) {
		vala += stepa;
		s = roundf (156.0 * (cosf (vala) - 1));

		// adjust L/R button positions
		v_browser->widgets[0].coords.x = xal + s;
		v_browser->widgets[1].coords.x = xar - s;

		for (j = 0; j < MAX_TILES; ++j) {
			if ((i > j / columns_current) &&
					(i < TRANS_STEPS - (LIST_ROWS - j / columns_current)))
				val1[j] += step;
			if ((i > j / columns_new) &&
					(i < TRANS_STEPS - (LIST_ROWS - j / columns_new)))
				val2[j] += step;

			f1 = roundf (xm * (cosf (val1[j]) - 1));
			f2 = roundf (xm * (cosf (val2[j]) - 1));

			v_browser->widgets[o1 + j].coords.x = x1 - f1 +
					(j % columns_current) * w1;
			v_browser->widgets[o2 + j].coords.x = x2 - f2 +
					(j % columns_new) * w2;
		}

		view_plot (v_browser, 0, NULL, NULL, NULL);

		if (i == TRANS_STEPS / 2) {
			// The arrows are off the screen now.
			browser_half_way(&xal, &xar);
			view_set_focus (v_browser, focus);
		}
	}

	for (i = 0; i < MAX_TILES; ++i)
		widget_free(&v_browser->widgets[o1 + i]);

	columns_current = columns_new;

	if (action == BA_REMOVE)
		top_offset = 0;
	else
		devnet_note_app_list(action == BA_RELOAD);
}

void browser_reset_repeat(void) {
	nav_repeat.held = 0;
}

static unsigned browser_directions(u32 buttons) {
	return (buttons & PADS_UP ? BN_UP : 0) |
		(buttons & PADS_RIGHT ? BN_RIGHT : 0) |
		(buttons & PADS_DOWN ? BN_DOWN : 0) |
		(buttons & PADS_LEFT ? BN_LEFT : 0);
}

bool browser_set_focus(u32 bd, u32 bh) {
	unsigned key = browser_repeat_step(&nav_repeat, browser_directions(bd),
			browser_directions(bh), ticks_to_millisecs(gettime()));
	if (!key)
		return false;

	if (settings.edge_paging && (key == BN_LEFT || key == BN_RIGHT)) {
		int base = AE_OFFSET + (first_set ? 0 : MAX_TILES);
		int local = v_browser->focus - base;
		if (local >= 0 && local < columns_current * rows_of(columns_current) &&
				(unsigned) (top_offset + local) < item_count()) {
			int target = browser_edge_step(top_offset + local, item_count(),
					columns_current, rows_of(columns_current), key);
			if (target < top_offset)
				browser_gen_view(BA_PREV, item(target));
			else if (target >= top_offset + columns_current * rows_of(columns_current))
				browser_gen_view(BA_NEXT, item(target));
			else
				view_set_focus(v_browser, base + target - top_offset);
			return true;
		}
	}

	if (columns_current == 1) {
		if (key == BN_UP) {
			view_set_focus_prev(v_browser);
			return true;
		}

		if (key == BN_DOWN) {
			view_set_focus_next(v_browser);
			return true;
		}

		return true;
	} else {
		if (key == BN_LEFT) {
			view_set_focus_prev(v_browser);
			return true;
		}

		if (key == BN_RIGHT) {
			view_set_focus_next(v_browser);
			return true;
		}

		if (key == BN_UP) {
			view_move_focus(v_browser, -columns_current);
			return true;
		}

		if (key == BN_DOWN) {
			view_move_focus(v_browser, columns_current);
			return true;
		}

		return true;
	}
}

// The item with the focus, or -1.
static int selected(void) {
	int i;

	if (!v_browser || !page_shown)
		return -1;
	i = v_browser->focus - AE_OFFSET - (first_set ? 0 : MAX_TILES);
	if (i < 0 || i >= MAX_TILES || top_offset + i >= item_count())
		return -1;
	return top_offset + i;
}

app_entry *browser_sel(void) {
	int i = selected();

	return i > 0 ? item(i) : NULL;
}

bool browser_shop_selected(void) {
	return selected() == 0;
}

bool browser_is_empty(void) {
	return !page_shown;
}

void browser_switch_mode(void) {
	const app_entry *app = browser_shop_selected() ? &shop_item : browser_sel();
	int mode = 0;

	if (columns_current == 1) {
		columns_new = GRID_COLUMNS;
		mode = 1;
	} else {
		columns_new = 1;
	}

	if (v_browser)
		browser_gen_view(BA_REFRESH, app);

	if (settings.browse_mode != mode)
		settings.browse_mode = mode;
}

void browser_set_shop_updates(int updates) {
	static int shown;
	widget *w = &v_browser->widgets[first_set ? AE_OFFSET : AE_OFFSET + MAX_TILES];
	s16 x, y;
	u32 flags;

	if (updates == shown)
		return;
	shown = updates;
	if (updates)
		widget_set_shop_badge(updates);
	shop_item.run_state = updates ? APP_RUN_SHOP : APP_RUN_UNCHANGED;
	// Drawn again where it is, if it is on the page shown.
	if (top_offset || !page_shown || !w->layer_count)
		return;
	x = w->coords.x;
	y = w->coords.y;
	flags = w->flags & (WF_FOCUSED | WF_CURSOR);
	widget_free(w);
	if (columns_current == 1)
		widget_app_entry(w, x, y, 0, &shop_item);
	else
		widget_grid_app_entry(w, x, y, 0, &shop_item);
	widget_set_flag(w, flags, true);
}
