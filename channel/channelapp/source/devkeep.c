#include <errno.h>
#include <fcntl.h>
#include <string.h>

#include <ogcsys.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>

#include "devkeep.h"
#include "tcp.h"

int devkeep_next (s32 s, u8 *hdr, u32 served, bool (*go_on)(void)) {
	u64 start = gettime ();
	s32 res;

	if (served >= DEVKEEP_REQUESTS)
		return DEVKEEP_CLOSE;

	// An accepted socket can be a blocking one (in Dolphin it is): the read
	// below would then wait for a quiet client for ever, and HBC with it.
	res = net_fcntl (s, F_GETFL, 0);
	if (res < 0 || net_fcntl (s, F_SETFL, res | 4) < 0)
		return DEVKEEP_CLOSE;

	while (true) {
		if (!go_on ())
			return DEVKEEP_DROP;
		res = net_read (s, hdr, 1);
		if (res == 1)
			break;
		// 0: closed; IOS says -EAGAIN for an open connection without data.
		if (res != -EAGAIN ||
				ticks_to_millisecs (diff_ticks (start, gettime ())) >= DEVKEEP_IDLE_MS)
			return DEVKEEP_DROP;
		tcp_wait_readable (s, 10);
	}
	// Only file requests share a connection.
	if (!tcp_read_timeout (s, hdr + 1, 15, NULL, NULL, 400) ||
			memcmp (hdr, "HBCF", 4) || !go_on ())
		return DEVKEEP_DROP;
	return DEVKEEP_NEXT;
}
