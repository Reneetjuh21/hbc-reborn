/* wc24: what a Wii's WiiConnect24 is set up for, for libogc programs.
 *
 * WiiConnect24 is the Wii's own mail and download service, run by IOS ("KD").
 * Nintendo's servers are gone; WiiLink runs new ones, and a Wii patched for
 * them has their addresses in /shared2/wc24/nwc24msg.cfg. This library reads
 * that file and the Wii Menu's WiiConnect24 settings. It only reads: nothing
 * on the NAND changes, no account is made and no server is contacted.
 *
 * Usage:
 *     wc24_status st;
 *     char text[40];
 *     wc24_read_status(&st);                       // about 1 KB from the NAND
 *     puts(wc24_describe(&st, text, sizeof(text)));   // "WiiLink"
 *
 * The parsing is plain C and builds on a PC with -DWC24_NO_OGC.
 * Formats: docs/plans/wc24.md. Public domain, as sdk/mboard.
 */

#ifndef WC24_H
#define WC24_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WC24_VERSION "0.1.0"

#define WC24_CONFIG_SIZE 0x400   /* nwc24msg.cfg, and its backup .cbk */
#define WC24_DOMAIN_LEN 0x40
#define WC24_URL_LEN 0x80

/* Results. KD's own codes (wc24_strerror) are small negative numbers. */
#define WC24_OK 0
#define WC24_E_FORMAT (-1001)    /* not a valid nwc24msg.cfg */
#define WC24_E_MISSING (-1002)   /* neither the file nor its backup opens */

/* How far the account is. */
enum { WC24_STAGE_NONE = 0, WC24_STAGE_GENERATED = 1, WC24_STAGE_REGISTERED = 2 };

/* The five addresses. */
enum { WC24_URL_ACCOUNT, WC24_URL_CHECK, WC24_URL_RECEIVE, WC24_URL_DELETE, WC24_URL_SEND, WC24_URLS };

typedef enum {
	WC24_SERVICE_NONE,           /* no domain */
	WC24_SERVICE_NINTENDO,       /* wii.com: offline since 2013 */
	WC24_SERVICE_WIILINK,        /* rc24.xyz */
	WC24_SERVICE_OTHER           /* a server of someone's own */
} wc24_service;

/* The file holds two secrets as well, the account's password and mlchkid.
 * They are left out on purpose: the library never hands them on. */
typedef struct {
	uint64_t wii_number;         /* personal: do not log or show it unasked */
	uint32_t id_count;           /* how often the number was generated */
	uint32_t stage;              /* WC24_STAGE_* */
	char domain[WC24_DOMAIN_LEN];    /* "@rc24.xyz" */
	char url[WC24_URLS][WC24_URL_LEN];
} wc24_config;

typedef struct {
	int result;                  /* WC24_OK, or why config is empty */
	int from_backup;             /* the .cbk was read: the .cfg is damaged */
	wc24_config config;
	int enabled;                 /* the Wii Menu's WiiConnect24: 1, 0, -1 unknown */
	int standby;                 /* its standby connection: 1, 0, -1 unknown */
} wc24_status;

/* ---- Plain C ------------------------------------------------------------- */

/* Checks and reads the file's 0x400 bytes. WC24_OK or WC24_E_FORMAT. */
int wc24_config_parse(const uint8_t *file, wc24_config *out);

wc24_service wc24_config_service(const wc24_config *c);

/* One line for a menu: "WiiLink", "WiiLink, not registered", "Not set up",
 * "Nintendo's (offline)", "Other: example.org". Returns out. */
const char *wc24_describe(const wc24_status *st, char *out, size_t size);

/* A KD result or a WC24_E_* in words. */
const char *wc24_strerror(int code);

/* ---- On the Wii ---------------------------------------------------------- */

/* Fills *st; returns st->result. A few NAND reads: not from an interrupt. */
int wc24_read_status(wc24_status *st);

#ifdef __cplusplus
}
#endif

#endif
