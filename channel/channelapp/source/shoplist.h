#ifndef HBC_SHOPLIST_H
#define HBC_SHOPLIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The Open Shop Channel's app list (/api/v4/contents), read from its JSON as
// it arrives. Plain C: tests/host/test_shoplist.py builds it on a PC. The list
// comes over an open network, so everything in it has a limit, and an app
// whose name could not be a folder's is left out.

#define SHOP_APPS_MAX 1024
#define SHOP_TEXT_MAX (1024 * 1024)   // all the texts together
#define SHOP_SLUG_MAX 63
#define SHOP_NAME_MAX 127             // names, authors, versions
#define SHOP_DESC_MAX 4000            // a longer description is cut

typedef enum {
	SHOP_ALL = 0,
	SHOP_GAMES,
	SHOP_EMULATORS,
	SHOP_UTILITIES,
	SHOP_MEDIA,
	SHOP_DEMOS,
	SHOP_CATEGORIES,
	SHOP_OTHER = SHOP_CATEGORIES      // only in SHOP_ALL
} shop_category;

typedef struct {
	const char *slug;                 // its folder under /apps, and its address
	const char *name, *author, *version, *about, *description;   // never NULL
	shop_category category;
	uint32_t zip_size, size;          // of the ZIP; unpacked
	bool nand, deprecated;            // WRITES_TO_NAND, DEPRECATED
	uint32_t released;                // seconds since 1970, 0: unknown
	// Its program as the shop has it, to tell whether the card has the same.
	uint32_t boot_size;
	uint8_t boot_md5[16];
	bool boot_known, boot_elf;        // the two above are there; boot.elf, not boot.dol
} shop_app;

typedef struct shoplist shoplist;

shoplist *shoplist_new(void);         // NULL: no memory
void shoplist_free(shoplist *l);
// The next piece of the JSON. 0, or -errno, after which it takes no more:
// -EBADMSG for what is not the list, -EFBIG over a limit, -ENOMEM.
int shoplist_feed(shoplist *l, const uint8_t *data, size_t size);
// The JSON has ended: 0 if it was whole; the apps are then sorted by name.
int shoplist_end(shoplist *l);
int shoplist_count(const shoplist *l);
const shop_app *shoplist_get(const shoplist *l, int i);

// The apps of a category whose name, author or folder has every word of search
// (upper and lower case alike; "" is all). Their numbers go to out, at most
// max; returns how many.
int shoplist_find(const shoplist *l, shop_category category, const char *search, uint16_t *out,
		int max);

#endif
