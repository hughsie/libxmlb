/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define D1                                                                                         \
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"                                                         \
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

#define D2                                                                                         \
	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"                                                        \
	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"

#define BC                                                                                         \
	"ccccccccccccccccccccccccccccccc"                                                          \
	"ccccccccccccccccccccccccccccccccc"

#define LINK "/sysroot/ostree/boot.1/fedora-coreos/" BC "/0"

#define TARGET1 "/sysroot/ostree/deploy/fedora-coreos/deploy/" D1 ".0"

#define TARGET2 "/sysroot/ostree/deploy/fedora-coreos/deploy/" D2 ".0"

#define VALID_CMDLINE "rw ostree=/ostree/boot.1/fedora-coreos/" BC "/0 quiet"

#define FALLBACK "ostree:unverified:"

static struct {
	int marker_errno;
	int target_errno;
	mode_t marker_mode;
	mode_t target_mode;
	uid_t marker_uid;
	off_t marker_size;
	guint64 device;
	guint64 inode;
	gboolean read_failure;
	int open_errno;
	int fstat_errno;
	mode_t fd_mode;
	uid_t fd_uid;
	off_t fd_size;
	gboolean fd_open;
	gboolean interrupt_once;
	gboolean interrupted;
	gsize chunk_size;
	gsize offset;
	gsize max_requested;
	const gchar *cmdline;
	const gchar *target;
	GBytes *metadata;
} fixture;

static void
set_metadata(const gchar *key, GVariant *value)
{
	GVariantBuilder builder;
	GVariant *v;

	g_clear_pointer(&fixture.metadata, g_bytes_unref);

	g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&builder, "{sv}", key, value);

	v = g_variant_ref_sink(g_variant_builder_end(&builder));

	fixture.metadata = g_variant_get_data_as_bytes(v);

	g_variant_unref(v);
}

static void
set_pair(guint64 device, guint64 inode)
{
	set_metadata("backing-root-device-inode", g_variant_new("(tt)", device, inode));
}

static void
reset_fixture(void)
{
	fixture.marker_errno = 0;
	fixture.target_errno = 0;
	fixture.marker_mode = S_IFREG | 0644;
	fixture.target_mode = S_IFDIR | 0755;
	fixture.marker_uid = 0;
	fixture.marker_size = 194;
	fixture.device = 42;
	fixture.inode = 12345;
	fixture.read_failure = FALSE;
	fixture.open_errno = 0;
	fixture.fstat_errno = 0;
	fixture.fd_mode = S_IFREG | 0644;
	fixture.fd_uid = 0;
	fixture.fd_size = 194;
	g_assert_false(fixture.fd_open);
	fixture.interrupt_once = FALSE;
	fixture.interrupted = FALSE;
	fixture.chunk_size = 0;
	fixture.offset = 0;
	fixture.max_requested = 0;
	fixture.cmdline = VALID_CMDLINE;
	fixture.target = TARGET1;

	set_pair(fixture.device, fixture.inode);
}

static int
fixture_lstat(const char *path, struct stat *st)
{
	g_assert_cmpstr(path, ==, "/run/ostree-booted");

	if (fixture.marker_errno) {
		errno = fixture.marker_errno;
		return -1;
	}

	memset(st, 0, sizeof(*st));

	st->st_mode = fixture.marker_mode;
	st->st_uid = fixture.marker_uid;
	st->st_size = fixture.marker_size;

	return 0;
}

static int
fixture_stat(const char *path, struct stat *st)
{
	g_assert_cmpstr(path, ==, fixture.target);

	if (fixture.target_errno) {
		errno = fixture.target_errno;
		return -1;
	}

	memset(st, 0, sizeof(*st));

	st->st_mode = fixture.target_mode;
	st->st_dev = fixture.device;
	st->st_ino = fixture.inode;

	return 0;
}

static char *
fixture_realpath(const char *path, char *resolved)
{
	g_assert_null(resolved);

	if (g_strcmp0(path, LINK) != 0 || fixture.target == NULL) {
		errno = ENOENT;
		return NULL;
	}

	return strdup(fixture.target);
}

static gboolean
fixture_read(const gchar *path, gchar **contents, gsize *length, GError **error)
{
	(void)error;
	g_assert_cmpstr(path, ==, "/proc/cmdline");
	*contents = g_strdup(fixture.cmdline);
	if (length != NULL)
		*length = strlen(*contents);
	return TRUE;
}

#define FIXTURE_FD 42

static int
fixture_open(const char *path, int flags)
{
	g_assert_cmpstr(path, ==, "/run/ostree-booted");
	g_assert_cmpint(flags, ==, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	g_assert_false(fixture.fd_open);
	if (fixture.open_errno != 0) {
		errno = fixture.open_errno;
		return -1;
	}
	fixture.fd_open = TRUE;
	fixture.offset = 0;
	fixture.interrupted = FALSE;
	return FIXTURE_FD;
}

static int
fixture_fstat(int fd, struct stat *st)
{
	g_assert_cmpint(fd, ==, FIXTURE_FD);
	g_assert_true(fixture.fd_open);
	if (fixture.fstat_errno != 0) {
		errno = fixture.fstat_errno;
		return -1;
	}
	memset(st, 0, sizeof(*st));
	st->st_mode = fixture.fd_mode;
	st->st_uid = fixture.fd_uid;
	st->st_size = fixture.fd_size;
	return 0;
}

static ssize_t
fixture_fd_read(int fd, void *buf, size_t count)
{
	gsize len = 0;
	gsize n;
	const guint8 *data;

	g_assert_cmpint(fd, ==, FIXTURE_FD);
	g_assert_true(fixture.fd_open);
	g_assert_cmpuint(fixture.offset + count, <=, 65537);
	fixture.max_requested = MAX(fixture.max_requested, count);
	if (fixture.read_failure) {
		errno = EIO;
		return -1;
	}
	if (fixture.interrupt_once && !fixture.interrupted) {
		fixture.interrupted = TRUE;
		errno = EINTR;
		return -1;
	}
	data = g_bytes_get_data(fixture.metadata, &len);
	g_assert_cmpuint(fixture.offset, <=, len);
	n = MIN(count, len - fixture.offset);
	if (fixture.chunk_size != 0)
		n = MIN(n, fixture.chunk_size);
	if (n > 0)
		memcpy(buf, data + fixture.offset, n);
	fixture.offset += n;
	return (ssize_t)n;
}

static int
fixture_close(int fd)
{
	g_assert_cmpint(fd, ==, FIXTURE_FD);
	g_assert_true(fixture.fd_open);
	fixture.fd_open = FALSE;
	return 0;
}

/* Compile the production helper with mocked filesystem operations. */
#define lstat(...)		 fixture_lstat(__VA_ARGS__)
#define stat(...)		 fixture_stat(__VA_ARGS__)
#define realpath(...)		 fixture_realpath(__VA_ARGS__)
#define g_file_get_contents(...) fixture_read(__VA_ARGS__)
#define open(...)		 fixture_open(__VA_ARGS__)
#define fstat(...)		 fixture_fstat(__VA_ARGS__)
#define read(...)		 fixture_fd_read(__VA_ARGS__)
#define close(...)		 fixture_close(__VA_ARGS__)

#include "xb-ostree.c"

#undef lstat
#undef stat
#undef realpath
#undef g_file_get_contents
#undef open
#undef fstat
#undef read
#undef close

static void
expect(const gchar *name, const gchar *expected)
{
	g_autofree gchar *a = xb_ostree_get_deployment_guid();
	g_autofree gchar *b = NULL;

	g_assert_false(fixture.fd_open);
	b = xb_ostree_get_deployment_guid();
	g_assert_false(fixture.fd_open);

	if (expected == NULL) {
		g_assert_null(a);
		g_assert_null(b);
	} else if (g_str_equal(expected, FALLBACK)) {
		g_assert_nonnull(a);
		g_assert_nonnull(b);

		g_assert_true(g_str_has_prefix(a, FALLBACK));
		g_assert_true(g_str_has_prefix(b, FALLBACK));

		g_assert_true(g_uuid_string_is_valid(a + strlen(FALLBACK)));

		g_assert_true(g_uuid_string_is_valid(b + strlen(FALLBACK)));

		g_assert_cmpstr(a, !=, b);
	} else {
		g_assert_cmpstr(a, ==, expected);
		g_assert_cmpstr(b, ==, expected);
	}

	g_print("%s: PASS\n", name);
}

int
main(void)
{
	reset_fixture();
	fixture.marker_errno = ENOENT;
	expect("T01_NON_OSTREE", NULL);

	reset_fixture();
	expect("T02_VALID_D1", "ostree:" D1 ".0");

	fixture.target = TARGET2;
	fixture.inode = 12346;
	set_pair(fixture.device, fixture.inode);

	expect("T03_DEPLOYMENT_D2", "ostree:" D2 ".0");

	reset_fixture();
	expect("T04_ROLLBACK_D1", "ostree:" D1 ".0");

	fixture.target = TARGET2;
	fixture.inode = 12346;
	expect("T05_RETARGETED_BOOTLINK", FALLBACK);

	reset_fixture();
	set_metadata("unrelated", g_variant_new_boolean(TRUE));
	expect("T06_MISSING_KEY", FALLBACK);

	reset_fixture();
	set_metadata("backing-root-device-inode", g_variant_new_string("invalid"));
	expect("T07_WRONG_VARIANT_TYPE", FALLBACK);

	reset_fixture();
	g_clear_pointer(&fixture.metadata, g_bytes_unref);
	fixture.metadata = g_bytes_new_static("\xff", 1);
	expect("T08_MALFORMED_VARIANT", FALLBACK);

	reset_fixture();
	fixture.cmdline = VALID_CMDLINE " " VALID_CMDLINE;
	expect("T09_DUPLICATE_BOOTLINK", FALLBACK);

	reset_fixture();
	fixture.cmdline = "rw quiet";
	expect("T10_MISSING_BOOTLINK", FALLBACK);

	reset_fixture();
	fixture.cmdline = "ostree=/etc/passwd";
	expect("T11_INVALID_BOOTLINK", FALLBACK);

	reset_fixture();
	fixture.target = "/tmp/untrusted";
	expect("T12_INVALID_TARGET_PATH", FALLBACK);

	reset_fixture();
	fixture.target = NULL;
	expect("T13_MISSING_TARGET", FALLBACK);

	reset_fixture();
	fixture.target_mode = S_IFREG | 0644;
	expect("T14_TARGET_NOT_DIRECTORY", FALLBACK);

	reset_fixture();
	fixture.marker_errno = EACCES;
	expect("T15_MARKER_ACCESS_DENIED", FALLBACK);

	reset_fixture();
	fixture.marker_uid = 1000;
	expect("T16_UNTRUSTED_OWNER", FALLBACK);

	reset_fixture();
	fixture.marker_mode = S_IFREG | 0666;
	expect("T17_WRITABLE_MARKER", FALLBACK);

	reset_fixture();
	fixture.marker_mode = S_IFLNK | 0777;
	expect("T18_SYMLINK_MARKER", FALLBACK);

	reset_fixture();
	fixture.marker_size = 0;
	expect("T19_EMPTY_MARKER", FALLBACK);

	reset_fixture();
	fixture.marker_size = 65537;
	expect("T20_OVERSIZED_MARKER", FALLBACK);

	reset_fixture();
	fixture.read_failure = TRUE;
	expect("T21_METADATA_READ_FAILURE", FALLBACK);

	reset_fixture();
	fixture.marker_errno = ENOTDIR;
	expect("T22_MARKER_PARENT_NOT_DIRECTORY", NULL);

	reset_fixture();
	fixture.open_errno = ELOOP;
	expect("T23_OPEN_SYMLINK_RACE", FALLBACK);

	reset_fixture();
	fixture.open_errno = ENOENT;
	expect("T24_MARKER_DISAPPEARED", FALLBACK);

	reset_fixture();
	fixture.fstat_errno = EIO;
	expect("T25_FSTAT_FAILURE", FALLBACK);

	reset_fixture();
	fixture.fd_mode = S_IFIFO | 0644;
	expect("T26_FD_NOT_REGULAR", FALLBACK);

	reset_fixture();
	fixture.fd_uid = 1000;
	expect("T27_FD_UNTRUSTED_OWNER", FALLBACK);

	reset_fixture();
	fixture.fd_mode = S_IFREG | 0666;
	expect("T28_FD_WRITABLE", FALLBACK);

	reset_fixture();
	fixture.fd_size = 65537;
	expect("T29_FD_OVERSIZED", FALLBACK);

	reset_fixture();
	fixture.chunk_size = 3;
	expect("T30_SHORT_READ", "ostree:" D1 ".0");

	reset_fixture();
	fixture.interrupt_once = TRUE;
	expect("T31_INTERRUPTED_READ", "ostree:" D1 ".0");
	g_assert_true(fixture.interrupted);

	reset_fixture();
	g_clear_pointer(&fixture.metadata, g_bytes_unref);
	fixture.metadata = g_bytes_new_take(g_malloc0(65538), 65538);
	expect("T32_ACTUAL_OVERSIZED", FALLBACK);
	g_assert_cmpuint(fixture.offset, ==, 65537);

	reset_fixture();
	g_clear_pointer(&fixture.metadata, g_bytes_unref);
	fixture.metadata = g_bytes_new_static("", 0);
	expect("T33_ACTUAL_EMPTY", FALLBACK);

	reset_fixture();
	fixture.fd_size = 0;
	expect("T34_FD_EMPTY", FALLBACK);

	reset_fixture();
	set_pair(fixture.device + 1, fixture.inode);
	expect("T35_DEVICE_MISMATCH", FALLBACK);

	reset_fixture();
	set_pair(fixture.device, 0);
	expect("T36_ZERO_INODE", FALLBACK);

	g_clear_pointer(&fixture.metadata, g_bytes_unref);

	puts("TARGETED_SELFTEST=PASS");

	return EXIT_SUCCESS;
}
