#ifndef HBC_SHOPVERSION_H
#define HBC_SHOPVERSION_H

#include <stdint.h>

// Whether the shop's version of an app is newer than the one on the card: more
// than 0 if it is, or if that cannot be told; 0 for the same; less than 0 for
// an older one. Versions are free text ("v1.2", "4.0 r1283", "Beta 2.3"): where
// their numbers do not settle it the release dates do (seconds; 0: unknown).
int shop_version_compare(const char *card, int64_t card_date, const char *shop, int64_t shop_date);

#endif
