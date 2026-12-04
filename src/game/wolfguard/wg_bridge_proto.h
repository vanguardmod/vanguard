/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_bridge_proto.h — wire format of the WolfGuard bridge (framing and
 * key/value payloads). The normative description is the public
 * docs/WG_BRIDGE.md; keep both in sync and bump WGB_PROTO_VERSION for
 * any incompatible change.
 *
 * Kept free of SDK headers and of any I/O so it can be compiled into
 * qagame AND into the standalone unit test (tests/wolfguard/), and so
 * a third-party agent author can read the whole wire format in one
 * place.
 *
 * Frame:   [length: u32 big-endian][type: u16 big-endian][payload]
 *          length counts the payload only. 6 + length <= WGB_MAX_FRAME.
 * Payload: zero or more lines "key=value\n". Keys are [a-z0-9_]+, at
 *          most WGB_MAX_KEY bytes; values are printable ASCII without
 *          CR/LF. A key may repeat (lists, e.g. classes in subscribe).
 *          Unknown keys are ignored; unknown frame types are ignored.
 *
 * Why text key/value lines instead of binary structs or JSON: every
 * field is self-describing (new fields never break an old reader), an
 * agent in any language needs no schema compiler, a test agent can
 * print events as they arrive, and the parser in qagame stays a few
 * dozen lines with no recursion — unlike a JSON parser, which would be
 * attack surface in the game process. The volume is small (hot events
 * are per second or per shot, raw usercmds only on subscription).
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_PROTO_H
#define VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_PROTO_H

#include <stddef.h>   /* size_t */

/* Protocol version carried in hello/auth. 1 = this file. */
#define WGB_PROTO_VERSION 1

/* Hard limits, enforced on both sides (docs/WG_BRIDGE.md, Limits). */
#define WGB_HDR_SIZE   6                       /* u32 length + u16 type   */
#define WGB_MAX_FRAME  65536                   /* header + payload        */
#define WGB_MAX_PAYLOAD (WGB_MAX_FRAME - WGB_HDR_SIZE)
#define WGB_MAX_KEY    32                      /* bytes per key           */
#define WGB_MAX_VALUE  1024                    /* bytes per value         */

/* Handshake nonces: 32 random bytes, sent as 64 hex characters. */
#define WGB_NONCE_BYTES 32

/* Frame types. 0x00-0x0f handshake/control, 0x10-0x3f mod -> agent,
 * 0x40-0x6f agent -> mod. A receiver ignores a type it does not know
 * (forward compatibility), except during the handshake, where only the
 * handshake types are valid. */
#define WGB_T_HELLO          0x01  /* agent -> mod: proto, nonce, agent    */
#define WGB_T_AUTH           0x02  /* mod -> agent: proto, nonce, mac, mod */
#define WGB_T_AUTH_OK        0x03  /* agent -> mod: mac                    */
#define WGB_T_ERROR          0x04  /* either: reason, then close           */
#define WGB_T_PING           0x05  /* either: keepalive, answered by PONG  */
#define WGB_T_PONG           0x06

#define WGB_T_SERVER         0x10  /* map start / (re)connect snapshot     */
#define WGB_T_CLIENT_CONNECT 0x11
#define WGB_T_CLIENT_BEGIN   0x12
#define WGB_T_CLIENT_USERINFO 0x13
#define WGB_T_CLIENT_DISCONNECT 0x14
#define WGB_T_CHECK          0x15  /* usercmd plausibility finding         */
#define WGB_T_AIM            0x16  /* per-second aim summary (hot)         */
#define WGB_T_FIRE           0x17  /* one shot (hot)                       */
#define WGB_T_DAMAGE         0x18  /* one hit (hot)                        */
#define WGB_T_CMD            0x19  /* sampled raw usercmd (hot, opt-in)    */
#define WGB_T_CONSOLE        0x1a  /* forwarded wg_* console command       */
#define WGB_T_ACT_RESULT     0x1b  /* outcome of an act                    */
#define WGB_T_STATS          0x1c  /* bridge counters, every 10 s          */
#define WGB_T_MAP_END        0x1d  /* map/module shutdown, then close      */
#define WGB_T_CLIENT_REJECTED 0x1e /* v0.9.0: refused at connect by the
                                    * deny cache (never got a session)   */
#define WGB_T_DENY_ACK       0x1f  /* v0.9.0: outcome of a deny_sync       */

#define WGB_T_SUBSCRIBE      0x40
#define WGB_T_ACT            0x41
#define WGB_T_DENY_SYNC      0x42
#define WGB_T_STATUS         0x43
#define WGB_T_LOG            0x44
#define WGB_T_CONSOLE_REPLY  0x45

/* ------------------------------------------------------------------ */
/* Encoding                                                           */
/* ------------------------------------------------------------------ */

/* A frame under construction in a caller-supplied buffer (normally
 * WGB_MAX_FRAME bytes). The header is written by WGB_FrameFinish. */
typedef struct
{
	unsigned char *buf;
	size_t        cap;      /* size of buf                                */
	size_t        len;      /* bytes used, including the 6 header bytes   */
	int           overflow; /* a field did not fit: frame is invalid      */
} wgb_frame_t;

void WGB_FrameBegin(wgb_frame_t *f, unsigned char *buf, size_t cap);

/* Append "key=value\n". The value is sanitised: bytes outside printable
 * ASCII (0x20-0x7e) become '?', and it is cut at WGB_MAX_VALUE. NULL is
 * written as the empty string. Sets overflow instead of writing past
 * cap. */
void WGB_FrameStr(wgb_frame_t *f, const char *key, const char *value);
void WGB_FrameInt(wgb_frame_t *f, const char *key, long value);
/* Fixed-point float with a given number of decimals (no locale
 * dependence, no exponent notation: easy to parse everywhere). */
void WGB_FrameFloat(wgb_frame_t *f, const char *key, float value, int decimals);

/* Write the header. Returns the total frame length (header + payload),
 * or 0 when the frame overflowed or exceeds WGB_MAX_FRAME. */
size_t WGB_FrameFinish(wgb_frame_t *f, int type);

/* ------------------------------------------------------------------ */
/* Decoding                                                           */
/* ------------------------------------------------------------------ */

/* Inspect the start of a receive buffer. Returns:
 *   1  a complete frame is present: *type, *payload, *payloadLen and
 *      *frameLen (bytes to consume) are set;
 *   0  more bytes are needed;
 *  -1  protocol violation (length above the limit): drop the peer. */
int WGB_FramePeek(const unsigned char *buf, size_t avail, int *type,
                  const unsigned char **payload, size_t *payloadLen, size_t *frameLen);

/* Look up the first value of key in a payload and copy it into out
 * (always NUL-terminated). Returns the value length, or -1 when the key
 * is absent. Lines that are malformed (no '=', bad key characters,
 * over-long key) are skipped, never trusted. Values are copied
 * verbatim up to outSize-1; callers re-validate what they use. */
int WGB_KvGet(const unsigned char *payload, size_t len, const char *key,
              char *out, size_t outSize);

/* Iterate over every occurrence of key: *pos starts at 0 and is
 * advanced past the returned line. Same return values as WGB_KvGet. */
int WGB_KvNext(const unsigned char *payload, size_t len, size_t *pos, const char *key,
               char *out, size_t outSize);

/* Strict decimal integer parse of a whole string (optional leading
 * '-'), within [min, max]. Returns 0 and sets *out on success, -1 for
 * anything else (empty, junk, overflow, out of range). */
int WGB_ParseInt(const char *s, long min, long max, long *out);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_BRIDGE_PROTO_H */
