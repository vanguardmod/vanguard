/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_bridge_io.c — OS layer of the WolfGuard bridge. Contract and the
 * reason for the split from wg_bridge.c: see wg_bridge_io.h.
 *
 * Two implementations follow, selected by _WIN32:
 *   - POSIX (Linux, macOS): AF_UNIX SOCK_STREAM, O_NONBLOCK.
 *   - Windows: named pipe opened with CreateFileA and switched to
 *     PIPE_NOWAIT, so ReadFile/WriteFile return at once.
 * Shared helpers (secret file parsing) are at the end.
 *
 * Nothing in here logs: it returns short error strings and the bridge
 * decides what to print and how often (logged once per distinct
 * failure, so an absent agent does not spam the console every retry).
 */

#if !defined(_WIN32) && defined(__linux__) && !defined(_GNU_SOURCE)
/* struct ucred / SO_PEERCRED are GNU extensions in glibc's headers. */
#define _GNU_SOURCE 1
#endif

#include <stdio.h>    /* fopen, snprintf-free formatting helpers below */
#include <string.h>
#include <stdlib.h>   /* getenv */

#include "wg_bridge_io.h"

/* Bounded string copy that always terminates (no SDK Q_strncpyz here). */
static void wgb_Copy(char *dst, size_t size, const char *src)
{
	size_t n;

	if (!dst || size == 0)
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

/* Append src to dst within size. */
static void wgb_Cat(char *dst, size_t size, const char *src)
{
	size_t l = strlen(dst);

	if (l < size)
	{
		wgb_Copy(dst + l, size - l, src);
	}
}

/* Decimal text of an unsigned number (for uids in error messages). */
static void wgb_CatUnsigned(char *dst, size_t size, unsigned long v)
{
	char tmp[24];
	char out[24];
	int  n = 0, i = 0;

	do
	{
		tmp[n++] = (char)('0' + (int)(v % 10UL));
		v       /= 10UL;
	}
	while (v && n < (int)sizeof(tmp));
	while (n > 0)
	{
		out[i++] = tmp[--n];
	}
	out[i] = '\0';
	wgb_Cat(dst, size, out);
}

#ifndef _WIN32
/* ================================================================== */
/* POSIX: Linux and macOS                                             */
/* ================================================================== */

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#ifdef __APPLE__
#include <dlfcn.h>    /* dladdr: part of libSystem, no extra library */
#endif

/* Directory part of path ("/run/wolfguard/wg.sock" -> "/run/wolfguard");
 * "." when there is no slash. */
static void wgb_DirName(const char *path, char *out, size_t size)
{
	const char *slash = strrchr(path, '/');

	if (!slash)
	{
		wgb_Copy(out, size, ".");
		return;
	}
	if (slash == path)
	{
		wgb_Copy(out, size, "/");
		return;
	}
	wgb_Copy(out, size, path);
	if ((size_t)(slash - path) < size)
	{
		out[slash - path] = '\0';
	}
}

int WGB_IO_Connect(wgb_io_t *io, const char *path, char *err, size_t errSize)
{
	struct sockaddr_un addr;
	int                fd, flags;

	memset(io, 0, sizeof(*io));
	io->fd = -1;
	err[0] = '\0';

	if (strlen(path) >= sizeof(addr.sun_path))
	{
		/* sun_path is ~104-108 bytes; a longer path cannot be reached
		 * at all, which is a configuration error, not "agent absent". */
		wgb_Copy(err, errSize, "socket path too long");
		return WGB_IO_FAIL;
	}

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
	{
		wgb_Copy(err, errSize, "socket() failed: ");
		wgb_Cat(err, errSize, strerror(errno));
		return WGB_IO_FAIL;
	}

	/* close-on-exec: the server must not leak the agent connection into
	 * child processes it may start. */
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);

#ifdef SO_NOSIGPIPE
	/* macOS has no MSG_NOSIGNAL; this per-socket option prevents a
	 * write to a closed peer from killing the server with SIGPIPE. */
	{
		int one = 1;

		(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	}
#endif

	/* Non-blocking BEFORE connect: a listener with a full backlog then
	 * fails with EAGAIN instead of making the game wait. */
	flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
	{
		wgb_Copy(err, errSize, "fcntl(O_NONBLOCK) failed");
		close(fd);
		return WGB_IO_FAIL;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	wgb_Copy(addr.sun_path, sizeof(addr.sun_path), path);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0)
	{
		int e = errno;

		close(fd);
		if (e == ENOENT || e == ECONNREFUSED)
		{
			/* No socket file, or a stale one left by a crashed agent:
			 * the agent is not running. */
			wgb_Copy(err, errSize, "agent not running");
			return WGB_IO_ABSENT;
		}
		if (e == EAGAIN || e == EINPROGRESS || e == EWOULDBLOCK)
		{
			wgb_Copy(err, errSize, "agent busy");
			return WGB_IO_BUSY;
		}
		wgb_Copy(err, errSize, "connect() failed: ");
		wgb_Cat(err, errSize, strerror(e));
		return WGB_IO_FAIL;
	}

	io->fd   = fd;
	io->open = 1;
	return WGB_IO_OK;
}

int WGB_IO_PeerCheck(wgb_io_t *io, const char *path, const char *secretPath,
                     char *err, size_t errSize)
{
	char          dir[512];
	struct stat   st;
	unsigned long peerUid;

	(void)secretPath;  /* Unix uses the socket's own directory */
	err[0] = '\0';

	if (!io->open)
	{
		wgb_Copy(err, errSize, "not connected");
		return -1;
	}

#if defined(__linux__)
	{
		struct ucred cred;
		socklen_t    len = sizeof(cred);

		/* SO_PEERCRED: the credentials the listening process had when it
		 * called listen(), filled in by the kernel — cannot be forged by
		 * the peer. */
		if (getsockopt(io->fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
		{
			wgb_Copy(err, errSize, "SO_PEERCRED failed");
			return -1;
		}
		peerUid = (unsigned long)cred.uid;
	}
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
	{
		uid_t uid;
		gid_t gid;

		/* getpeereid: the BSD/macOS equivalent, also kernel-supplied. */
		if (getpeereid(io->fd, &uid, &gid) != 0)
		{
			wgb_Copy(err, errSize, "getpeereid failed");
			return -1;
		}
		peerUid = (unsigned long)uid;
	}
#else
	wgb_Copy(err, errSize, "no peer credential API on this platform");
	return -1;
#endif

	/* Expected identity: the owner of the directory holding the socket.
	 * The agent creates that directory (0750, its own user), so this
	 * needs no extra setting — and a local user who squats the socket
	 * path in some other directory, or in this one through a loose
	 * mode, is still refused because their uid differs. */
	wgb_DirName(path, dir, sizeof(dir));
	if (stat(dir, &st) != 0)
	{
		wgb_Copy(err, errSize, "cannot stat bridge directory");
		return -1;
	}
	if ((unsigned long)st.st_uid != peerUid)
	{
		wgb_Copy(err, errSize, "peer uid ");
		wgb_CatUnsigned(err, errSize, peerUid);
		wgb_Cat(err, errSize, " is not the bridge directory owner uid ");
		wgb_CatUnsigned(err, errSize, (unsigned long)st.st_uid);
		return -1;
	}
	return 0;
}

long WGB_IO_Read(wgb_io_t *io, unsigned char *buf, size_t len)
{
	ssize_t n;

	if (!io->open)
	{
		return -1;
	}
	n = recv(io->fd, buf, len, 0);
	if (n > 0)
	{
		return (long)n;
	}
	if (n == 0)
	{
		return -1;   /* orderly shutdown by the agent */
	}
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
	{
		return 0;
	}
	return -1;
}

long WGB_IO_Write(wgb_io_t *io, const unsigned char *buf, size_t len)
{
	ssize_t n;
	int     flags = 0;

	if (!io->open)
	{
		return -1;
	}
#ifdef MSG_NOSIGNAL
	/* Linux: a write to a closed peer returns EPIPE instead of raising
	 * SIGPIPE, whose default action would terminate the game server. */
	flags |= MSG_NOSIGNAL;
#endif
	n = send(io->fd, buf, len, flags);
	if (n >= 0)
	{
		return (long)n;
	}
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
	{
		return 0;
	}
	return -1;
}

void WGB_IO_Close(wgb_io_t *io)
{
	if (io->open && io->fd >= 0)
	{
		close(io->fd);
	}
	io->open = 0;
	io->fd   = -1;
}

int WGB_IO_Random(unsigned char *buf, size_t len)
{
	FILE   *f;
	size_t got;

	/* /dev/urandom exists on Linux and macOS and never blocks once the
	 * system is up; getrandom()/arc4random would need newer libc or
	 * per-OS code for no gain here. */
	f = fopen("/dev/urandom", "rb");
	if (!f)
	{
		return -1;
	}
	got = fread(buf, 1, len, f);
	fclose(f);
	return got == len ? 0 : -1;
}

/* Unix-only part of ReadSecret: the "readable by everyone" flag. */
static int wgb_SecretLoose(const char *secretPath)
{
	struct stat st;

	if (stat(secretPath, &st) != 0)
	{
		return 0;
	}
	return (st.st_mode & S_IROTH) ? 1 : 0;
}

void WGB_IO_DefaultSecretPath(const char *bridgePath, char *out, size_t outSize)
{
	char dir[512];

	wgb_DirName(bridgePath, dir, sizeof(dir));
	wgb_Copy(out, outSize, dir);
	if (strcmp(dir, "/") != 0)
	{
		wgb_Cat(out, outSize, "/");
	}
	wgb_Cat(out, outSize, "bridge.secret");
}

void WGB_IO_ModulePath(char *out, size_t outSize)
{
	wgb_Copy(out, outSize, "");
#if defined(__APPLE__)
	{
		Dl_info info;

		/* dladdr on our own function names the image it lives in. */
		if (dladdr((const void *)&WGB_IO_ModulePath, &info) && info.dli_fname)
		{
			wgb_Copy(out, outSize, info.dli_fname);
		}
	}
#elif defined(__linux__)
	{
		/* /proc/self/maps instead of dladdr: dladdr lives in libdl on
		 * glibc < 2.34, and an unresolved symbol in a game module would
		 * only fail at load time on older servers. The maps file lists
		 * every mapping as "start-end perms offset dev inode path"; the
		 * one containing this function's address is qagame. */
		FILE          *f;
		char          line[1024];
		unsigned long self = (unsigned long)(size_t)&WGB_IO_ModulePath;

		f = fopen("/proc/self/maps", "r");
		if (!f)
		{
			return;
		}
		while (fgets(line, sizeof(line), f))
		{
			unsigned long lo = 0, hi = 0;
			char          *p = line, *path;

			/* Parse "lo-hi" in hex by hand (no sscanf %lx differences). */
			while (*p && *p != '-')
			{
				int c = *p++;

				lo = lo * 16 + (unsigned long)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
			}
			if (*p == '-')
			{
				p++;
			}
			while (*p && *p != ' ')
			{
				int c = *p++;

				hi = hi * 16 + (unsigned long)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
			}
			if (self < lo || self >= hi)
			{
				continue;
			}
			path = strchr(line, '/');
			if (path)
			{
				size_t n = strlen(path);

				while (n > 0 && (path[n - 1] == '\n' || path[n - 1] == '\r'))
				{
					path[--n] = '\0';
				}
				wgb_Copy(out, outSize, path);
			}
			break;
		}
		fclose(f);
	}
#endif
}

/* Deny-cache directory (see wg_bridge_io.h). 0750: owner and group
 * (the game-server account and its admins), nobody else. EEXIST is
 * success: the directory is created once and then reused. */
int WGB_IO_MakeDir(const char *path)
{
	struct stat st;

	if (mkdir(path, 0750) == 0)
	{
		return 0;
	}
	return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}

/* POSIX rename() replaces dst atomically when both are on the same
 * file system, which they are (same directory). */
int WGB_IO_ReplaceFile(const char *src, const char *dst)
{
	if (rename(src, dst) == 0)
	{
		return 0;
	}
	remove(src);
	return -1;
}

#else /* _WIN32 */
/* ================================================================== */
/* Windows: named pipe                                                */
/* ================================================================== */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

/* advapi32 functions are resolved at run time instead of linked: the
 * qagame DLL then has no new import (MinGW and MSVC link advapi32 by
 * default, but a missing import would make the whole module fail to
 * load, while a missing function here only disables the bridge). The
 * signatures are the documented Win32 ones. */
typedef BOOLEAN (WINAPI *wgb_RtlGenRandom_t)(PVOID, ULONG);
typedef BOOL (WINAPI *wgb_OpenProcessToken_t)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *wgb_GetTokenInformation_t)(HANDLE, int, LPVOID, DWORD, PDWORD);
typedef DWORD (WINAPI *wgb_GetNamedSecurityInfoA_t)(LPCSTR, int, DWORD, PSID *, PSID *, PACL *,
                                                     PACL *, PSECURITY_DESCRIPTOR *);
typedef BOOL (WINAPI *wgb_EqualSid_t)(PSID, PSID);
typedef BOOL (WINAPI *wgb_IsWellKnownSid_t)(PSID, int);
typedef BOOL (WINAPI *wgb_GetNamedPipeServerProcessId_t)(HANDLE, PULONG);

/* Values of the Win32 enums used through the int parameters above
 * (fixed by the Windows SDK, repeated here so older MinGW headers do
 * not matter). */
#define WGB_TOKEN_USER            1   /* TOKEN_INFORMATION_CLASS TokenUser */
#define WGB_SE_FILE_OBJECT        1   /* SE_OBJECT_TYPE                    */
#define WGB_OWNER_SECURITY_INFO   1   /* OWNER_SECURITY_INFORMATION        */
#define WGB_WIN_LOCAL_SYSTEM_SID  22  /* WELL_KNOWN_SID_TYPE               */
#define WGB_WIN_BUILTIN_ADMINS    26  /* WinBuiltinAdministratorsSid       */
#ifndef PIPE_NOWAIT
#define PIPE_NOWAIT 0x00000001
#endif
#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000
#endif

/* GetProcAddress returns a generic FARPROC; going through the neutral
 * void(*)(void) function pointer type tells GCC the conversion is
 * intended (silences -Wcast-function-type, no behaviour change). */
#define WGB_PROC(type, mod, name) ((type)(void (*)(void))GetProcAddress((mod), (name)))

static HMODULE wgb_Advapi(void)
{
	static HMODULE h;

	if (!h)
	{
		h = LoadLibraryA("advapi32.dll");
	}
	return h;
}

int WGB_IO_Connect(wgb_io_t *io, const char *path, char *err, size_t errSize)
{
	HANDLE h;
	DWORD  mode;

	memset(io, 0, sizeof(*io));
	io->fd = -1;
	err[0] = '\0';

	/* OPEN_EXISTING on a pipe name connects to a free server instance at
	 * once or fails at once — it never waits (WaitNamedPipe would). No
	 * FILE_FLAG_OVERLAPPED: PIPE_NOWAIT below already makes every read
	 * and write return immediately, which is simpler than overlapped
	 * completion bookkeeping and enough for a byte stream polled once
	 * per frame. SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION: the
	 * pipe server may identify us but not impersonate us. */
	h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
	                SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
	if (h == INVALID_HANDLE_VALUE)
	{
		DWORD e = GetLastError();

		if (e == ERROR_FILE_NOT_FOUND)
		{
			wgb_Copy(err, errSize, "agent not running");
			return WGB_IO_ABSENT;
		}
		if (e == ERROR_PIPE_BUSY)
		{
			wgb_Copy(err, errSize, "agent busy");
			return WGB_IO_BUSY;
		}
		wgb_Copy(err, errSize, "CreateFile on the pipe failed, error ");
		wgb_CatUnsigned(err, errSize, (unsigned long)e);
		return WGB_IO_FAIL;
	}

	mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
	if (!SetNamedPipeHandleState(h, &mode, NULL, NULL))
	{
		wgb_Copy(err, errSize, "SetNamedPipeHandleState failed");
		CloseHandle(h);
		return WGB_IO_FAIL;
	}

	io->handle = (void *)h;
	io->open   = 1;
	return WGB_IO_OK;
}

/* Directory part of a Windows path (both separators accepted). */
static void wgb_WinDirName(const char *path, char *out, size_t size)
{
	const char *a = strrchr(path, '\\');
	const char *b = strrchr(path, '/');
	const char *s = (a > b) ? a : b;

	wgb_Copy(out, size, path);
	if (s && (size_t)(s - path) < size)
	{
		out[s - path] = '\0';
	}
	else
	{
		wgb_Copy(out, size, ".");
	}
}

int WGB_IO_PeerCheck(wgb_io_t *io, const char *path, const char *secretPath,
                     char *err, size_t errSize)
{
	wgb_GetNamedPipeServerProcessId_t pGetPid;
	wgb_OpenProcessToken_t            pOpenTok;
	wgb_GetTokenInformation_t         pTokInfo;
	wgb_GetNamedSecurityInfoA_t       pSecInfo;
	wgb_EqualSid_t                    pEqualSid;
	wgb_IsWellKnownSid_t              pWellKnown;
	HMODULE                           adv = wgb_Advapi();
	ULONG                             pid = 0;
	HANDLE                            proc = NULL, tok = NULL;
	unsigned char                     tokBuf[256];
	DWORD                             tokLen = 0;
	PSID                              peerSid, ownerSid = NULL;
	PSECURITY_DESCRIPTOR              sd = NULL;
	char                              dir[512];
	int                               ok = 0;

	(void)path;
	err[0] = '\0';

	/* Vista+ API, looked up at run time so older MinGW headers (which
	 * hide it behind _WIN32_WINNT) do not matter. */
	pGetPid = WGB_PROC(wgb_GetNamedPipeServerProcessId_t, GetModuleHandleA("kernel32.dll"),
	                   "GetNamedPipeServerProcessId");
	if (!adv || !pGetPid)
	{
		wgb_Copy(err, errSize, "peer check API not available");
		return -1;
	}
	pOpenTok   = WGB_PROC(wgb_OpenProcessToken_t, adv, "OpenProcessToken");
	pTokInfo   = WGB_PROC(wgb_GetTokenInformation_t, adv, "GetTokenInformation");
	pSecInfo   = WGB_PROC(wgb_GetNamedSecurityInfoA_t, adv, "GetNamedSecurityInfoA");
	pEqualSid  = WGB_PROC(wgb_EqualSid_t, adv, "EqualSid");
	pWellKnown = WGB_PROC(wgb_IsWellKnownSid_t, adv, "IsWellKnownSid");
	if (!pOpenTok || !pTokInfo || !pSecInfo || !pEqualSid || !pWellKnown)
	{
		wgb_Copy(err, errSize, "peer check API not available");
		return -1;
	}

	/* 1. Which process owns the server end of the pipe? Supplied by the
	 *    kernel, not by the peer. */
	if (!io->open || !pGetPid((HANDLE)io->handle, &pid) || !pid)
	{
		wgb_Copy(err, errSize, "cannot get the pipe server process id");
		return -1;
	}
	proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!proc || !pOpenTok(proc, TOKEN_QUERY, &tok))
	{
		wgb_Copy(err, errSize, "cannot query the pipe server process ");
		wgb_CatUnsigned(err, errSize, (unsigned long)pid);
		goto done;
	}
	/* 2. Its account (TOKEN_USER starts with the SID pointer). */
	if (!pTokInfo(tok, WGB_TOKEN_USER, tokBuf, sizeof(tokBuf), &tokLen))
	{
		wgb_Copy(err, errSize, "cannot read the pipe server account");
		goto done;
	}
	peerSid = ((SID_AND_ATTRIBUTES *)tokBuf)->Sid;

	/* 3. Expected account: the owner of the directory that holds the
	 *    secret file (the agent creates it), mirroring the Unix rule. */
	wgb_WinDirName(secretPath, dir, sizeof(dir));
	if (pSecInfo(dir, WGB_SE_FILE_OBJECT, WGB_OWNER_SECURITY_INFO, &ownerSid, NULL, NULL, NULL,
	             &sd) != ERROR_SUCCESS || !ownerSid)
	{
		wgb_Copy(err, errSize, "cannot read the bridge directory owner");
		goto done;
	}

	if (pEqualSid(peerSid, ownerSid))
	{
		ok = 1;
	}
	/* A service running as LocalSystem creates files owned by the
	 * Administrators group, not by SYSTEM; accept that pairing too. A
	 * normal user can be neither, so this does not open a hole. */
	else if (pWellKnown(peerSid, WGB_WIN_LOCAL_SYSTEM_SID)
	         && pWellKnown(ownerSid, WGB_WIN_BUILTIN_ADMINS))
	{
		ok = 1;
	}
	else
	{
		wgb_Copy(err, errSize, "pipe server process ");
		wgb_CatUnsigned(err, errSize, (unsigned long)pid);
		wgb_Cat(err, errSize, " does not run as the bridge directory owner");
	}

done:
	if (sd)
	{
		LocalFree(sd);
	}
	if (tok)
	{
		CloseHandle(tok);
	}
	if (proc)
	{
		CloseHandle(proc);
	}
	return ok ? 0 : -1;
}

long WGB_IO_Read(wgb_io_t *io, unsigned char *buf, size_t len)
{
	DWORD got = 0, avail = 0;

	if (!io->open)
	{
		return -1;
	}
	/* PeekNamedPipe first: tells "empty" from "broken" without a read
	 * and caps the read at what is there. */
	if (!PeekNamedPipe((HANDLE)io->handle, NULL, 0, NULL, &avail, NULL))
	{
		return -1;  /* ERROR_BROKEN_PIPE: agent went away */
	}
	if (avail == 0)
	{
		return 0;
	}
	if (len > avail)
	{
		len = avail;
	}
	if (!ReadFile((HANDLE)io->handle, buf, (DWORD)len, &got, NULL))
	{
		return GetLastError() == ERROR_NO_DATA ? 0 : -1;
	}
	return (long)got;
}

long WGB_IO_Write(wgb_io_t *io, const unsigned char *buf, size_t len)
{
	DWORD put = 0;

	if (!io->open)
	{
		return -1;
	}
	/* PIPE_NOWAIT: writes what fits into the pipe buffer, possibly 0. */
	if (!WriteFile((HANDLE)io->handle, buf, (DWORD)len, &put, NULL))
	{
		/* ERROR_NO_DATA / ERROR_BROKEN_PIPE: the agent closed its end. */
		return -1;
	}
	return (long)put;
}

void WGB_IO_Close(wgb_io_t *io)
{
	if (io->open && io->handle)
	{
		CloseHandle((HANDLE)io->handle);
	}
	io->open   = 0;
	io->handle = NULL;
}

int WGB_IO_Random(unsigned char *buf, size_t len)
{
	wgb_RtlGenRandom_t pGen;
	HMODULE            adv = wgb_Advapi();

	/* RtlGenRandom is exported as SystemFunction036; it is the CSPRNG
	 * behind rand_s and needs no provider handle. */
	if (!adv)
	{
		return -1;
	}
	pGen = WGB_PROC(wgb_RtlGenRandom_t, adv, "SystemFunction036");
	if (!pGen)
	{
		return -1;
	}
	return pGen(buf, (ULONG)len) ? 0 : -1;
}

/* Windows has no "other" read bit; the ACL is the agent's job. */
static int wgb_SecretLoose(const char *secretPath)
{
	(void)secretPath;
	return 0;
}

void WGB_IO_DefaultSecretPath(const char *bridgePath, char *out, size_t outSize)
{
	const char *pd = getenv("ProgramData");

	(void)bridgePath;  /* a pipe name has no directory to derive from */
	wgb_Copy(out, outSize, pd && *pd ? pd : "C:\\ProgramData");
	wgb_Cat(out, outSize, "\\WolfGuard\\bridge\\bridge.secret");
}

void WGB_IO_ModulePath(char *out, size_t outSize)
{
	HMODULE mod = NULL;
	char    tmp[MAX_PATH];
	DWORD   n;

	wgb_Copy(out, outSize, "");
	/* GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS (0x4) |
	 * GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT (0x2): the module
	 * that contains this function, i.e. the qagame DLL. */
	if (!GetModuleHandleExA(0x4 | 0x2, (LPCSTR)(void *)&WGB_IO_ModulePath, &mod))
	{
		return;
	}
	n = GetModuleFileNameA(mod, tmp, sizeof(tmp));
	if (n > 0 && n < sizeof(tmp))
	{
		tmp[n] = '\0';
		wgb_Copy(out, outSize, tmp);
	}
}

/* Windows: CreateDirectoryA; an existing directory is success. The
 * directory inherits the ACL of fs_homepath/<fs_game> (the game
 * server account's own profile or install directory). */
int WGB_IO_MakeDir(const char *path)
{
	DWORD a;

	if (CreateDirectoryA(path, NULL))
	{
		return 0;
	}
	a = GetFileAttributesA(path);
	return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 0 : -1;
}

/* rename() on Windows fails when dst exists; MoveFileExA with
 * REPLACE_EXISTING is the atomic replacement there (same volume),
 * WRITE_THROUGH returns only after the move reached the disk. */
int WGB_IO_ReplaceFile(const char *src, const char *dst)
{
	if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		return 0;
	}
	DeleteFileA(src);
	return -1;
}

#endif /* _WIN32 */

/* ================================================================== */
/* Shared: secret file                                                */
/* ================================================================== */

int WGB_IO_ReadSecret(const char *secretPath, unsigned char key[32], int *loose,
                      char *err, size_t errSize)
{
	FILE          *f;
	char          buf[160];
	size_t        n, i;
	int           hi, lo;

	*loose = 0;
	err[0] = '\0';

	/* Plain C stdio, not the engine's virtual filesystem: the secret
	 * lives outside the game directories (DESIGN: bridge directory),
	 * which trap_FS_* cannot reach by design. */
	f = fopen(secretPath, "rb");
	if (!f)
	{
		wgb_Copy(err, errSize, "cannot open the secret file");
		return -1;
	}
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';

	/* Accept trailing whitespace (an editor or "echo" adds a newline). */
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '
	                 || buf[n - 1] == '\t'))
	{
		n--;
	}
	if (n != 64)
	{
		memset(buf, 0, sizeof(buf));
		wgb_Copy(err, errSize, "secret file must hold exactly 64 hex characters");
		return -1;
	}
	for (i = 0; i < 32; i++)
	{
		int c1 = buf[i * 2], c2 = buf[i * 2 + 1];

		hi = (c1 >= '0' && c1 <= '9') ? c1 - '0' : (c1 >= 'a' && c1 <= 'f') ? c1 - 'a' + 10
		     : (c1 >= 'A' && c1 <= 'F') ? c1 - 'A' + 10 : -1;
		lo = (c2 >= '0' && c2 <= '9') ? c2 - '0' : (c2 >= 'a' && c2 <= 'f') ? c2 - 'a' + 10
		     : (c2 >= 'A' && c2 <= 'F') ? c2 - 'A' + 10 : -1;
		if (hi < 0 || lo < 0)
		{
			memset(buf, 0, sizeof(buf));
			memset(key, 0, 32);
			wgb_Copy(err, errSize, "secret file contains a non-hex character");
			return -1;
		}
		key[i] = (unsigned char)((hi << 4) | lo);
	}
	/* The text copy of the secret must not linger on the stack. */
	memset(buf, 0, sizeof(buf));
	*loose = wgb_SecretLoose(secretPath);
	return 0;
}
