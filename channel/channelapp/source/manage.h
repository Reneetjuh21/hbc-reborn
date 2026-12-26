#ifndef _MANAGE_H_
#define _MANAGE_H_

#include <gctypes.h>

#include "view.h"

s32 dir_exists(char *dirname);

bool manage_is_zip(const u8 *data);
bool manage_check_zip_theme(u8 *data, u32 data_len);

// Installs the ZIP in data (zipapp.h), or with none deletes the app dirname.
// 0, or negative; an install says why with -errno.
// The same for a ZIP from the shop, whose app is dirname (zipapp_shop_install).
s32 manage_run_shop(view *sub_view, const char *dirname,
				u8 *data, u32 data_len, u32 bytes);
s32 manage_run(view *sub_view, const char *dirname,
				u8 *data, u32 data_len, u32 bytes);

#endif

