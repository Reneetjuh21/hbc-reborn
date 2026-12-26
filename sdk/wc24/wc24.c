/* wc24: see wc24.h. Public domain. */

#include "wc24.h"

#include <stdio.h>
#include <string.h>

/* nwc24msg.cfg, big-endian (WiiBrew; Dolphin's NWC24Config.h). */
#define OFF_VERSION 0x04
#define OFF_NUMBER 0x08
#define OFF_ID_COUNT 0x10
#define OFF_STAGE 0x14
#define OFF_DOMAIN 0x18          /* then the password (0x58) and mlchkid (0x78) */
#define OFF_URLS 0x9c
#define OFF_CHECKSUM 0x3fc

#define CONFIG_MAGIC 0x57634366u /* "WcCf" */
#define CONFIG_FORMAT 8
#define MAX_ID_COUNT 32

static uint32_t get32(const uint8_t *p) {
	return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

/* A text field: it need not end in a NUL, and what is not plain ASCII, or
 * would need escaping in JSON, becomes '?'. */
static void get_text(char *out, const uint8_t *in, size_t size) {
	size_t i;

	for (i = 0; i < size - 1 && in[i]; ++i)
		out[i] = in[i] > ' ' && in[i] < 0x7f && in[i] != '"' && in[i] != '\\' ? (char) in[i] : '?';
	memset(out + i, 0, size - i);
}

int wc24_config_parse(const uint8_t *file, wc24_config *out) {
	uint32_t sum = 0;
	int i;

	memset(out, 0, sizeof(*out));
	for (i = 0; i < OFF_CHECKSUM; i += 4)
		sum += get32(file + i);
	if (get32(file) != CONFIG_MAGIC || get32(file + OFF_VERSION) != CONFIG_FORMAT ||
			get32(file + OFF_CHECKSUM) != sum || get32(file + OFF_ID_COUNT) >= MAX_ID_COUNT ||
			get32(file + OFF_STAGE) > WC24_STAGE_REGISTERED)
		return WC24_E_FORMAT;
	out->wii_number = (uint64_t) get32(file + OFF_NUMBER) << 32 | get32(file + OFF_NUMBER + 4);
	out->id_count = get32(file + OFF_ID_COUNT);
	out->stage = get32(file + OFF_STAGE);
	get_text(out->domain, file + OFF_DOMAIN, WC24_DOMAIN_LEN);
	for (i = 0; i < WC24_URLS; ++i)
		get_text(out->url[i], file + OFF_URLS + i * WC24_URL_LEN, WC24_URL_LEN);
	return WC24_OK;
}

wc24_service wc24_config_service(const wc24_config *c) {
	if (!c->domain[0])
		return WC24_SERVICE_NONE;
	if (!strcmp(c->domain, "@wii.com"))
		return WC24_SERVICE_NINTENDO;
	if (!strcmp(c->domain, "@rc24.xyz"))
		return WC24_SERVICE_WIILINK;
	return WC24_SERVICE_OTHER;
}

const char *wc24_describe(const wc24_status *st, char *out, size_t size) {
	const wc24_config *c = &st->config;
	const char *pending = c->stage == WC24_STAGE_REGISTERED ? "" : ", not registered";

	if (st->result == WC24_E_FORMAT) {
		snprintf(out, size, "Damaged settings");
		return out;
	}
	if (st->result != WC24_OK) {
		snprintf(out, size, "Not set up");
		return out;
	}
	switch (wc24_config_service(c)) {
	case WC24_SERVICE_WIILINK:
		snprintf(out, size, "WiiLink%s", pending);
		break;
	case WC24_SERVICE_OTHER:
		snprintf(out, size, "Other: %s%s", c->domain + (c->domain[0] == '@'), pending);
		break;
	case WC24_SERVICE_NINTENDO:
		snprintf(out, size, *pending ? "Not set up" : "Nintendo's (offline)");
		break;
	default:
		snprintf(out, size, "Not set up");
	}
	return out;
}

const char *wc24_strerror(int code) {
	switch (code) {
	case WC24_OK: return "OK";
	case WC24_E_FORMAT: return "the WiiConnect24 settings are damaged";
	case WC24_E_MISSING: return "the WiiConnect24 settings cannot be read";
	/* KD's, as Dolphin names them (NWC24Config.h). */
	case -1: return "fatal error";
	case -3: return "invalid value";
	case -5: return "missing value";
	case -13: return "not found";
	case -14: return "damaged data";
	case -16: return "a file does not open";
	case -17: return "a file does not close";
	case -18: return "a file cannot be read";
	case -19: return "a file cannot be written";
	case -31: return "network error";
	case -32: return "server error";
	case -34: return "no Wii number yet";
	case -35: return "Wii number not registered yet";
	case -36: return "already registered";
	case -39: return "WiiConnect24 is off";
	case -44: return "not registered";
	case -71: return "damaged message";
	case -72: return "message too big";
	default: return "unknown error";
	}
}

#ifndef WC24_NO_OGC

#include <gccore.h>
#include <ogc/conf.h>

static char cfg_path[] ATTRIBUTE_ALIGN(32) = "/shared2/wc24/nwc24msg.cfg";
static char cbk_path[] ATTRIBUTE_ALIGN(32) = "/shared2/wc24/nwc24msg.cbk";

int wc24_read_status(wc24_status *st) {
	static u8 file[WC24_CONFIG_SIZE] ATTRIBUTE_ALIGN(32);
	char *paths[2] = { cfg_path, cbk_path };
	s32 r;
	int i;

	memset(st, 0, sizeof(*st));
	st->result = WC24_E_MISSING;
	for (i = 0; i < 2 && st->result != WC24_OK; ++i) {
		s32 fd = IOS_Open(paths[i], IPC_OPEN_READ);

		if (fd < 0)
			continue;
		r = IOS_Read(fd, file, sizeof(file));
		IOS_Close(fd);
		st->result = r == (s32) sizeof(file) ? wc24_config_parse(file, &st->config) : WC24_E_FORMAT;
		st->from_backup = i;
	}
	memset(file, 0, sizeof(file));   /* the password and mlchkid */

	r = CONF_GetWiiConnect24();      /* NET.WCFG */
	st->enabled = r < 0 ? -1 : r & 1;
	r = CONF_GetShutdownMode();      /* IPL.IDL */
	st->standby = r < 0 ? -1 : r == CONF_SHUTDOWN_IDLE;
	return st->result;
}

#endif
