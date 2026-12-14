/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "config.h"

#include "xb-ostree-private.h"

#ifdef __linux__

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define OUTSIZE	      128
#define METADATA_MAX  65536
#define BOOT_METADATA "/run/ostree-booted"
#define CMDLINE	      "/proc/cmdline"

static gboolean
hex64(const char *s)
{
	if (strlen(s) < 64)
		return FALSE;

	for (unsigned i = 0; i < 64; i++) {
		if (!g_ascii_isdigit(s[i]) && !(s[i] >= 'a' && s[i] <= 'f'))
			return FALSE;
	}

	return TRUE;
}

static gboolean
decimal(const char *s)
{
	if (!*s)
		return FALSE;

	for (; *s; s++)
		if (!g_ascii_isdigit(*s))
			return FALSE;

	return TRUE;
}

static gboolean
valid_deployment(const char *s)
{
	return strlen(s) > 65 && strlen(s) < OUTSIZE && hex64(s) && s[64] == '.' && decimal(s + 65);
}

static gboolean
valid_bootlink(const char *s)
{
	g_auto(GStrv) p = g_strsplit(s, "/", -1);

	return g_strv_length(p) == 6 && p[0][0] == '\0' && g_str_equal(p[1], "ostree") &&
	       (g_str_equal(p[2], "boot.0") || g_str_equal(p[2], "boot.1")) && p[3][0] != '\0' &&
	       !g_str_equal(p[3], ".") && !g_str_equal(p[3], "..") && strlen(p[4]) == 64 &&
	       hex64(p[4]) && decimal(p[5]);
}

static gchar *
parse_cmdline(const gchar *cmdline)
{
	g_auto(GStrv) tokens = g_strsplit_set(cmdline, " \t\r\n", -1);

	const gchar *found = NULL;

	for (guint i = 0; tokens[i]; i++) {
		if (!g_str_has_prefix(tokens[i], "ostree="))
			continue;

		if (found)
			return NULL;

		found = tokens[i] + strlen("ostree=");
	}

	if (!found || !valid_bootlink(found))
		return NULL;

	return g_strconcat("/sysroot", found, NULL);
}

static gboolean
decode_metadata(GBytes *bytes, guint64 *device, guint64 *inode)
{
	GVariant *v =
	    g_variant_ref_sink(g_variant_new_from_bytes(G_VARIANT_TYPE_VARDICT, bytes, FALSE));

	gboolean ok = g_variant_is_normal_form(v) &&
		      g_variant_lookup(v, "backing-root-device-inode", "(tt)", device, inode);

	g_variant_unref(v);

	return ok && *inode != 0;
}

static gboolean
metadata_stat_valid(const struct stat *st)
{
	return S_ISREG(st->st_mode) && st->st_uid == 0 && (st->st_mode & 0022) == 0 &&
	       st->st_size > 0 && st->st_size <= METADATA_MAX;
}

static gboolean
read_metadata(guint64 *device, guint64 *inode)
{
	struct stat st;
	g_autofree guint8 *data = NULL;
	g_autoptr(GBytes) bytes = NULL;
	gsize len = 0;
	gboolean ok = FALSE;
	int fd;

	/* Validate the opened object, not just the earlier pathname. */
	fd = open(BOOT_METADATA, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return FALSE;

	if (fstat(fd, &st) != 0 || !metadata_stat_valid(&st))
		goto out;

	/* Read at most the limit plus one byte to detect oversized input. */
	data = g_malloc(METADATA_MAX + 1);
	while (len < METADATA_MAX + 1) {
		ssize_t nr = read(fd, data + len, METADATA_MAX + 1 - len);

		if (nr < 0) {
			if (errno == EINTR)
				continue;
			goto out;
		}
		if (nr == 0)
			break;
		len += (gsize)nr;
	}

	if (len == 0 || len > METADATA_MAX)
		goto out;

	bytes = g_bytes_new_take(g_steal_pointer(&data), len);
	ok = decode_metadata(bytes, device, inode);

out:
	close(fd);
	return ok;
}

static gchar *
resolve_deployment(void)
{
	g_autofree gchar *cmdline = NULL;
	g_autofree gchar *link = NULL;
	char *resolved = NULL;
	gchar *target = NULL;
	g_auto(GStrv) p = NULL;

	if (!g_file_get_contents(CMDLINE, &cmdline, NULL, NULL))
		return NULL;

	link = parse_cmdline(cmdline);

	if (!link)
		return NULL;

	resolved = realpath(link, NULL);

	if (!resolved)
		return NULL;

	target = g_strdup(resolved);
	free(resolved);

	p = g_strsplit(target, "/", -1);

	if (g_strv_length(p) != 7 || p[0][0] != '\0' || !g_str_equal(p[1], "sysroot") ||
	    !g_str_equal(p[2], "ostree") || !g_str_equal(p[3], "deploy") || p[4][0] == '\0' ||
	    !g_str_equal(p[5], "deploy") || !valid_deployment(p[6])) {
		g_free(target);
		return NULL;
	}

	return target;
}

static gboolean
lookup_deployment_identity(char *out)
{
	guint64 dev = 0, ino = 0;
	struct stat st;
	g_autofree gchar *name = NULL;

	g_autofree gchar *target = resolve_deployment();

	if (!target || !read_metadata(&dev, &ino))
		return FALSE;

	if (stat(target, &st) != 0 || !S_ISDIR(st.st_mode))
		return FALSE;

	if ((guint64)st.st_dev != dev || (guint64)st.st_ino != ino)
		return FALSE;

	name = g_path_get_basename(target);

	g_strlcpy(out, name, OUTSIZE);

	return TRUE;
}

#endif /* __linux__ */

/*
 * Returns a deployment-specific GUID component.
 *
 * On Linux without an OSTree marker, returns NULL.
 * If a marker exists but identity cannot be verified,
 * return a unique per-builder fallback.
 */
gchar *
xb_ostree_get_deployment_guid(void)
{
#ifdef __linux__
	struct stat st;
	char identity[OUTSIZE] = {0};
	g_autofree gchar *nonce = NULL;

	if (lstat(BOOT_METADATA, &st) != 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return NULL;
	} else if (metadata_stat_valid(&st) && lookup_deployment_identity(identity)) {
		return g_strconcat("ostree:", identity, NULL);
	}

	nonce = g_uuid_string_random();

	return g_strconcat("ostree:unverified:", nonce, NULL);
#else
	return NULL;
#endif
}
