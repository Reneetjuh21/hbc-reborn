#ifndef HBC_SHOP_H
#define HBC_SHOP_H

#include <stdbool.h>
#include <stddef.h>

// The shop (shop.c): an Open Shop Channel client. Lists its apps, finds them
// by category or name, and installs them on the device the app list shows.
// Runs its own frame loop, in place of the app list. True when an app was
// installed: its folder is in dirname, for the app list to go to.
bool shop_show(char *dirname, size_t size);
// Before the network and the card are taken down.
// Each frame of the app list: once the network is up, gets the list in the
// background, and keeps the number of updates for the apps on the card.
void shop_look(void);
int shop_updates(void);
void shop_deinit(void);
// For HBCS: ,"shop":{...}.
int shop_status_json(char *buf, int size);

#endif
