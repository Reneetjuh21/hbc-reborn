// Comparing versions: see shopversion.h. Plain C: tests/host/test_shopversion.py.

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include "shopversion.h"

#define DAY (24 * 60 * 60)

static bool digit(char c) {
	return c >= '0' && c <= '9';
}

static const char *begin(const char *s) {
	while (isspace((unsigned char) *s))
		++s;
	if ((*s == 'v' || *s == 'V') && digit(s[1]))
		++s;
	return s;
}

static size_t length(const char *s) {
	size_t n = strlen(s);

	while (n && isspace((unsigned char) s[n - 1]))
		--n;
	return n;
}

// Two runs of digits as whole numbers.
static int whole(const char *a, size_t an, const char *b, size_t bn) {
	int r;

	for (; an && *a == '0'; ++a, --an)
		;
	for (; bn && *b == '0'; ++b, --bn)
		;
	if (an != bn)
		return an < bn ? -1 : 1;
	r = memcmp(a, b, an);
	return r < 0 ? -1 : r > 0;
}

// The same as what follows a decimal point: 21 is less than 3.
static int fraction(const char *a, size_t an, const char *b, size_t bn) {
	size_t i;

	for (i = 0; i < an || i < bn; ++i) {
		int d = (i < an ? a[i] : '0') - (i < bn ? b[i] : '0');

		if (d)
			return d < 0 ? -1 : 1;
	}
	return 0;
}

static size_t digits(const char *s, size_t n) {
	size_t i;

	for (i = 0; i < n && digit(s[i]); ++i)
		;
	return i;
}

// b against a: *sure is false when only a guess can be made.
static int by_number(const char *a, size_t an, const char *b, size_t bn, bool *sure) {
	int part = 0, r;

	*sure = true;
	while (an || bn) {
		size_t x = digits(a, an), y = digits(b, bn);

		if (x && y) {
			r = whole(b, y, a, x);
			if (r) {
				// "0.3" can come after "0.21" or before it.
				bool two = part == 1 && !(x < an && a[x] == '.') && !(y < bn && b[y] == '.');

				*sure = !two || fraction(b, y, a, x) == r;
				return r;
			}
			++part;
			a += x;
			an -= x;
			b += y;
			bn -= y;
			continue;
		}
		if (an && bn && tolower((unsigned char) *a) == tolower((unsigned char) *b)) {
			if (*a != '.')
				part = 2;             // not a first ".": no decimal point
			++a;
			--an;
			++b;
			--bn;
			continue;
		}
		// "1.0" and "1": the same when all that is left of one is ".0".
		if (part && (!an || !bn)) {
			const char *s = an ? a : b;
			size_t n = an ? an : bn, i;

			for (i = 0; i < n && (s[i] == '.' || digit(s[i])); ++i)
				if (s[i] > '0') {
					if (s[0] != '.')
						break;
					return an ? -1 : 1;
				}
			if (i == n)
				return 0;
		}
		*sure = false;
		return 1;
	}
	return 0;
}

int shop_version_compare(const char *card, int64_t card_date, const char *shop, int64_t shop_date) {
	const char *a = begin(card), *b = begin(shop);
	bool sure;
	int r = by_number(a, length(a), b, length(b), &sure);

	if (sure || card_date <= 0 || shop_date <= 0)
		return r;
	// The date in meta.xml has no time of day.
	if (shop_date > card_date + DAY)
		return 1;
	if (card_date > shop_date + DAY)
		return -1;
	return r;
}
