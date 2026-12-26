#ifndef _DEVKEEP_H_
#define _DEVKEEP_H_

#include <gctypes.h>

// A connection kept open for more file requests (HBCF flag 0x80, protocol
// 10, docs/devnet.md), for HBC's loader thread and the in-app agent. The
// numbers are the protocol's: hbc.py counts and times the same way, so that
// it never sends a request as the Wii closes.
#define DEVKEEP_REQUESTS 32
#define DEVKEEP_IDLE_MS 1000

enum {
	DEVKEEP_DROP = -1,   // the client is gone or quiet, or go_on said no: net_close
	DEVKEEP_CLOSE = 0,   // the last request was answered: tcp_close
	DEVKEEP_NEXT = 1     // hdr holds the next one's header
};

// Waits for the next request on s after `served` of them. go_on is asked
// every few ms, so HBC can leave: its network thread has half a second.
int devkeep_next (s32 s, u8 *hdr, u32 served, bool (*go_on)(void));

#endif
