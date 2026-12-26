# wc24

*What a Wii's WiiConnect24 is set up for: WiiLink, Nintendo's old servers, a
server of your own, or nothing.*

| | |
| --- | --- |
| **Files** | [`wc24.h`](wc24.h) and [`wc24.c`](wc24.c) |
| **Needs** | libogc |
| **Licence** | Public domain |
| **Changes on the Wii** | Nothing: it only reads |
| **Since** | HBC 1.16.3 |

This is the read-only part of phase 1 of [the plan](../../docs/plans/wc24.md).
Mail to other Wiis and Message Board posts are in [mboard](../mboard/README.md).

## Quick start

```c
#include "wc24.h"

wc24_status st;
char text[40];

wc24_read_status(&st);
printf("WiiConnect24: %s\n", wc24_describe(&st, text, sizeof(text)));
```

Copy `wc24.c` and `wc24.h` into your project, or build `libwc24.a` with
`make -C sdk/wc24`.

## API

| Call | What it does |
| --- | --- |
| `wc24_read_status(&st)` | Reads `/shared2/wc24/nwc24msg.cfg` (its backup when that is damaged) and the Wii Menu's settings. Returns `st.result` |
| `wc24_describe(&st, out, size)` | One line for a menu |
| `wc24_config_service(&st.config)` | `WC24_SERVICE_NONE`, `_NINTENDO`, `_WIILINK` or `_OTHER`, from the mail domain |
| `wc24_config_parse(file, &config)` | The file's 0x400 bytes, checked; plain C, also on a PC with `-DWC24_NO_OGC` |
| `wc24_strerror(code)` | A result, or one of IOS's WiiConnect24 codes, in words |

| Line | Means |
| --- | --- |
| `WiiLink` | patched for WiiLink's mail and registered |
| `WiiLink, not registered` | patched, but the account is not finished |
| `Nintendo's (offline)` | a registered account on the servers that closed in 2013 |
| `Other: example.org` | someone's own server |
| `Not set up` | no account, or no settings file |
| `Damaged settings` | neither the file nor its backup passes the check |

## Things to know

- **It says where mail goes.** WiiLink's channels (Forecast, News...) are patched
  channels with addresses of their own; a Wii can have those without its mail
  patch, and this then says `Nintendo's (offline)` or `Not set up`.
- **Secrets.** The file holds the account's password and `mlchkid`. The library
  never hands them on, and clears its buffer. The Wii number is in `st.config`;
  it is the owner's address, so do not log or show it unasked.
- `st.enabled` and `st.standby` are the Wii Menu's WiiConnect24 and standby
  connection settings: 1, 0, or -1 when unknown. Both were right on a Wii with
  the two switched on; switched off is not yet checked.
