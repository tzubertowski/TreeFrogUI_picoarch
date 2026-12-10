#ifndef ATOMIC_FILE_H
#define ATOMIC_FILE_H

/* Replace a file's contents without ever exposing a half-written file.
 *
 * The data goes to "<path>.tmp" in the same directory, is fsync'd, and only
 * then renamed over <path>. If anything fails (or the process is killed, or
 * power is lost) before the rename, <path> still holds its previous contents
 * byte for byte. A stale "<path>.tmp" left behind by an interrupted save is
 * truncated and reused by the next call.
 *
 * Header-only on purpose: the host test includes this exact file. The AF_*
 * macros are the test seam; production code leaves them at the libc defaults.
 *
 * Returns 0 on success, -1 on failure with errno set. */

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>

#ifndef AF_OPEN
#define AF_OPEN open
#endif
#ifndef AF_WRITE
#define AF_WRITE write
#endif
#ifndef AF_FSYNC
#define AF_FSYNC fsync
#endif
#ifndef AF_CLOSE
#define AF_CLOSE close
#endif
#ifndef AF_RENAME
#define AF_RENAME rename
#endif
#ifndef AF_UNLINK
#define AF_UNLINK unlink
#endif

#define ATOMIC_FILE_TMP_SUFFIX ".tmp"
#define ATOMIC_FILE_PATH_MAX 4096

static inline int atomic_write_file(const char *path, const void *data, size_t len)
{
	char tmp[ATOMIC_FILE_PATH_MAX];
	const unsigned char *p = (const unsigned char *)data;
	size_t left = len;
	int err = 0;
	int fd;

	if (snprintf(tmp, sizeof(tmp), "%s%s", path, ATOMIC_FILE_TMP_SUFFIX) >= (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	fd = AF_OPEN(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0)
		return -1;

	while (left) {
		ssize_t n = AF_WRITE(fd, p, left);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		if (n == 0) {   /* no progress: report it instead of spinning */
			err = EIO;
			break;
		}
		p += n;
		left -= (size_t)n;
	}

	if (!err && AF_FSYNC(fd) != 0)
		err = errno;
	if (AF_CLOSE(fd) != 0 && !err)
		err = errno;
	if (!err && AF_RENAME(tmp, path) != 0)
		err = errno;

	if (err) {
		AF_UNLINK(tmp);
		errno = err;
		return -1;
	}
	return 0;
}

#endif /* ATOMIC_FILE_H */
