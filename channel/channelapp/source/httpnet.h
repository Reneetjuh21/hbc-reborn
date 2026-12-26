#ifndef HBC_HTTPNET_H
#define HBC_HTTPNET_H

#include "http.h"

// http.c's connection on the Wii: a TCP socket that never waits inside IOS,
// except to look up the server's address. One at a time, for one thread.
extern const http_io httpnet_io;

// Looks the server up; it is asked once, then kept. 0, or -errno. IOS can take
// long over it and cannot be stopped.
int httpnet_resolve(const char *host);
// Another thread: what is going on ends soon, with -ECANCELED, and so does
// what comes after, until it is called with false.
void httpnet_cancel(bool cancel);

#endif
