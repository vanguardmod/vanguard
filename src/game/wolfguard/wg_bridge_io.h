/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_bridge_io.h — the operating-system part of the WolfGuard bridge:
 * local stream connection to the agent, peer identity check, random
 * bytes, secret file, path of the loaded qagame library.
 *
 *   Linux   Unix domain stream socket, peer uid via SO_PEERCRED
 *   macOS   Unix domain stream socket, peer uid via getpeereid()
 *   Windows named pipe (byte mode, PIPE_NOWAIT), peer = the pipe
 *           server's process, its account compared by SID
 *
 * Why a separate file: these calls need the system headers (sys/socket.h,
 * windows.h), which clash with the game's q_shared.h (e.g. on Windows
 * both define "qboolean"-adjacent macros, and BOOL/TRUE). wg_bridge.c
 * stays portable C on the WolfGuard ABI types; everything that differs
 * per OS is in wg_bridge_io.c behind this small interface.
 *
 * Everything here is NON-BLOCKING once connected (reads and writes
 * return 0 instead of waiting): the bridge runs inside the server frame
 * and must never stall the game (DESIGN rule "gameplay never waits for
 * the agent"). Connect itself is a local operation that either succeeds
 * or fails at once for Unix sockets and existing pipes.
 *
 * C89, no SDK headers (also compiled into the standalone bridge test).
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_IO_H
#define VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_IO_H

#include <stddef.h>   /* size_t */

/* One connection. Treated as opaque by the caller. */
typedef struct
{
	int  open;      /* 1 while connected                                  */
	int  fd;        /* Unix: socket descriptor                            */
	void *handle;   /* Windows: pipe HANDLE                               */
} wgb_io_t;

/* Return codes of WGB_IO_Connect. */
#define WGB_IO_OK        1   /* connected                                 */
#define WGB_IO_ABSENT   -2   /* nothing listens (no socket file / no pipe,
                              * connection refused): the agent is simply
                              * not running — the common, quiet case     */
#define WGB_IO_BUSY     -3   /* listener exists but cannot take us now    */
#define WGB_IO_FAIL     -1   /* anything else (err describes it)          */

/* Connect to the agent at path (socket path, or pipe name such as
 * \\.\pipe\wolfguard). On success the connection is non-blocking. err
 * receives a short, log-safe description on failure. */
int WGB_IO_Connect(wgb_io_t *io, const char *path, char *err, size_t errSize);

/* Check that the peer is the process we expect: on Unix its uid must be
 * the owner uid of the directory containing the socket; on Windows the
 * pipe server's account must own the directory of secretPath. Returns 0
 * when acceptable, -1 when refused (err says why, with the numeric
 * uid / a short SID string, never a secret). */
int WGB_IO_PeerCheck(wgb_io_t *io, const char *path, const char *secretPath,
                     char *err, size_t errSize);

/* Non-blocking read/write. Return > 0 bytes moved, 0 for "would block",
 * -1 when the peer closed the connection or an error occurred (the
 * caller then closes). Write never raises SIGPIPE. */
long WGB_IO_Read(wgb_io_t *io, unsigned char *buf, size_t len);
long WGB_IO_Write(wgb_io_t *io, const unsigned char *buf, size_t len);

/* Close if open. Idempotent. */
void WGB_IO_Close(wgb_io_t *io);

/* Fill buf with cryptographically strong random bytes (/dev/urandom,
 * RtlGenRandom). Returns 0 on success, -1 if no source is available —
 * the bridge then refuses to connect rather than use weak nonces. */
int WGB_IO_Random(unsigned char *buf, size_t len);

/* Read the bridge secret: a file holding exactly 64 hex characters
 * (32 bytes), optionally followed by whitespace. Returns 0 and fills
 * key on success, -1 otherwise (err set, never containing file data).
 * *loose is set to 1 when the file is readable by every local user
 * (Unix "other" read bit), so the caller can warn. */
int WGB_IO_ReadSecret(const char *secretPath, unsigned char key[32], int *loose,
                      char *err, size_t errSize);

/* Default secret path when wg_bridge_secret is empty: Unix
 * "<directory of the socket>/bridge.secret"; Windows
 * "%ProgramData%\WolfGuard\bridge\bridge.secret". */
void WGB_IO_DefaultSecretPath(const char *bridgePath, char *out, size_t outSize);

/* Absolute path of the loaded qagame library (for the agent's binary
 * hash), or "" when it cannot be determined. */
void WGB_IO_ModulePath(char *out, size_t outSize);

/* ---- v0.9.0 (MOD-6): files of the deny cache ----
 *
 * The deny cache (wg_denycache.c) is written with plain C stdio, like
 * the secret file is read. Only the two steps that differ per OS live
 * here. Both are called rarely (at most every few seconds, and only
 * when the cache changed), never per frame. */

/* Create directory path if it does not exist (one level; the parent
 * must exist). Mode 0750 on Unix: the cache names ban ids and hashed
 * GUIDs, other local users have no business reading it. Returns 0 when
 * the directory exists afterwards, -1 otherwise. */
int WGB_IO_MakeDir(const char *path);

/* Atomically replace dst by src (src is a fully written temporary file
 * in the same directory): POSIX rename(), Windows MoveFileExA with
 * MOVEFILE_REPLACE_EXISTING. A crash during the write therefore leaves
 * either the old or the new file, never a half-written one. Returns 0
 * on success, -1 otherwise (src is then removed). */
int WGB_IO_ReplaceFile(const char *src, const char *dst);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_IO_H */
