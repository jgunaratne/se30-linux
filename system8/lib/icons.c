/* SPDX-License-Identifier: GPL-2.0 */
/* Icons by name. Apart from the rest so that only programs which look
 * icons up at run time carry all of them. */
#include <string.h>

#include "s8/gfx.h"
#include "assets.h"

const S8Icon *s8_icon_named(const char *name)
{
	const S8NamedIcon *entry;

	for (entry = s8_icons; entry->name; entry++)
		if (!strcmp(entry->name, name))
			return entry->icon;
	return 0;
}
