/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_banlist_io.h — everything the global ban list does OFF the server
 * frame: the HTTP fetch from vanguardmod.com in a worker thread, and in
 * the same thread the parse + signature check of the downloaded list
 * and the atomic save to disk. Plus the small file helpers the game
 * glue uses for the synchronous load at map start.
 *
 * WHY A WORKER THREAD (and not non-blocking sockets in the frame): a
 * DNS lookup (getaddrinfo) cannot be made non-blocking portably, and it
 * can take seconds when a resolver is slow or down. One short-lived
 * thread per fetch (every wg_banlist_interval seconds, default 300)
 * keeps DNS, connect, transfer, the ~4 MiB SHA-512 of the signature
 * check and the file write completely out of the game frame, with the
 * same code on all seven platforms (pthreads on Linux/macOS/BSD, Win32
 * threads on Windows — no new library, no winpthreads). The thread
 * touches ONLY its own job struct; the game thread reads the result
 * after WG_BlIo_Done() reports the job finished (a mutex orders the
 * two), and nothing in the job is shared with game state. Logging
 * happens on the game thread (the engine's print functions are not
 * thread-safe).
 *
 * WHY THE JOIN AT SHUTDOWN MATTERS: qagame is unloaded (dlclose /
 * FreeLibrary) on every map change. A thread still running inside the
 * unloaded code would crash the server, so WG_BlIo_Join() sets an
 * abort flag and waits. Socket I/O polls in 200 ms slices and checks
 * the flag, so the wait is short; a DNS lookup in progress cannot be
 * interrupted (no portable cancellation for getaddrinfo) and is waited
 * out — normally milliseconds, at worst the resolver's own timeout.
 *
 * HTTP (deliberately minimal): plain HTTP/1.1 GET with Host,
 * User-Agent, Connection: close and optionally If-None-Match; accepts
 * Content-Length, chunked transfer encoding or read-until-close; 304
 * means "unchanged". Redirects are NOT followed (a 30x is reported with
 * its Location so the operator can fix wg_banlist_url): following them
 * would let anyone who can answer the first request steer the server
 * to arbitrary hosts, and the only sensible target, https, is not
 * supported anyway — the mod has no TLS stack. That is fine because
 * the Ed25519 signature, not the transport, protects the list's
 * integrity; an attacker on the path can at most withhold updates
 * (which the 7-day expiry bounds) or replay an older list (which the
 * serial check refuses). 15 s overall timeout, body cap 4 MiB.
 *
 * C89, no SDK headers. OS headers only in wg_banlist_io.c.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_BANLIST_IO_H
#define VANGUARD_GAME_WOLFGUARD_WG_BANLIST_IO_H

#include <stddef.h>

#include "wg_banlist.h"

#define WG_BLIO_URL_MAX    256
#define WG_BLIO_PATH_MAX   512
#define WG_BLIO_ETAG_MAX   80
#define WG_BLIO_ERR_MAX    200
#define WG_BLIO_MAX_ROOTS  4
#define WG_BLIO_TIMEOUT_S  15

/* Results of a fetch job (job->result once WG_BlIo_Done() is 1). */
#define WG_BLIO_NEW         1   /* verified list with a higher serial (or
                                 * the same serial while none is active):
                                 * job->list holds it, already saved    */
#define WG_BLIO_UNCHANGED   2   /* 304, or the same serial again         */
#define WG_BLIO_ROLLBACK    3   /* verified, but serial lower than the
                                 * last accepted one: refused            */
#define WG_BLIO_REJECTED    4   /* downloaded, failed verification       */
#define WG_BLIO_NETFAIL     5   /* DNS/connect/timeout/HTTP status/size  */
#define WG_BLIO_ABORTED     6   /* cancelled by WG_BlIo_Join             */

/* Opaque thread/mutex state (defined in wg_banlist_io.c). */
typedef struct wg_blio_sync_s wg_blio_sync_t;

typedef struct
{
	/* ---- input: filled by the game thread before WG_BlIo_Start, then
	 *      only read by the worker ----------------------------------- */
	char            url[WG_BLIO_URL_MAX];
	char            userAgent[64];
	char            ifNoneMatch[WG_BLIO_ETAG_MAX];  /* "" = send none     */
	char            lastSerial[WG_BL_SERIAL_SIZE];  /* "" = none yet      */
	int             haveList;     /* an enforced list is installed       */
	char            listPath[WG_BLIO_PATH_MAX];     /* banlist.txt        */
	char            serialPath[WG_BLIO_PATH_MAX];   /* banlist.serial     */
	char            dirPath[WG_BLIO_PATH_MAX];      /* .../wolfguard      */
	wg_bl_rootkey_t roots[WG_BLIO_MAX_ROOTS];
	int             nRoots;
	unsigned long   now;          /* Unix time at start (checks use it)  */

	/* ---- output: written by the worker, read by the game thread only
	 *      after WG_BlIo_Done() returned 1 -------------------------- */
	int             result;       /* WG_BLIO_*                           */
	int             httpStatus;   /* 0 when no response was read          */
	char            err[WG_BLIO_ERR_MAX];   /* one line, "" if none       */
	char            etag[WG_BLIO_ETAG_MAX]; /* ETag of a 200/304 answer   */
	char            saveErr[WG_BLIO_ERR_MAX]; /* NEW but not saved: why   */
	char            gotSerial[WG_BL_SERIAL_SIZE]; /* serial of a verified
	                                               * list (any result)   */
	wg_bl_list_t    list;         /* WG_BLIO_NEW: the verified list       */

	/* ---- private ------------------------------------------------- */
	wg_blio_sync_t  *sync;
} wg_blio_job_t;

/* Start the worker for job (inputs filled). Returns 0, or -1 when no
 * thread could be created (job->err says why; nothing to join). */
int WG_BlIo_Start(wg_blio_job_t *job);

/* 1 once the worker has finished (the outputs are then final). Never
 * blocks (a mutex held for a few instructions at most). */
int WG_BlIo_Done(wg_blio_job_t *job);

/* Ask the worker to stop and wait for it; releases the thread state.
 * Safe to call for a finished job (returns at once) and for one that
 * was never started. After it returns the job may be freed. */
void WG_BlIo_Join(wg_blio_job_t *job);

/* Read a whole file (at most max bytes) into a malloc'd buffer.
 * Returns 0 (buf/len set; caller frees), 1 when the file does not
 * exist, -1 on any other error (too large, unreadable). */
int WG_BlIo_ReadFile(const char *path, size_t max, char **buf, size_t *len);

/* Read the persisted last accepted serial (one canonical decimal line)
 * into out (size WG_BL_SERIAL_SIZE). "" when absent or malformed. */
void WG_BlIo_ReadSerial(const char *path, char *out);

/* Write data to path atomically (path.tmp + rename) after creating dir
 * if needed. Returns 0, or -1 with err set. Used by the worker. */
int WG_BlIo_WriteAtomic(const char *dir, const char *path, const char *data, size_t len,
                        char *err, size_t errSize);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_BANLIST_IO_H */
