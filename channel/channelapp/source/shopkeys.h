#ifndef HBC_SHOPKEYS_H
#define HBC_SHOPKEYS_H

#include <stdbool.h>
#include <stddef.h>

// The shop's on-screen keyboard: which key is where, and what each does to
// the text. No drawing, so tests/host/test_shopkeys.py runs it on a PC.

#define SK_COLUMNS 10
#define SK_ROWS 4
#define SK_CHARS (SK_COLUMNS * SK_ROWS)
enum { SK_SPACE = SK_CHARS, SK_DELETE, SK_DONE, SK_KEYS };   // the wide keys, under the rest
enum { SK_UP = 1, SK_RIGHT = 2, SK_DOWN = 4, SK_LEFT = 8 };   // as browser_nav.h's

char shopkeys_char(int key);                   // 0 for a wide key
int shopkeys_move(int key, unsigned direction);   // rounds the ends of a row and column
// Whether text changed: a character, a space (not first or twice), or the last
// one taken away. size: text's, with its 0.
bool shopkeys_press(char *text, size_t size, int key);

#endif
