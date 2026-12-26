#ifndef _ZIPAPP_H_
#define _ZIPAPP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// An app sent as a ZIP: checked, then installed under the apps folder. No
// UI and no libogc, so tests/host/test_zipapp.py runs it on a PC.

// Whether the ZIP is one app: everything in one folder, with exactly one of
// boot.elf, boot.dol and theme.zip at its top. dirname (at least 256 bytes)
// gets the folder, bytes the unpacked size.
bool zipapp_check(const uint8_t *data, size_t data_len, char *dirname, uint32_t *bytes);

typedef void (*zipapp_progress)(void *arg, uint32_t bytes);

// Unpacks a ZIP that zipapp_check accepted into apps_dir. Every file is first
// written beside its place as NAME.part and checked; only when all are good do
// they replace what was there, so a ZIP that fails leaves the installed app as
// it was. room is the free space in bytes (UINT64_MAX: unknown), cluster the
// allocation unit. 0, or -errno: -EBADMSG for a damaged ZIP, -ENOSPC, ...
int zipapp_install(const uint8_t *data, size_t data_len, const char *apps_dir,
				   uint64_t room, uint32_t cluster, zipapp_progress progress, void *arg);

// Finishes an install that a power cut or a card error stopped as it replaced
// files. Call it when the card is mounted, before the apps are read. 1: it
// finished one; 0: there was none; -EBADMSG: finished, but a file was damaged
// on the card; another -errno: it stays for the next try.
int zipapp_recover(const char *apps_dir);

#endif
