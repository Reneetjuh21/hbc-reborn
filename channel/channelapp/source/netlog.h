#ifndef HBC_NETLOG_FILE_H
#define HBC_NETLOG_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Why the network did not start, kept on the card: <device>:/hbc/netlog.txt.
// The log over the network says nothing when there is no network, and a Wii
// that stays off it works again only after a full restart, which forgets it
// (docs/review.md). Nothing is written while every start works.
//
// The network thread notes, the menu writes: the card is unmounted by the
// menu's side, and a note never waits for it.

#define NETLOG_LINES 32          // per run of HBC, then only the start that works
#define NETLOG_LINE 224
#define NETLOG_MAX_FILE (32 * 1024)   // then the file starts over

// What IOS says about the network just after a failed attempt. An rc below 0
// is IOS's error; NETLOG_NO_ANSWER: no answer in a second; NETLOG_NOT_ASKED.
#define NETLOG_NO_ANSWER (-9999)
#define NETLOG_NOT_ASKED (-9998)
typedef struct {
	int32_t link_rc;             // /dev/net/ncd/manage, link status
	uint32_t link[2];
	int32_t if_rc;               // /dev/net/ip/top: could it be opened
	int32_t error_rc, state_rc, ip_rc;   // interface options 1003, 1005, 4003
	uint32_t error, state, ip;
} netlog_probe;

// ---- Plain C, also built by tests/host/test_netlog.py ----

// What a failed start's result means. busy: the start was still going on when
// its time was up: a request IOS never answered, or libogc asking again and
// again for a network device that IOS does not have.
const char *netlog_reason(int32_t res, bool busy);
// One line, without its end. attempt counts from 1 in each start.
void netlog_format(char *out, size_t size, const char *when, uint32_t start, uint32_t attempt,
		int32_t res, bool busy, uint32_t took_ms, const netlog_probe *p);
// What IOS said just after a start that was still going on was stopped.
void netlog_format_after(char *out, size_t size, const char *when, uint32_t start,
		uint32_t attempt, const netlog_probe *p);
// Whether IOS has no network device: only a full restart of the Wii has helped.
bool netlog_no_device(const netlog_probe *p);
// Adds the lines to <root>/hbc/netlog.txt, made when it is not there.
bool netlog_append(const char *root, const char *const *lines, int count);

// ---- In HBC ----

// The network thread: a start begins; an attempt failed after took_ms; the
// network is up. A failed attempt that IOS has finished also asks it (at most
// some seconds).
void netlog_start(void);
void netlog_failed(int32_t res, bool busy, uint32_t took_ms);
// The cleanup after a failure is done, so IOS can be asked about a busy one.
void netlog_cleaned(void);
void netlog_up(uint32_t took_ms);
// The menu, each frame: writes what is noted, when root (NULL: no card yet).
bool netlog_pending(void);
void netlog_write(const char *root);
// The last failure's reason since the network was last up, or NULL.
const char *netlog_trouble(void);
// Failed attempts since HBC started (HBCS "net_fails").
uint32_t netlog_fails(void);

#endif
