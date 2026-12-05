/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_sha256.h — SHA-256 (FIPS 180-4) and HMAC-SHA-256 (RFC 2104) for
 * the WolfGuard bridge.
 *
 * Why an own implementation: qagame so far only links a SHA-1
 * (vendor/sha-1, used for G_SHA1 and the telemetry GUID pseudonyms).
 * The bridge handshake needs HMAC-SHA-256 (docs/WG_BRIDGE.md) and the
 * lifecycle events carry SHA-256(cl_guid), the same key the website's
 * ban list uses. No new library dependency is allowed for the mod, and
 * the vendored SHA-1 has its own licence, so this is written fresh from
 * the FIPS 180-4 specification. Correctness is pinned by the NIST
 * example vectors and the RFC 4231 HMAC vectors in
 * tests/wolfguard/test_wg_crypto.c (run in CI).
 *
 * Deliberately free of SDK headers (q_shared.h): the file is compiled
 * into qagame AND into the standalone unit test, and only uses plain C
 * types. Not performance-critical: it runs a handful of times per
 * connection (handshake) and once per client connect (GUID hash).
 *
 * C89 (qagame is compiled as C90): no // comments, no stdint.h; a
 * 32-bit unsigned type is selected below.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_SHA256_H
#define VANGUARD_GAME_WOLFGUARD_WG_SHA256_H

#include <stddef.h>   /* size_t */

/* unsigned int is 32 bits on every platform the mod ships for (Linux,
 * Windows, macOS; ILP32 and LP64/LLP64). The implementation masks with
 * 0xffffffff anyway, so a wider int would still compute correctly. */
typedef unsigned int wg_u32_t;

#define WG_SHA256_BLOCK  64   /* bytes per compression block, HMAC pad width */
#define WG_SHA256_DIGEST 32   /* bytes of output */

/* Streaming state. Callers treat it as opaque. */
typedef struct
{
	wg_u32_t      h[8];       /* chaining value H0..H7                    */
	wg_u32_t      lenLo;      /* total message length in bytes, low word  */
	wg_u32_t      lenHi;      /* high word (messages >= 4 GiB, for form)  */
	unsigned char buf[WG_SHA256_BLOCK]; /* partial block not yet compressed */
	int           bufLen;     /* bytes used in buf                        */
} wg_sha256_t;

void WG_Sha256_Init(wg_sha256_t *s);
void WG_Sha256_Update(wg_sha256_t *s, const void *data, size_t len);
void WG_Sha256_Final(wg_sha256_t *s, unsigned char out[WG_SHA256_DIGEST]);

/* One-shot convenience. */
void WG_Sha256(const void *data, size_t len, unsigned char out[WG_SHA256_DIGEST]);

/* HMAC-SHA-256 over the concatenation of up to three message parts
 * (any part may be NULL with length 0). The bridge MACs
 * label || agent nonce || mod nonce, so three parts avoid building the
 * message in a temporary buffer. Keys longer than one block are hashed
 * first, as RFC 2104 requires. */
void WG_HmacSha256(const unsigned char *key, size_t keyLen,
                   const void *m1, size_t l1,
                   const void *m2, size_t l2,
                   const void *m3, size_t l3,
                   unsigned char out[WG_SHA256_DIGEST]);

/* Compare two byte strings of equal length without an early exit, so
 * the time taken does not reveal how many leading bytes matched (a
 * timing side channel would let a local attacker guess a MAC byte by
 * byte). Returns 1 when equal, 0 otherwise. */
int WG_ConstTimeEqual(const unsigned char *a, const unsigned char *b, size_t len);

/* Lower-case hex encoding: writes 2*len characters plus a terminating
 * NUL into out (which must hold 2*len+1 bytes). */
void WG_HexEncode(const unsigned char *in, size_t len, char *out);

/* Strict hex decoding of exactly 2*outLen characters (upper or lower
 * case). Returns 0 on success, -1 on a wrong length or a non-hex
 * character (out is then unspecified). */
int WG_HexDecode(const char *in, size_t inLen, unsigned char *out, size_t outLen);

/* guid_sha256: SHA-256 of a cl_guid as 64 lower-case hex characters
 * plus NUL (out must hold 65 bytes). This is THE definition of the
 * guid_sha256 value that WolfGuard and the website use as a player key
 * (bridge lifecycle events, ban list, deny cache, and since v0.9.x the
 * vg_link serverinfo key): the hash runs over the raw cl_guid bytes
 * exactly as the game stores them in pers.cl_guid (at most 32
 * characters), WITHOUT any normalisation — no case folding, no
 * trimming. Changing that would change every player's key on the
 * website, so it is kept in one place: wg_bridge.c (wgb_GuidHash) and
 * g_vg_link_core.c both call this.
 * Returns 0, or -1 for an empty GUID (bots, broken clients); out is
 * then the empty string. */
int WG_GuidSha256Hex(const char *guid, char out[65]);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_SHA256_H */
