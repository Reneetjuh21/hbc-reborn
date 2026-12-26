// The on-screen keyboard's keys: see shopkeys.h.

#include <string.h>

#include "shopkeys.h"

static const char chars[SK_CHARS + 1] =
	"1234567890"
	"qwertyuiop"
	"asdfghjkl-"
	"zxcvbnm._+";

// The wide keys' first columns; each ends where the next begins.
static const int wide_at[SK_KEYS - SK_CHARS + 1] = { 0, 4, 7, SK_COLUMNS };

char shopkeys_char(int key) {
	return key >= 0 && key < SK_CHARS ? chars[key] : 0;
}

int shopkeys_move(int key, unsigned direction) {
	int n = SK_KEYS - SK_CHARS, column, row, k;

	if (key < 0 || key >= SK_KEYS)
		return 0;
	if (key >= SK_CHARS) {
		k = key - SK_CHARS;
		if (direction == SK_LEFT)
			return SK_CHARS + (k + n - 1) % n;
		if (direction == SK_RIGHT)
			return SK_CHARS + (k + 1) % n;
		column = (wide_at[k] + wide_at[k + 1] - 1) / 2;
		return direction == SK_UP ? SK_CHARS - SK_COLUMNS + column :
				direction == SK_DOWN ? column : key;
	}
	column = key % SK_COLUMNS;
	row = key / SK_COLUMNS;
	switch (direction) {
	case SK_LEFT:
		return key - column + (column + SK_COLUMNS - 1) % SK_COLUMNS;
	case SK_RIGHT:
		return key - column + (column + 1) % SK_COLUMNS;
	case SK_UP:
		if (row)
			return key - SK_COLUMNS;
		break;
	case SK_DOWN:
		if (row < SK_ROWS - 1)
			return key + SK_COLUMNS;
		break;
	default:
		return key;
	}
	for (k = 0; column >= wide_at[k + 1]; ++k)
		;
	return SK_CHARS + k;
}

bool shopkeys_press(char *text, size_t size, int key) {
	size_t n = strlen(text);
	char c = key == SK_SPACE ? ' ' : shopkeys_char(key);

	if (key == SK_DELETE) {
		if (!n)
			return false;
		text[n - 1] = 0;
		return true;
	}
	if (!c || n + 1 >= size || (c == ' ' && (!n || text[n - 1] == ' ')))
		return false;
	text[n] = c;
	text[n + 1] = 0;
	return true;
}
