/* libc shim for the doomgeneric engine (bare-metal). */
#ifndef SHIM_ERRNO_H
#define SHIM_ERRNO_H

#ifdef HOST
#include_next <errno.h>
#else

extern int errno;

#define EISDIR   21
#define ENOENT   2
#define EEXIST   17
#define EINVAL   22
#define ENOMEM   12
#define EIO      5
#define EAGAIN   11
#define EBADF    9
#define ENOSPC   28
#define EINTR    4
#define EACCES   13
#define ENODEV   19
#define EPIPE    32
#define ECONNRESET 104
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define ETIMEDOUT 110
#define EWOULDBLOCK EAGAIN

#endif
#endif
