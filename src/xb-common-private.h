/*
 * Copyright 2020 Richard Hughes <richard@hughsie.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#pragma once

#include "xb-compile.h"

#if !GLIB_CHECK_VERSION(2, 76, 0)
static inline gboolean
g_set_str(gchar **str_pointer, const gchar *new_str)
{
	gchar *copy;
	if (*str_pointer == new_str || g_strcmp0(*str_pointer, new_str) == 0)
		return FALSE;
	copy = g_strdup(new_str);
	g_free(*str_pointer);
	*str_pointer = copy;
	return TRUE;
}
#endif

gchar *
xb_content_type_guess(const gchar *filename, const guchar *buf, gsize bufsz);
gboolean
xb_file_set_contents(GFile *file,
		     const guint8 *buf,
		     gsize bufsz,
		     GCancellable *cancellable,
		     GError **error) G_GNUC_NON_NULL(1);
gchar **
xb_strsplit(const gchar *str, gsize sz, const gchar *delimiter, gint max_tokens) G_GNUC_NON_NULL(1);
gchar *
xb_locale_ensure_posix(const gchar *locale);
GByteArray *
xb_byte_array_sized_new(gsize sz);
