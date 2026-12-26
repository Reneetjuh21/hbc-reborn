#ifndef _BROWSER_H_
#define _BROWSER_H_

#include <gctypes.h>

#include "view.h"

typedef enum {
	BA_ADD = 0,
	BA_REMOVE,
	BA_REFRESH,
	BA_NEXT,
	BA_PREV,
	// Rebuild the page in place, without the slide: the page that shows the
	// app given, else the current page (apps changed over the network).
	BA_RELOAD
} browser_action;

view * browser_init(void);
void browser_deinit(void);
void browser_theme_reinit(void);

void browser_gen_view(browser_action action, const app_entry *app);
bool browser_set_focus(u32 bd, u32 bh);
void browser_reset_repeat(void);
// Each frame, before it is drawn, also with an app's details over the list.
void browser_frame(void);
app_entry *browser_sel(void);   // NULL also for the shop's tile
// The first tile, which is the shop and no app, has the focus.
// The badge on the shop's tile: how many updates it has, none for 0.
void browser_set_shop_updates(int updates);
bool browser_shop_selected(void);
// No page was made yet, or it was taken away: not even the shop's tile.
bool browser_is_empty(void);
void browser_switch_mode(void);

#endif

