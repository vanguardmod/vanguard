/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_banlist_io.c — worker thread, minimal HTTP/1.1 client and file
 * helpers of the global ban list. Design and the reasons for a thread,
 * for plain HTTP and for not following redirects: wg_banlist_io.h.
 *
 * Layout:
 *   1. platform layer: threads + mutex, sockets (POSIX / Win32)
 *   2. HTTP: URL split, connect with timeout, request, response parse
 *   3. file helpers (shared by the worker and the game thread)
 *   4. the worker: fetch -> verify -> serial check -> save, and the
 *      thread start / poll / join
 *
 * Windows: the Winsock functions are resolved from ws2_32.dll at run
 * time (LoadLibrary/GetProcAddress) instead of being linked. Reason:
 * the released Windows modules import only KERNEL32.dll and msvcrt.dll
 * (NOTICE documents that), and the bridge already resolves advapi32
 * the same way (wg_bridge_io.c). A missing function then disables only
 * the ban-list download (logged), never the loading of the module.
 * ws2_32.dll is always present and already loaded by the engine.
 *
 * Nothing here logs or touches game state: results go into the job
 * struct, the game thread prints them (wg_banlist_game.c).
 */

#if !defined(_WIN32) && defined(__linux__) && !defined(_GNU_SOURCE)
/* getaddrinfo, MSG_NOSIGNAL and pthread_sigmask are hidden by glibc in
 * strict ISO modes; qagame and the tests may compile with -std=c90. */
#define _GNU_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#endif

#include "wg_banlist_io.h"
#include "wg_bridge_io.h"   /* WGB_IO_MakeDir, WGB_IO_ReplaceFile (atomic) */

/* Raw response cap: the 4 MiB body plus headers and the overhead of
 * chunked encoding (a few bytes per chunk). Anything bigger is refused
 * while reading, so a hostile server cannot make us buffer more. */
#define BLIO_RAW_MAX    (WG_BL_MAX_BYTES + 65536UL)
#define BLIO_HEADER_MAX 16384UL
#define BLIO_SLICE_MS   200

/* ================================================================== */
/* 1. Platform layer                                                   */
/* ================================================================== */

/* Bounded copy that always terminates. */
static void blio_Copy(char *dst, size_t size, const char *src)
{
	size_t n;

	if (!size)
	{
		return;
	}
	n = src ? strlen(src) : 0;
	if (n >= size)
	{
		n = size - 1;
	}
	if (n)
	{
		memcpy(dst, src, n);
	}
	dst[n] = '\0';
}

static void blio_Cat(char *dst, size_t size, const char *src)
{
	size_t n = strlen(dst);

	if (n < size)
	{
		blio_Copy(dst + n, size - n, src);
	}
}

static void blio_CatInt(char *dst, size_t size, long v)
{
	char tmp[24];
	int  i = 0, neg = v < 0;
	char out[26];
	int  o = 0;

	if (neg)
	{
		v = -v;
	}
	do
	{
		tmp[i++] = (char)('0' + (int)(v % 10));
		v       /= 10;
	}
	while (v && i < 22);
	if (neg)
	{
		out[o++] = '-';
	}
	while (i > 0)
	{
		out[o++] = tmp[--i];
	}
	out[o] = '\0';
	blio_Cat(dst, size, out);
}

struct wg_blio_sync_s
{
#ifdef _WIN32
	HANDLE           thread;
	CRITICAL_SECTION lock;
#else
	pthread_t        thread;
	pthread_mutex_t  lock;
#endif
	int              started;
	int              done;    /* set by the worker as its last action  */
	int              abort;   /* set by WG_BlIo_Join                   */
};

static void blio_Lock(wg_blio_sync_t *s)
{
#ifdef _WIN32
	EnterCriticalSection(&s->lock);
#else
	pthread_mutex_lock(&s->lock);
#endif
}

static void blio_Unlock(wg_blio_sync_t *s)
{
#ifdef _WIN32
	LeaveCriticalSection(&s->lock);
#else
	pthread_mutex_unlock(&s->lock);
#endif
}

/* 1 when the game thread asked the worker to stop. */
static int blio_Aborted(wg_blio_job_t *job)
{
	int a;

	blio_Lock(job->sync);
	a = job->sync->abort;
	blio_Unlock(job->sync);
	return a;
}

#ifdef _WIN32
/* ---- Winsock, resolved at run time (see the file comment) ---------- */
typedef int (WSAAPI *blio_WSAStartup_t)(WORD, LPWSADATA);
typedef int (WSAAPI *blio_WSACleanup_t)(void);
typedef int (WSAAPI *blio_WSAGetLastError_t)(void);
typedef SOCKET (WSAAPI *blio_socket_t)(int, int, int);
typedef int (WSAAPI *blio_closesocket_t)(SOCKET);
typedef int (WSAAPI *blio_ioctlsocket_t)(SOCKET, long, u_long *);
typedef int (WSAAPI *blio_connect_t)(SOCKET, const struct sockaddr *, int);
typedef int (WSAAPI *blio_send_t)(SOCKET, const char *, int, int);
typedef int (WSAAPI *blio_recv_t)(SOCKET, char *, int, int);
typedef int (WSAAPI *blio_select_t)(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
typedef int (WSAAPI *blio_getsockopt_t)(SOCKET, int, int, char *, int *);
typedef int (WSAAPI *blio_getaddrinfo_t)(const char *, const char *, const struct addrinfo *,
                                         struct addrinfo **);
typedef void (WSAAPI *blio_freeaddrinfo_t)(struct addrinfo *);

/* GetProcAddress returns a generic FARPROC; the detour through
 * void(*)(void) tells GCC the conversion is intended. */
#define BLIO_PROC(type, mod, name) ((type)(void (*)(void))GetProcAddress((mod), (name)))

typedef SOCKET blio_sock_t;
#define BLIO_BADSOCK INVALID_SOCKET

/* One table per job (lives on the worker's stack). */
typedef struct
{
	HMODULE                dll;
	int                    wsa;
	blio_WSAStartup_t      WSAStartup_;
	blio_WSACleanup_t      WSACleanup_;
	blio_WSAGetLastError_t WSAGetLastError_;
	blio_socket_t          socket_;
	blio_closesocket_t     closesocket_;
	blio_ioctlsocket_t     ioctlsocket_;
	blio_connect_t         connect_;
	blio_send_t            send_;
	blio_recv_t            recv_;
	blio_select_t          select_;
	blio_getsockopt_t      getsockopt_;
	blio_getaddrinfo_t     getaddrinfo_;
	blio_freeaddrinfo_t    freeaddrinfo_;
} blio_net_t;

static int blio_NetInit(blio_net_t *n, char *err, size_t errSize)
{
	WSADATA wd;

	memset(n, 0, sizeof(*n));
	n->dll = LoadLibraryA("ws2_32.dll");
	if (!n->dll)
	{
		blio_Copy(err, errSize, "ws2_32.dll not available");
		return -1;
	}
	n->WSAStartup_      = BLIO_PROC(blio_WSAStartup_t, n->dll, "WSAStartup");
	n->WSACleanup_      = BLIO_PROC(blio_WSACleanup_t, n->dll, "WSACleanup");
	n->WSAGetLastError_ = BLIO_PROC(blio_WSAGetLastError_t, n->dll, "WSAGetLastError");
	n->socket_          = BLIO_PROC(blio_socket_t, n->dll, "socket");
	n->closesocket_     = BLIO_PROC(blio_closesocket_t, n->dll, "closesocket");
	n->ioctlsocket_     = BLIO_PROC(blio_ioctlsocket_t, n->dll, "ioctlsocket");
	n->connect_         = BLIO_PROC(blio_connect_t, n->dll, "connect");
	n->send_            = BLIO_PROC(blio_send_t, n->dll, "send");
	n->recv_            = BLIO_PROC(blio_recv_t, n->dll, "recv");
	n->select_          = BLIO_PROC(blio_select_t, n->dll, "select");
	n->getsockopt_      = BLIO_PROC(blio_getsockopt_t, n->dll, "getsockopt");
	n->getaddrinfo_     = BLIO_PROC(blio_getaddrinfo_t, n->dll, "getaddrinfo");
	n->freeaddrinfo_    = BLIO_PROC(blio_freeaddrinfo_t, n->dll, "freeaddrinfo");
	if (!n->WSAStartup_ || !n->WSACleanup_ || !n->WSAGetLastError_ || !n->socket_
	    || !n->closesocket_ || !n->ioctlsocket_ || !n->connect_ || !n->send_ || !n->recv_
	    || !n->select_ || !n->getsockopt_ || !n->getaddrinfo_ || !n->freeaddrinfo_)
	{
		FreeLibrary(n->dll);
		n->dll = NULL;
		blio_Copy(err, errSize, "ws2_32.dll lacks a needed function");
		return -1;
	}
	/* Reference-counted by Winsock: the engine's own WSAStartup stays
	 * valid, ours is balanced by the WSACleanup in blio_NetDone. */
	if (n->WSAStartup_(MAKEWORD(2, 2), &wd) != 0)
	{
		FreeLibrary(n->dll);
		n->dll = NULL;
		blio_Copy(err, errSize, "WSAStartup failed");
		return -1;
	}
	n->wsa = 1;
	return 0;
}

static void blio_NetDone(blio_net_t *n)
{
	if (n->wsa)
	{
		n->WSACleanup_();
	}
	if (n->dll)
	{
		FreeLibrary(n->dll);
	}
	memset(n, 0, sizeof(*n));
}

static void blio_Close(blio_net_t *n, blio_sock_t s)
{
	if (s != BLIO_BADSOCK)
	{
		n->closesocket_(s);
	}
}

static int blio_SetNonBlocking(blio_net_t *n, blio_sock_t s)
{
	u_long one = 1;

	return n->ioctlsocket_(s, FIONBIO, &one) == 0 ? 0 : -1;
}

/* Is s in set? Written out because FD_ISSET calls __WSAFDIsSet, a
 * ws2_32 export that would have to be linked. */
static int blio_FdIsSet(blio_sock_t s, const fd_set *set)
{
	u_int i;

	for (i = 0; i < set->fd_count; i++)
	{
		if (set->fd_array[i] == s)
		{
			return 1;
		}
	}
	return 0;
}

/* Wait up to ms for s to become writable (forWrite) or readable.
 * Returns 1 ready, 0 not yet, -1 error. */
static int blio_Poll(blio_net_t *n, blio_sock_t s, int forWrite, int ms)
{
	fd_set         rs, ws, es;
	struct timeval tv;
	int            r;

	FD_ZERO(&rs);
	FD_ZERO(&ws);
	FD_ZERO(&es);
	if (forWrite)
	{
		FD_SET(s, &ws);
	}
	else
	{
		FD_SET(s, &rs);
	}
	/* Windows reports a failed non-blocking connect in the except set. */
	FD_SET(s, &es);
	tv.tv_sec  = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	r          = n->select_(0, &rs, &ws, &es, &tv);
	if (r < 0)
	{
		return -1;
	}
	if (r == 0)
	{
		return 0;
	}
	if (blio_FdIsSet(s, &es))
	{
		return -1;
	}
	return 1;
}

static int blio_ConnectPending(blio_net_t *n)
{
	int e = n->WSAGetLastError_();

	return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}

static int blio_WouldBlock(blio_net_t *n)
{
	return n->WSAGetLastError_() == WSAEWOULDBLOCK;
}

#define BLIO_SEND(n, s, b, l) ((n)->send_((s), (b), (int)(l), 0))
#define BLIO_RECV(n, s, b, l) ((n)->recv_((s), (b), (int)(l), 0))
#define BLIO_GETADDRINFO(n, h, p, hi, r) ((n)->getaddrinfo_((h), (p), (hi), (r)))
#define BLIO_FREEADDRINFO(n, r) ((n)->freeaddrinfo_(r))
#define BLIO_SOCKET(n, f, t, p) ((n)->socket_((f), (t), (p)))
#define BLIO_CONNECT(n, s, a, l) ((n)->connect_((s), (a), (int)(l)))
#define BLIO_GETSOCKOPT(n, s, l, o, v, len) ((n)->getsockopt_((s), (l), (o), (char *)(v), (len)))
typedef int blio_socklen_t;

#else /* POSIX */

typedef int blio_sock_t;
#define BLIO_BADSOCK (-1)

/* Nothing to set up on POSIX; the struct keeps one code path. */
typedef struct
{
	int unused;
} blio_net_t;

static int blio_NetInit(blio_net_t *n, char *err, size_t errSize)
{
	(void)err;
	(void)errSize;
	n->unused = 0;
	return 0;
}

static void blio_NetDone(blio_net_t *n)
{
	(void)n;
}

static void blio_Close(blio_net_t *n, blio_sock_t s)
{
	(void)n;
	if (s != BLIO_BADSOCK)
	{
		close(s);
	}
}

static int blio_SetNonBlocking(blio_net_t *n, blio_sock_t s)
{
	int fl = fcntl(s, F_GETFL, 0);

	(void)n;
#ifdef SO_NOSIGPIPE
	{
		/* macOS/BSD: no SIGPIPE when the peer closed (Linux uses
		 * MSG_NOSIGNAL per send instead). A SIGPIPE would kill the
		 * whole server. */
		int one = 1;

		setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	}
#endif
#ifdef FD_CLOEXEC
	/* Not inherited by anything the server might spawn. */
	fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
	return (fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0) ? 0 : -1;
}

/* poll(), not select(): select cannot watch a descriptor number above
 * FD_SETSIZE (1024), which a busy server process may well reach. */
static int blio_Poll(blio_net_t *n, blio_sock_t s, int forWrite, int ms)
{
	struct pollfd p;
	int           r;

	(void)n;
	p.fd      = s;
	p.events  = forWrite ? POLLOUT : POLLIN;
	p.revents = 0;
	r         = poll(&p, 1, ms);
	if (r < 0)
	{
		return errno == EINTR ? 0 : -1;
	}
	if (r == 0)
	{
		return 0;
	}
	/* POLLHUP with POLLIN still has data (or EOF) to read; an error
	 * condition alone is reported by the following call. */
	return 1;
}

static int blio_ConnectPending(blio_net_t *n)
{
	(void)n;
	return errno == EINPROGRESS || errno == EINTR;
}

static int blio_WouldBlock(blio_net_t *n)
{
	(void)n;
	return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

#ifdef MSG_NOSIGNAL
#define BLIO_SENDFLAGS MSG_NOSIGNAL
#else
#define BLIO_SENDFLAGS 0
#endif
#define BLIO_SEND(n, s, b, l) ((int)send((s), (b), (l), BLIO_SENDFLAGS))
#define BLIO_RECV(n, s, b, l) ((int)recv((s), (b), (l), 0))
#define BLIO_GETADDRINFO(n, h, p, hi, r) getaddrinfo((h), (p), (hi), (r))
#define BLIO_FREEADDRINFO(n, r) freeaddrinfo(r)
#define BLIO_SOCKET(n, f, t, p) socket((f), (t), (p))
#define BLIO_CONNECT(n, s, a, l) connect((s), (a), (l))
#define BLIO_GETSOCKOPT(n, s, l, o, v, len) getsockopt((s), (l), (o), (v), (len))
typedef socklen_t blio_socklen_t;

#endif /* _WIN32 */

/* Wait for s until the job's deadline, in BLIO_SLICE_MS slices so an
 * abort from the game thread (map change) is noticed quickly. Returns 1
 * ready, 0 timeout or abort (err set), -1 socket error (err set). */
static int blio_Wait(wg_blio_job_t *job, blio_net_t *n, blio_sock_t s, int forWrite,
                     time_t deadline)
{
	for (;;)
	{
		int r;

		if (blio_Aborted(job))
		{
			blio_Copy(job->err, sizeof(job->err), "aborted (map change or shutdown)");
			job->result = WG_BLIO_ABORTED;
			return 0;
		}
		if (time(NULL) >= deadline)
		{
			blio_Copy(job->err, sizeof(job->err), "timeout after 15 s");
			return 0;
		}
		r = blio_Poll(n, s, forWrite, BLIO_SLICE_MS);
		if (r != 0)
		{
			if (r < 0)
			{
				blio_Copy(job->err, sizeof(job->err), "socket error");
			}
			return r;
		}
	}
}

/* ================================================================== */
/* 2. HTTP                                                             */
/* ================================================================== */

/* ASCII case-insensitive prefix compare of n bytes (no locale). */
static int blio_IEq(const char *a, const char *b, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
	{
		char x = a[i], y = b[i];

		if (x >= 'A' && x <= 'Z')
		{
			x = (char)(x - 'A' + 'a');
		}
		if (y >= 'A' && y <= 'Z')
		{
			y = (char)(y - 'A' + 'a');
		}
		if (x != y)
		{
			return 0;
		}
	}
	return 1;
}

/* Split "http://host[:port][/path]" into its parts. Returns 0, or -1
 * with err set. IPv6 literals ("[::1]") are not supported: the default
 * points at a DNS name and getaddrinfo picks IPv4 or IPv6 by itself. */
static int blio_SplitUrl(const char *url, char *host, size_t hostSize, char *port,
                         size_t portSize, char *path, size_t pathSize, char *err, size_t errSize)
{
	const char *p, *h, *slash, *colon;
	size_t     hn;

	if (blio_IEq(url, "https://", 8))
	{
		blio_Copy(err, errSize,
		          "https is not supported (the list is signed; use the http:// URL)");
		return -1;
	}
	if (!blio_IEq(url, "http://", 7))
	{
		blio_Copy(err, errSize, "wg_banlist_url must start with http://");
		return -1;
	}
	h     = url + 7;
	slash = strchr(h, '/');
	if (!slash)
	{
		slash = h + strlen(h);
	}
	colon = NULL;
	for (p = h; p < slash; p++)
	{
		if (*p == ':')
		{
			colon = p;
		}
		/* No userinfo, no blanks, no control characters in the host:
		 * they would end up in the Host header. */
		if (*p == '@' || *p <= ' ' || *p > '~')
		{
			blio_Copy(err, errSize, "bad host in wg_banlist_url");
			return -1;
		}
	}
	hn = (size_t)((colon ? colon : slash) - h);
	if (hn == 0 || hn >= hostSize)
	{
		blio_Copy(err, errSize, "bad host in wg_banlist_url");
		return -1;
	}
	memcpy(host, h, hn);
	host[hn] = '\0';
	if (colon)
	{
		size_t pn = (size_t)(slash - colon - 1);

		if (pn == 0 || pn >= portSize || pn > 5)
		{
			blio_Copy(err, errSize, "bad port in wg_banlist_url");
			return -1;
		}
		memcpy(port, colon + 1, pn);
		port[pn] = '\0';
		for (p = port; *p; p++)
		{
			if (*p < '0' || *p > '9')
			{
				blio_Copy(err, errSize, "bad port in wg_banlist_url");
				return -1;
			}
		}
	}
	else
	{
		blio_Copy(port, portSize, "80");
	}
	blio_Copy(path, pathSize, *slash ? slash : "/");
	for (p = path; *p; p++)
	{
		if (*p <= ' ' || *p > '~')
		{
			blio_Copy(err, errSize, "bad path in wg_banlist_url");
			return -1;
		}
	}
	return 0;
}

/* Connect to host:port with a deadline. Tries every address
 * getaddrinfo returns (IPv6 and IPv4) in order. */
static blio_sock_t blio_Connect(wg_blio_job_t *job, blio_net_t *n, const char *host,
                                const char *port, time_t deadline)
{
	struct addrinfo hints, *res = NULL, *ai;
	blio_sock_t     s = BLIO_BADSOCK;
	int             rc;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family   = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	/* The blocking call this whole thread exists for. */
	rc = BLIO_GETADDRINFO(n, host, port, &hints, &res);
	if (rc != 0 || !res)
	{
		blio_Copy(job->err, sizeof(job->err), "DNS lookup failed for ");
		blio_Cat(job->err, sizeof(job->err), host);
		return BLIO_BADSOCK;
	}
	blio_Copy(job->err, sizeof(job->err), "connect failed");
	for (ai = res; ai; ai = ai->ai_next)
	{
		int            soErr = 0;
		blio_socklen_t len   = (blio_socklen_t)sizeof(soErr);

		s = BLIO_SOCKET(n, ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (s == BLIO_BADSOCK)
		{
			continue;
		}
		if (blio_SetNonBlocking(n, s) != 0)
		{
			blio_Close(n, s);
			s = BLIO_BADSOCK;
			continue;
		}
		if (BLIO_CONNECT(n, s, ai->ai_addr, ai->ai_addrlen) == 0)
		{
			break;
		}
		if (!blio_ConnectPending(n) || blio_Wait(job, n, s, 1, deadline) != 1
		    || BLIO_GETSOCKOPT(n, s, SOL_SOCKET, SO_ERROR, &soErr, &len) != 0 || soErr != 0)
		{
			blio_Close(n, s);
			s = BLIO_BADSOCK;
			if (job->result == WG_BLIO_ABORTED || time(NULL) >= deadline)
			{
				break;
			}
			blio_Copy(job->err, sizeof(job->err), "connect failed");
			continue;
		}
		break;
	}
	BLIO_FREEADDRINFO(n, res);
	return s;
}

/* Header value of name in the header block [h, end) (CRLF or LF lines),
 * copied into out; returns 1 if found. */
static int blio_Header(const char *h, const char *end, const char *name, char *out, size_t size)
{
	size_t nl = strlen(name);

	while (h < end)
	{
		const char *eol = (const char *)memchr(h, '\n', (size_t)(end - h));
		const char *le  = eol ? eol : end;

		if ((size_t)(le - h) > nl && blio_IEq(h, name, nl) && h[nl] == ':')
		{
			const char *v = h + nl + 1;
			size_t     vn;

			while (v < le && (*v == ' ' || *v == '\t'))
			{
				v++;
			}
			vn = (size_t)(le - v);
			while (vn > 0 && (v[vn - 1] == '\r' || v[vn - 1] == ' ' || v[vn - 1] == '\t'))
			{
				vn--;
			}
			if (vn >= size)
			{
				vn = size - 1;
			}
			memcpy(out, v, vn);
			out[vn] = '\0';
			return 1;
		}
		h = le + 1;
	}
	return 0;
}

/* Decode a chunked body in place. Returns the decoded length, or -1
 * when the framing is broken or incomplete. */
static long blio_Dechunk(char *b, size_t len)
{
	size_t in = 0, out = 0;

	for (;;)
	{
		unsigned long sz = 0;
		int           digits = 0;

		while (in < len)
		{
			char c = b[in];
			int  v;

			if (c >= '0' && c <= '9')
			{
				v = c - '0';
			}
			else if (c >= 'a' && c <= 'f')
			{
				v = c - 'a' + 10;
			}
			else if (c >= 'A' && c <= 'F')
			{
				v = c - 'A' + 10;
			}
			else
			{
				break;
			}
			if (++digits > 7)   /* > 256 MiB per chunk: nonsense here */
			{
				return -1;
			}
			sz = sz * 16UL + (unsigned long)v;
			in++;
		}
		if (!digits)
		{
			return -1;
		}
		/* Skip chunk extensions up to the end of the size line. */
		while (in < len && b[in] != '\n')
		{
			in++;
		}
		if (in >= len)
		{
			return -1;
		}
		in++;
		if (sz == 0)
		{
			return (long)out;   /* trailers (if any) are ignored */
		}
		if (sz > len - in)
		{
			return -1;
		}
		memmove(b + out, b + in, (size_t)sz);
		out += (size_t)sz;
		in  += (size_t)sz;
		/* CRLF after the data. */
		if (in < len && b[in] == '\r')
		{
			in++;
		}
		if (in >= len || b[in] != '\n')
		{
			return -1;
		}
		in++;
	}
}

/* Copy an ETag only if it is safe to send back in a header: printable
 * ASCII, no CR/LF (header injection), bounded. */
static void blio_SetEtag(char *dst, size_t size, const char *v)
{
	const char *p;

	dst[0] = '\0';
	if (strlen(v) >= size)
	{
		return;
	}
	for (p = v; *p; p++)
	{
		if (*p < ' ' || *p > '~')
		{
			return;
		}
	}
	blio_Copy(dst, size, v);
}

/* The download. On success returns a malloc'd body (*bodyLen set) for a
 * 200; NULL otherwise with job->result / job->err set (304 sets
 * WG_BLIO_UNCHANGED). */
static char *blio_Http(wg_blio_job_t *job, size_t *bodyLen)
{
	char        host[128], port[8], path[WG_BLIO_URL_MAX], req[WG_BLIO_URL_MAX + 512];
	char        hv[WG_BLIO_ERR_MAX];
	blio_net_t  net;
	blio_sock_t s;
	time_t      deadline = time(NULL) + WG_BLIO_TIMEOUT_S;
	char        *buf = NULL;
	size_t      cap = 0, len = 0, sent = 0, reqLen, hdrLen = 0, body;
	long        contentLen = -1;
	int         chunked = 0, status, eof = 0;

	job->result = WG_BLIO_NETFAIL;
	if (blio_SplitUrl(job->url, host, sizeof(host), port, sizeof(port), path, sizeof(path),
	                  job->err, sizeof(job->err)) != 0)
	{
		return NULL;
	}
	if (blio_NetInit(&net, job->err, sizeof(job->err)) != 0)
	{
		return NULL;
	}
	s = blio_Connect(job, &net, host, port, deadline);
	if (s == BLIO_BADSOCK)
	{
		blio_NetDone(&net);
		return NULL;
	}
	job->err[0] = '\0';   /* drop "connect failed" of an earlier address */

	/* Request. The Host header carries the port only when it is not
	 * the default (RFC 9110 7.2). */
	blio_Copy(req, sizeof(req), "GET ");
	blio_Cat(req, sizeof(req), path);
	blio_Cat(req, sizeof(req), " HTTP/1.1\r\nHost: ");
	blio_Cat(req, sizeof(req), host);
	if (strcmp(port, "80") != 0)
	{
		blio_Cat(req, sizeof(req), ":");
		blio_Cat(req, sizeof(req), port);
	}
	blio_Cat(req, sizeof(req), "\r\nUser-Agent: ");
	blio_Cat(req, sizeof(req), job->userAgent);
	blio_Cat(req, sizeof(req), "\r\nAccept: text/plain\r\nConnection: close\r\n");
	if (job->ifNoneMatch[0])
	{
		blio_Cat(req, sizeof(req), "If-None-Match: ");
		blio_Cat(req, sizeof(req), job->ifNoneMatch);
		blio_Cat(req, sizeof(req), "\r\n");
	}
	blio_Cat(req, sizeof(req), "\r\n");
	reqLen = strlen(req);
	while (sent < reqLen)
	{
		int r = BLIO_SEND(&net, s, req + sent, reqLen - sent);

		if (r > 0)
		{
			sent += (size_t)r;
			continue;
		}
		if (r < 0 && blio_WouldBlock(&net) && blio_Wait(job, &net, s, 1, deadline) == 1)
		{
			continue;
		}
		/* blio_Wait already said why (timeout/abort/socket error);
		 * a send that failed outright gets its own text. */
		if (!job->err[0])
		{
			blio_Copy(job->err, sizeof(job->err), "send failed");
		}
		goto fail;
	}
	job->err[0] = '\0';

	/* Response: read until the server closes, the Content-Length is
	 * complete, or the chunked terminator arrived. */
	while (!eof)
	{
		int r;

		if (len == cap)
		{
			size_t ncap = cap ? cap * 2 : 65536;
			char   *nb;

			if (ncap > BLIO_RAW_MAX)
			{
				ncap = BLIO_RAW_MAX;
			}
			if (len >= ncap)
			{
				blio_Copy(job->err, sizeof(job->err), "response larger than 4 MiB");
				goto fail;
			}
			nb = (char *)realloc(buf, ncap + 1);
			if (!nb)
			{
				blio_Copy(job->err, sizeof(job->err), "out of memory");
				goto fail;
			}
			buf = nb;
			cap = ncap;
		}
		r = BLIO_RECV(&net, s, buf + len, cap - len);
		if (r > 0)
		{
			len     += (size_t)r;
			buf[len] = '\0';
			if (!hdrLen)
			{
				char *e = strstr(buf, "\r\n\r\n");

				if (e)
				{
					hdrLen = (size_t)(e - buf) + 4;
				}
				else if ((e = strstr(buf, "\n\n")) != NULL)
				{
					hdrLen = (size_t)(e - buf) + 2;
				}
				else if (len > BLIO_HEADER_MAX)
				{
					blio_Copy(job->err, sizeof(job->err), "response headers too long");
					goto fail;
				}
				if (hdrLen)
				{
					if (blio_Header(buf, buf + hdrLen, "Content-Length", hv, sizeof(hv)))
					{
						/* Hand-parsed, not atol(): under _GNU_SOURCE a
						 * new glibc maps atol/strtol to __isoc23_strtol
						 * (GLIBC_2.38), which would stop the module from
						 * loading on older Linux servers. Bounded at 9
						 * digits; anything else is "no length". */
						const char *d = hv;
						long       v  = 0;
						int        nd = 0;

						while (*d >= '0' && *d <= '9' && nd < 10)
						{
							v = v * 10 + (*d++ - '0');
							nd++;
						}
						contentLen = (nd > 0 && nd <= 9 && *d == '\0') ? v : -1;
					}
					if (blio_Header(buf, buf + hdrLen, "Transfer-Encoding", hv, sizeof(hv))
					    && strstr(hv, "hunked"))
					{
						chunked    = 1;
						contentLen = -1;   /* RFC 9112 6.3: chunked wins */
					}
				}
			}
			if (hdrLen && !chunked && contentLen >= 0
			    && len - hdrLen >= (size_t)contentLen)
			{
				break;
			}
			if (hdrLen && chunked && len - hdrLen >= 5
			    && (strcmp(buf + len - 5, "0\r\n\r\n") == 0 || strcmp(buf + len - 3, "0\n\n") == 0))
			{
				break;
			}
			continue;
		}
		if (r == 0)
		{
			eof = 1;
			break;
		}
		if (blio_WouldBlock(&net))
		{
			if (blio_Wait(job, &net, s, 0, deadline) != 1)
			{
				goto fail;
			}
			continue;
		}
		blio_Copy(job->err, sizeof(job->err), "receive failed");
		goto fail;
	}
	blio_Close(&net, s);
	s = BLIO_BADSOCK;
	blio_NetDone(&net);

	if (!hdrLen || len < 12 || memcmp(buf, "HTTP/1.", 7) != 0 || buf[8] != ' ' || buf[9] < '1'
	    || buf[9] > '5' || buf[10] < '0' || buf[10] > '9' || buf[11] < '0' || buf[11] > '9')
	{
		blio_Copy(job->err, sizeof(job->err), "no valid HTTP response");
		free(buf);
		return NULL;
	}
	status          = (buf[9] - '0') * 100 + (buf[10] - '0') * 10 + (buf[11] - '0');
	job->httpStatus = status;
	if (blio_Header(buf, buf + hdrLen, "ETag", hv, sizeof(hv)))
	{
		blio_SetEtag(job->etag, sizeof(job->etag), hv);
	}
	if (status == 304)
	{
		job->result = WG_BLIO_UNCHANGED;
		free(buf);
		return NULL;
	}
	if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
	{
		/* Not followed, on purpose (wg_banlist_io.h). Say where it
		 * pointed so the operator can correct wg_banlist_url. */
		blio_Copy(job->err, sizeof(job->err), "HTTP ");
		blio_CatInt(job->err, sizeof(job->err), status);
		blio_Cat(job->err, sizeof(job->err), " redirect not followed (https unsupported; "
		         "the list is signed) -> ");
		if (blio_Header(buf, buf + hdrLen, "Location", hv, sizeof(hv)))
		{
			size_t i;

			for (i = 0; hv[i]; i++)
			{
				if (hv[i] < ' ' || hv[i] > '~')
				{
					hv[i] = '?';
				}
			}
			blio_Cat(job->err, sizeof(job->err), hv);
		}
		else
		{
			blio_Cat(job->err, sizeof(job->err), "(no Location)");
		}
		free(buf);
		return NULL;
	}
	if (status != 200)
	{
		blio_Copy(job->err, sizeof(job->err), "HTTP status ");
		blio_CatInt(job->err, sizeof(job->err), status);
		free(buf);
		return NULL;
	}

	/* Body: move it to the front of the buffer. */
	body = len - hdrLen;
	memmove(buf, buf + hdrLen, body);
	if (chunked)
	{
		long d = blio_Dechunk(buf, body);

		if (d < 0)
		{
			blio_Copy(job->err, sizeof(job->err), "broken chunked encoding");
			free(buf);
			return NULL;
		}
		body = (size_t)d;
	}
	else if (contentLen >= 0)
	{
		if (body < (size_t)contentLen)
		{
			blio_Copy(job->err, sizeof(job->err), "response truncated");
			free(buf);
			return NULL;
		}
		body = (size_t)contentLen;
	}
	if (body > WG_BL_MAX_BYTES)
	{
		blio_Copy(job->err, sizeof(job->err), "list larger than 4 MiB");
		free(buf);
		return NULL;
	}
	buf[body]       = '\0';
	job->result     = 0;
	job->err[0]     = '\0';
	*bodyLen        = body;
	return buf;

fail:
	if (s != BLIO_BADSOCK)
	{
		blio_Close(&net, s);
	}
	blio_NetDone(&net);
	free(buf);
	return NULL;
}

/* ================================================================== */
/* 3. File helpers (before the worker, which uses them)                */
/* ================================================================== */

int WG_BlIo_ReadFile(const char *path, size_t max, char **buf, size_t *len)
{
	FILE   *f;
	char   *b;
	size_t n;

	*buf = NULL;
	*len = 0;
	f    = fopen(path, "rb");
	if (!f)
	{
		/* Absent (the normal first start) or unreadable: either way
		 * there is no list to load. errno is not portable enough across
		 * the seven targets to tell the two apart reliably, and the
		 * caller treats both as "no list yet" and fetches one. */
		return 1;
	}
	b = (char *)malloc(max + 2);
	if (!b)
	{
		fclose(f);
		return -1;
	}
	/* Read one byte more than allowed to detect an oversized file. */
	n = fread(b, 1, max + 1, f);
	fclose(f);
	if (n > max)
	{
		free(b);
		return -1;
	}
	b[n] = '\0';
	*buf = b;
	*len = n;
	return 0;
}

void WG_BlIo_ReadSerial(const char *path, char *out)
{
	char   *b;
	size_t n;

	out[0] = '\0';
	if (WG_BlIo_ReadFile(path, 64, &b, &n) != 0)
	{
		return;
	}
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r'))
	{
		b[--n] = '\0';
	}
	if (WG_Bl_ValidSerial(b))
	{
		blio_Copy(out, WG_BL_SERIAL_SIZE, b);
	}
	free(b);
}

int WG_BlIo_WriteAtomic(const char *dir, const char *path, const char *data, size_t len,
                        char *err, size_t errSize)
{
	char tmp[WG_BLIO_PATH_MAX + 8];
	FILE *f;
	int  ok;

	if (WGB_IO_MakeDir(dir) != 0)
	{
		blio_Copy(err, errSize, "cannot create directory ");
		blio_Cat(err, errSize, dir);
		return -1;
	}
	blio_Copy(tmp, sizeof(tmp), path);
	blio_Cat(tmp, sizeof(tmp), ".tmp");
	f = fopen(tmp, "wb");
	if (!f)
	{
		blio_Copy(err, errSize, "cannot write ");
		blio_Cat(err, errSize, tmp);
		return -1;
	}
	ok = fwrite(data, 1, len, f) == len;
	ok = (fflush(f) == 0) && ok;
	ok = (fclose(f) == 0) && ok;
	if (!ok)
	{
		remove(tmp);
		blio_Copy(err, errSize, "write error on ");
		blio_Cat(err, errSize, tmp);
		return -1;
	}
	/* Same directory, so the rename is atomic: a crash leaves the old
	 * or the new file, never a half-written one. */
	if (WGB_IO_ReplaceFile(tmp, path) != 0)
	{
		blio_Copy(err, errSize, "cannot replace ");
		blio_Cat(err, errSize, path);
		return -1;
	}
	return 0;
}

/* ================================================================== */
/* 4. The worker                                                       */
/* ================================================================== */

/* Fetch -> verify -> serial check -> save. Runs in the worker thread
 * and touches nothing but job. */
static void blio_Work(wg_blio_job_t *job)
{
	size_t len = 0;
	char   *body = blio_Http(job, &len);
	char   serialLine[WG_BL_SERIAL_SIZE + 2];
	int    rc, cmp;

	if (!body)
	{
		return;   /* result/err already set (NETFAIL, UNCHANGED, ABORTED) */
	}
	WG_Bl_Init(&job->list);
	rc = WG_Bl_Parse(body, len, job->roots, job->nRoots, job->now, &job->list, job->err,
	                 sizeof(job->err));
	if (rc == WG_BL_E_EXPIRED)
	{
		/* Verified but already expired: the website served a stale
		 * list. Name its serial in the log line. */
		blio_Copy(job->gotSerial, sizeof(job->gotSerial), job->list.serial);
		WG_Bl_Free(&job->list);
	}
	if (rc != WG_BL_OK)
	{
		job->result = WG_BLIO_REJECTED;
		free(body);
		return;
	}
	blio_Copy(job->gotSerial, sizeof(job->gotSerial), job->list.serial);
	cmp = WG_Bl_SerialCmp(job->list.serial, job->lastSerial);
	if (cmp < 0)
	{
		/* Signed and valid, but older than what we accepted before: a
		 * replay (or a website restored from an old backup). Refused —
		 * otherwise lifting a ban could be undone, or a new ban hidden,
		 * by serving yesterday's list. */
		job->result = WG_BLIO_ROLLBACK;
		WG_Bl_Free(&job->list);
		free(body);
		return;
	}
	if (cmp == 0 && job->haveList)
	{
		/* The list the server already enforces. No save, no log. */
		job->result = WG_BLIO_UNCHANGED;
		WG_Bl_Free(&job->list);
		free(body);
		return;
	}
	/* New list (or the same serial while none is active, e.g. the file
	 * was deleted but banlist.serial survived): save list first, then
	 * the serial, so a crash in between leaves a list whose serial is
	 * >= the stored one — never the reverse. A save failure does not
	 * stop the list from being enforced in memory (saveErr is logged). */
	job->result = WG_BLIO_NEW;
	if (WG_BlIo_WriteAtomic(job->dirPath, job->listPath, body, len, job->saveErr,
	                        sizeof(job->saveErr)) == 0)
	{
		blio_Copy(serialLine, sizeof(serialLine), job->list.serial);
		blio_Cat(serialLine, sizeof(serialLine), "\n");
		WG_BlIo_WriteAtomic(job->dirPath, job->serialPath, serialLine, strlen(serialLine),
		                    job->saveErr, sizeof(job->saveErr));
	}
	free(body);
}

/* Common end of both thread entry points: publish "done" under the
 * lock, so the game thread sees every output written before it. */
static void blio_Finish(wg_blio_job_t *job)
{
	blio_Lock(job->sync);
	job->sync->done = 1;
	blio_Unlock(job->sync);
}

#ifdef _WIN32
static DWORD WINAPI blio_ThreadMain(LPVOID arg)
{
	wg_blio_job_t *job = (wg_blio_job_t *)arg;

	blio_Work(job);
	blio_Finish(job);
	return 0;
}
#else
static void *blio_ThreadMain(void *arg)
{
	wg_blio_job_t *job = (wg_blio_job_t *)arg;

	blio_Work(job);
	blio_Finish(job);
	return NULL;
}
#endif

int WG_BlIo_Start(wg_blio_job_t *job)
{
	wg_blio_sync_t *s;

	job->result     = WG_BLIO_NETFAIL;
	job->httpStatus = 0;
	job->err[0]     = '\0';
	job->etag[0]    = '\0';
	job->saveErr[0] = '\0';
	job->gotSerial[0] = '\0';
	WG_Bl_Init(&job->list);
	s = (wg_blio_sync_t *)calloc(1, sizeof(*s));
	if (!s)
	{
		blio_Copy(job->err, sizeof(job->err), "out of memory");
		job->sync = NULL;
		return -1;
	}
	job->sync = s;
#ifdef _WIN32
	InitializeCriticalSection(&s->lock);
	/* CreateThread, not _beginthreadex: the worker uses only plain CRT
	 * calls (malloc, fopen, memcpy) that are safe from any thread in
	 * msvcrt, and kernel32 is already imported. */
	s->thread = CreateThread(NULL, 0, blio_ThreadMain, job, 0, NULL);
	if (!s->thread)
	{
		DeleteCriticalSection(&s->lock);
		free(s);
		job->sync = NULL;
		blio_Copy(job->err, sizeof(job->err), "CreateThread failed");
		return -1;
	}
#else
	{
		sigset_t all, old;
		int      rc;

		pthread_mutex_init(&s->lock, NULL);
		/* Block every signal in the new thread (the mask is inherited
		 * from the creating thread, so set it around pthread_create and
		 * restore it at once). Otherwise a process-directed signal such
		 * as SIGINT/SIGTERM could be delivered to the worker, running
		 * the engine's handler on the wrong thread. Faults the thread
		 * itself causes are still delivered (they cannot be blocked). */
		sigfillset(&all);
		pthread_sigmask(SIG_SETMASK, &all, &old);
		rc = pthread_create(&s->thread, NULL, blio_ThreadMain, job);
		pthread_sigmask(SIG_SETMASK, &old, NULL);
		if (rc != 0)
		{
			pthread_mutex_destroy(&s->lock);
			free(s);
			job->sync = NULL;
			blio_Copy(job->err, sizeof(job->err), "pthread_create failed");
			return -1;
		}
	}
#endif
	s->started = 1;
	return 0;
}

int WG_BlIo_Done(wg_blio_job_t *job)
{
	int d;

	if (!job->sync)
	{
		return 1;
	}
	blio_Lock(job->sync);
	d = job->sync->done;
	blio_Unlock(job->sync);
	return d;
}

void WG_BlIo_Join(wg_blio_job_t *job)
{
	wg_blio_sync_t *s = job->sync;

	if (!s)
	{
		return;
	}
	blio_Lock(s);
	s->abort = 1;
	blio_Unlock(s);
	if (s->started)
	{
#ifdef _WIN32
		WaitForSingleObject(s->thread, INFINITE);
		CloseHandle(s->thread);
#else
		pthread_join(s->thread, NULL);
#endif
	}
#ifdef _WIN32
	DeleteCriticalSection(&s->lock);
#else
	pthread_mutex_destroy(&s->lock);
#endif
	free(s);
	job->sync = NULL;
}
