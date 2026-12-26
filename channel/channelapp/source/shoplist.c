// The shop's app list from its JSON: see shoplist.h.

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "shoplist.h"

#define DEPTH_MAX 12
#define KEY_MAX 24                    // a longer key is none of ours
#define TOKEN_MAX (SHOP_DESC_MAX + 8)
#define BLOCK (32 * 1024)

// The texts, in blocks that never move.
typedef struct block {
	struct block *next;
	size_t used;
	char text[BLOCK];
} block;

enum { WANT_VALUE, WANT_FIRST_VALUE, WANT_KEY, WANT_FIRST_KEY, WANT_COLON, WANT_NEXT, DONE };
enum { TOKEN_NONE, TOKEN_STRING, TOKEN_WORD };

typedef struct {
	bool object;
	char key[KEY_MAX];                // of the value being read, "" when long
} level;

struct shoplist {
	shop_app apps[SHOP_APPS_MAX];
	int count;
	block *blocks;
	size_t text_total;

	int error;
	bool sorted;
	int depth, want, token;
	level at[DEPTH_MAX];
	char text[TOKEN_MAX + 1];         // the string or number being read
	size_t len;
	bool cut;                         // it was longer
	bool escape;
	int hex;                          // digits of a \u still to come
	unsigned code, high;              // its value; a first half waiting

	shop_app app;                     // the one being read
	bool app_ok, wii, platforms;
};

shoplist *shoplist_new(void) {
	return calloc(1, sizeof(shoplist));
}

void shoplist_free(shoplist *l) {
	block *b, *next;

	if (!l)
		return;
	for (b = l->blocks; b; b = next) {
		next = b->next;
		free(b);
	}
	free(l);
}

static const char *keep(shoplist *l, const char *text) {
	size_t n = strlen(text) + 1;
	block *b = l->blocks;
	char *out;

	if (n == 1)
		return "";
	if (!b || BLOCK - b->used < n) {
		if (l->text_total + BLOCK > SHOP_TEXT_MAX) {
			l->error = -EFBIG;
			return "";
		}
		b = malloc(sizeof(*b));
		if (!b) {
			l->error = -ENOMEM;
			return "";
		}
		b->next = l->blocks;
		b->used = 0;
		l->blocks = b;
		l->text_total += BLOCK;
	}
	out = b->text + b->used;
	memcpy(out, text, n);
	b->used += n;
	return out;
}

// Cuts text to max bytes, not inside a UTF-8 character.
static void cut_text(char *text, size_t max) {
	size_t n = strlen(text);

	if (n <= max)
		return;
	n = max;
	while (n && (text[n] & 0xc0) == 0x80)
		--n;
	text[n] = 0;
}

// A name that is one folder on FAT and needs no escapes in an address.
static bool slug_ok(const char *s) {
	size_t n = strlen(s);
	const char *p;

	if (!n || n > SHOP_SLUG_MAX || s[0] == '.' || s[n - 1] == '.')
		return false;
	for (p = s; *p; ++p)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
				*p == '-' || *p == '_' || *p == '.'))
			return false;
	return true;
}

static shop_category category_of(const char *s) {
	static const char *const names[] = { "", "games", "emulators", "utilities", "media", "demos" };
	int i;

	for (i = SHOP_GAMES; i < SHOP_CATEGORIES; ++i)
		if (!strcmp(s, names[i]))
			return i;
	return SHOP_OTHER;
}

static uint32_t number(const char *s) {
	uint64_t v = 0;

	if (!*s)
		return 0;
	for (; *s; ++s) {
		if (*s < '0' || *s > '9')
			return 0;
		v = v * 10 + *s - '0';
		if (v > UINT32_MAX)
			return UINT32_MAX;
	}
	return v;
}

static bool md5_of(const char *s, uint8_t out[16]) {
	int i, c, d;

	if (strlen(s) != 32)
		return false;
	for (i = 0; i < 32; ++i) {
		c = s[i];
		d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (d < 0)
			return false;
		out[i / 2] = out[i / 2] << 4 | d;
	}
	return true;
}

// ---- What the values mean -----------------------------------------------------

// Whether the value being read is at this path inside an app.
static bool here(const shoplist *l, const char *a, const char *b, const char *c) {
	const char *want[3] = { a, b, c };
	int i, n = c ? 3 : b ? 2 : 1;

	if (l->depth != n + 1)
		return false;
	for (i = 0; i < n; ++i)
		if (!l->at[i + 1].object || strcmp(l->at[i + 1].key, want[i]))
			return false;
	return true;
}

// Whether it is in this array of an app.
static bool in_array(const shoplist *l, const char *key) {
	return l->depth == 3 && l->at[1].object && !l->at[2].object && !strcmp(l->at[1].key, key);
}

static void one_line(char *s) {
	for (; *s; ++s)
		if ((unsigned char) *s < ' ')
			*s = ' ';
}

static void value(shoplist *l, bool string) {
	shop_app *a = &l->app;
	char *t = l->text;

	if (!l->depth || l->at[0].object) {
		l->error = -EBADMSG;          // the list is an array
		return;
	}
	if (string && in_array(l, "flags")) {
		if (!strcmp(t, "WRITES_TO_NAND"))
			a->nand = true;
		else if (!strcmp(t, "DEPRECATED"))
			a->deprecated = true;
	} else if (string && in_array(l, "supported_platforms")) {
		l->platforms = true;
		if (!strcmp(t, "wii"))
			l->wii = true;
	} else if (!string) {
		if (here(l, "uncompressed_size", NULL, NULL))
			a->size = number(t);
		else if (here(l, "assets", "archive", "size"))
			a->zip_size = number(t);
		else if (here(l, "assets", "binary", "size"))
			a->boot_size = number(t);
		else if (here(l, "release_date", NULL, NULL))
			a->released = number(t);
	} else if (here(l, "slug", NULL, NULL)) {
		l->app_ok = !l->cut && slug_ok(t);
		a->slug = l->app_ok ? keep(l, t) : "";
	} else if (here(l, "assets", "binary", "hash")) {
		a->boot_known = !l->cut && md5_of(t, a->boot_md5);
	} else if (here(l, "assets", "binary", "url")) {
		a->boot_elf = l->len > 4 && !strcasecmp(t + l->len - 4, ".elf");
	} else if (here(l, "category", NULL, NULL)) {
		a->category = category_of(t);
	} else if (here(l, "description", "long", NULL)) {
		cut_text(t, SHOP_DESC_MAX);
		a->description = keep(l, t);
	} else {
		const char **field = here(l, "name", NULL, NULL) ? &a->name :
				here(l, "author", NULL, NULL) ? &a->author :
				here(l, "version", NULL, NULL) ? &a->version :
				here(l, "description", "short", NULL) ? &a->about : NULL;

		if (field) {
			cut_text(t, field == &a->about ? 2 * SHOP_NAME_MAX : SHOP_NAME_MAX);
			one_line(t);
			*field = keep(l, t);
		}
	}
}

static void app_begins(shoplist *l) {
	memset(&l->app, 0, sizeof(l->app));
	l->app.slug = l->app.name = l->app.author = l->app.version = l->app.about =
			l->app.description = "";
	l->app.category = SHOP_OTHER;
	l->app_ok = l->wii = l->platforms = false;
}

static void app_ends(shoplist *l) {
	int i;

	// Not for a Wii, or nothing to install: not shown.
	if (!l->app_ok || !l->app.zip_size || (l->platforms && !l->wii))
		return;
	for (i = 0; i < l->count; ++i)
		if (!strcasecmp(l->apps[i].slug, l->app.slug))
			return;
	if (l->count == SHOP_APPS_MAX) {
		l->error = -EFBIG;
		return;
	}
	if (!l->app.boot_size)
		l->app.boot_known = false;
	if (!l->app.name[0])
		l->app.name = l->app.slug;
	l->apps[l->count++] = l->app;
}

// ---- The JSON -------------------------------------------------------------------

static void put(shoplist *l, char c) {
	if (l->len < TOKEN_MAX)
		l->text[l->len++] = c;
	else
		l->cut = true;
}

static void put_code(shoplist *l, unsigned c) {
	if (!c)
		c = ' ';
	if (c < 0x80) {
		put(l, c);
	} else if (c < 0x800) {
		put(l, 0xc0 | c >> 6);
		put(l, 0x80 | (c & 63));
	} else if (c < 0x10000) {
		put(l, 0xe0 | c >> 12);
		put(l, 0x80 | (c >> 6 & 63));
		put(l, 0x80 | (c & 63));
	} else {
		put(l, 0xf0 | c >> 18);
		put(l, 0x80 | (c >> 12 & 63));
		put(l, 0x80 | (c >> 6 & 63));
		put(l, 0x80 | (c & 63));
	}
}

// Half a pair that its other half did not follow.
static void lone_half(shoplist *l) {
	if (l->high)
		put(l, '?');
	l->high = 0;
}

static void escaped(shoplist *l, char c) {
	static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
	const char *p;

	l->escape = false;
	if (c == 'u') {
		l->hex = 4;
		l->code = 0;
		return;
	}
	lone_half(l);
	p = c ? strchr(from, c) : NULL;
	if (!p)
		l->error = -EBADMSG;
	else
		put(l, to[p - from]);
}

static void hex_digit(shoplist *l, char c) {
	int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
			c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;

	if (d < 0) {
		l->error = -EBADMSG;
		return;
	}
	l->code = l->code << 4 | d;
	if (--l->hex)
		return;
	if (l->code >= 0xdc00 && l->code < 0xe000) {
		if (l->high)
			put_code(l, 0x10000 + ((l->high - 0xd800) << 10) + (l->code - 0xdc00));
		else
			put(l, '?');
		l->high = 0;
		return;
	}
	lone_half(l);
	if (l->code >= 0xd800 && l->code < 0xdc00)
		l->high = l->code;
	else
		put_code(l, l->code);
}

static void value_done(shoplist *l) {
	l->want = l->depth ? WANT_NEXT : DONE;
}

static void token_done(shoplist *l) {
	bool string = l->token == TOKEN_STRING;

	l->text[l->len] = 0;
	l->token = TOKEN_NONE;
	if (string && (l->want == WANT_KEY || l->want == WANT_FIRST_KEY)) {
		level *v = &l->at[l->depth - 1];

		if (l->cut || l->len >= KEY_MAX)
			v->key[0] = 0;
		else
			strcpy(v->key, l->text);
		l->want = WANT_COLON;
		return;
	}
	value(l, string);
	value_done(l);
}

static void token_begins(shoplist *l, int token) {
	l->token = token;
	l->len = 0;
	l->cut = l->escape = false;
	l->hex = 0;
	l->high = 0;
}

static void opens(shoplist *l, bool object) {
	if (l->depth == DEPTH_MAX || (!l->depth && object) || (l->depth == 1 && !object)) {
		l->error = -EBADMSG;
		return;
	}
	if (l->depth == 1)
		app_begins(l);
	l->at[l->depth].object = object;
	l->at[l->depth].key[0] = 0;
	l->depth++;
	l->want = object ? WANT_FIRST_KEY : WANT_FIRST_VALUE;
}

static void closes(shoplist *l, bool object) {
	if (!l->depth || l->at[l->depth - 1].object != object) {
		l->error = -EBADMSG;
		return;
	}
	l->depth--;
	if (l->depth == 1)
		app_ends(l);
	value_done(l);
}

static void structure(shoplist *l, char c) {
	bool value_next = l->want == WANT_VALUE || l->want == WANT_FIRST_VALUE;

	switch (c) {
	case ' ': case '\t': case '\r': case '\n':
		return;
	case '"':
		if (value_next || l->want == WANT_KEY || l->want == WANT_FIRST_KEY) {
			token_begins(l, TOKEN_STRING);
			return;
		}
		break;
	case '{': case '[':
		if (value_next) {
			opens(l, c == '{');
			return;
		}
		break;
	case '}':
		if (l->want == WANT_NEXT || l->want == WANT_FIRST_KEY) {
			closes(l, true);
			return;
		}
		break;
	case ']':
		if (l->want == WANT_NEXT || l->want == WANT_FIRST_VALUE) {
			closes(l, false);
			return;
		}
		break;
	case ':':
		if (l->want == WANT_COLON) {
			l->want = WANT_VALUE;
			return;
		}
		break;
	case ',':
		if (l->want == WANT_NEXT) {
			l->want = l->at[l->depth - 1].object ? WANT_KEY : WANT_VALUE;
			return;
		}
		break;
	default:
		if (value_next && ((c >= '0' && c <= '9') || c == '-' || (c >= 'a' && c <= 'z'))) {
			token_begins(l, TOKEN_WORD);
			put(l, c);
			return;
		}
		break;
	}
	l->error = -EBADMSG;
}

int shoplist_feed(shoplist *l, const uint8_t *data, size_t size) {
	size_t i;

	for (i = 0; i < size && !l->error; ++i) {
		char c = data[i];

		if (l->token == TOKEN_STRING) {
			if (l->hex)
				hex_digit(l, c);
			else if (l->escape)
				escaped(l, c);
			else if (c == '\\')
				l->escape = true;
			else if ((unsigned char) c < ' ')
				l->error = -EBADMSG;
			else {
				lone_half(l);
				if (c == '"')
					token_done(l);
				else
					put(l, c);
			}
			continue;
		}
		if (l->token == TOKEN_WORD) {
			if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '-' ||
					c == '+' || c == 'E') {
				put(l, c);
				continue;
			}
			token_done(l);
			if (l->error)
				break;
		}
		structure(l, c);
	}
	return l->error;
}

static int by_name(const void *a, const void *b) {
	const shop_app *x = a, *y = b;
	int r = strcasecmp(x->name, y->name);

	return r ? r : strcmp(x->slug, y->slug);
}

int shoplist_end(shoplist *l) {
	if (!l->error && l->want != DONE)
		l->error = -EBADMSG;
	if (!l->error && !l->sorted) {
		qsort(l->apps, l->count, sizeof(l->apps[0]), by_name);
		l->sorted = true;
	}
	return l->error;
}

int shoplist_count(const shoplist *l) {
	return l->count;
}

const shop_app *shoplist_get(const shoplist *l, int i) {
	return i >= 0 && i < l->count ? &l->apps[i] : NULL;
}

// ---- Search ---------------------------------------------------------------------

static char lower(char c) {
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool has(const char *text, const char *word, size_t n) {
	size_t i;

	for (; *text; ++text) {
		for (i = 0; i < n && text[i] && lower(text[i]) == lower(word[i]); ++i)
			;
		if (i == n)
			return true;
	}
	return false;
}

static bool matches(const shop_app *a, const char *search) {
	while (*search) {
		size_t n = strcspn(search, " ");

		if (n && !has(a->name, search, n) && !has(a->author, search, n) && !has(a->slug, search, n))
			return false;
		search += n;
		search += strspn(search, " ");
	}
	return true;
}

int shoplist_find(const shoplist *l, shop_category category, const char *search, uint16_t *out,
		int max) {
	int i, n = 0;

	for (i = 0; i < l->count && n < max; ++i)
		if ((category == SHOP_ALL || l->apps[i].category == category) &&
				matches(&l->apps[i], search))
			out[n++] = i;
	return n;
}
