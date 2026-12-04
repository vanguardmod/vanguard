/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_bridge_proto.c — framing and key/value encoding of the WolfGuard
 * bridge (see wg_bridge_proto.h and docs/WG_BRIDGE.md).
 *
 * Everything that reads peer data here is written defensively: lengths
 * are checked before every copy, nothing is NUL-terminated in place
 * (the receive buffer is not ours to modify), and a malformed line is
 * skipped rather than half-parsed. The peer is authenticated, but a
 * buggy agent must still never be able to crash the game server.
 */

#include <string.h>   /* memcpy, strlen */

#include "wg_bridge_proto.h"

/* ------------------------------------------------------------------ */
/* Encoding                                                           */
/* ------------------------------------------------------------------ */

void WGB_FrameBegin(wgb_frame_t *f, unsigned char *buf, size_t cap)
{
	f->buf      = buf;
	f->cap      = cap > WGB_MAX_FRAME ? WGB_MAX_FRAME : cap;
	f->len      = WGB_HDR_SIZE;   /* header is filled in by Finish */
	f->overflow = (cap < WGB_HDR_SIZE) ? 1 : 0;
}

/* Append raw bytes, or flag the frame as overflowed. */
static void wgb_Put(wgb_frame_t *f, const char *s, size_t n)
{
	if (f->overflow)
	{
		return;
	}
	if (f->len + n > f->cap)
	{
		f->overflow = 1;
		return;
	}
	memcpy(f->buf + f->len, s, n);
	f->len += n;
}

void WGB_FrameStr(wgb_frame_t *f, const char *key, const char *value)
{
	size_t klen, vlen, i;

	if (f->overflow || !key)
	{
		return;
	}
	klen = strlen(key);
	vlen = value ? strlen(value) : 0;
	if (vlen > WGB_MAX_VALUE)
	{
		vlen = WGB_MAX_VALUE;
	}
	/* key + '=' + value + '\n' must fit as a whole: a line is never
	 * written half (a reader would see a truncated value as valid). */
	if (f->len + klen + vlen + 2 > f->cap)
	{
		f->overflow = 1;
		return;
	}
	wgb_Put(f, key, klen);
	wgb_Put(f, "=", 1);
	for (i = 0; i < vlen; i++)
	{
		unsigned char c = (unsigned char)value[i];

		/* Printable ASCII only: a newline would start a forged line in
		 * the payload, other control bytes could confuse consoles that
		 * print values. */
		f->buf[f->len++] = (c >= 0x20 && c <= 0x7e) ? c : '?';
	}
	wgb_Put(f, "\n", 1);
}

void WGB_FrameInt(wgb_frame_t *f, const char *key, long value)
{
	char          tmp[24];
	int           n = 0, neg = 0, i;
	char          out[24];
	unsigned long u;

	/* Own conversion instead of sprintf: no locale, no libc variance,
	 * and LONG_MIN is handled through the unsigned negation. */
	if (value < 0)
	{
		neg = 1;
		u   = (unsigned long)(-(value + 1)) + 1UL;
	}
	else
	{
		u = (unsigned long)value;
	}
	do
	{
		tmp[n++] = (char)('0' + (int)(u % 10UL));
		u       /= 10UL;
	}
	while (u && n < (int)sizeof(tmp));
	i = 0;
	if (neg)
	{
		out[i++] = '-';
	}
	while (n > 0)
	{
		out[i++] = tmp[--n];
	}
	out[i] = '\0';
	WGB_FrameStr(f, key, out);
}

void WGB_FrameFloat(wgb_frame_t *f, const char *key, float value, int decimals)
{
	char   out[48];
	long   scale = 1, whole, frac, scaled;
	double v     = (double)value;
	int    i, neg = 0, pos;
	char   digits[16];
	int    nd;

	/* printf("%f") would honour LC_NUMERIC (a decimal comma on some
	 * hosts) and could print "nan"/"inf"; the agent must always get a
	 * plain dot-decimal number. NaN and infinities become 0. */
	if (decimals < 0)
	{
		decimals = 0;
	}
	if (decimals > 6)
	{
		decimals = 6;
	}
	for (i = 0; i < decimals; i++)
	{
		scale *= 10;
	}
	if (v != v || v > 1e9 || v < -1e9)
	{
		v = 0.0;
	}
	if (v < 0)
	{
		neg = 1;
		v   = -v;
	}
	scaled = (long)(v * (double)scale + 0.5);
	whole  = scaled / scale;
	frac   = scaled % scale;

	pos = 0;
	if (neg && scaled != 0)
	{
		out[pos++] = '-';
	}
	/* integer part */
	nd = 0;
	do
	{
		digits[nd++] = (char)('0' + (int)(whole % 10));
		whole       /= 10;
	}
	while (whole && nd < (int)sizeof(digits));
	while (nd > 0)
	{
		out[pos++] = digits[--nd];
	}
	if (decimals > 0)
	{
		out[pos++] = '.';
		for (i = decimals - 1; i >= 0; i--)
		{
			digits[i] = (char)('0' + (int)(frac % 10));
			frac     /= 10;
		}
		for (i = 0; i < decimals; i++)
		{
			out[pos++] = digits[i];
		}
	}
	out[pos] = '\0';
	WGB_FrameStr(f, key, out);
}

size_t WGB_FrameFinish(wgb_frame_t *f, int type)
{
	size_t plen;

	if (f->overflow || f->len > WGB_MAX_FRAME || f->len < WGB_HDR_SIZE)
	{
		return 0;
	}
	plen      = f->len - WGB_HDR_SIZE;
	f->buf[0] = (unsigned char)((plen >> 24) & 0xff);
	f->buf[1] = (unsigned char)((plen >> 16) & 0xff);
	f->buf[2] = (unsigned char)((plen >> 8) & 0xff);
	f->buf[3] = (unsigned char)(plen & 0xff);
	f->buf[4] = (unsigned char)((type >> 8) & 0xff);
	f->buf[5] = (unsigned char)(type & 0xff);
	return f->len;
}

/* ------------------------------------------------------------------ */
/* Decoding                                                           */
/* ------------------------------------------------------------------ */

int WGB_FramePeek(const unsigned char *buf, size_t avail, int *type,
                  const unsigned char **payload, size_t *payloadLen, size_t *frameLen)
{
	unsigned long plen;

	if (avail < WGB_HDR_SIZE)
	{
		return 0;
	}
	plen = ((unsigned long)buf[0] << 24) | ((unsigned long)buf[1] << 16)
	       | ((unsigned long)buf[2] << 8) | (unsigned long)buf[3];
	/* Check the claimed length BEFORE waiting for it: a peer announcing
	 * 4 GiB must be dropped at once, not buffered for. */
	if (plen > WGB_MAX_PAYLOAD)
	{
		return -1;
	}
	if (avail < WGB_HDR_SIZE + (size_t)plen)
	{
		return 0;
	}
	*type       = (int)(((unsigned int)buf[4] << 8) | (unsigned int)buf[5]);
	*payload    = buf + WGB_HDR_SIZE;
	*payloadLen = (size_t)plen;
	*frameLen   = WGB_HDR_SIZE + (size_t)plen;
	return 1;
}

/* Is c allowed in a key? */
static int wgb_KeyChar(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

int WGB_KvNext(const unsigned char *payload, size_t len, size_t *pos, const char *key,
               char *out, size_t outSize)
{
	size_t klen = strlen(key);
	size_t p    = *pos;

	if (outSize > 0)
	{
		out[0] = '\0';
	}

	while (p < len)
	{
		size_t lineStart = p, lineEnd, eq, i, vlen, n;
		int    ok        = 1;

		/* Find the end of this line (or of the payload: a last line
		 * without '\n' is accepted). */
		lineEnd = lineStart;
		while (lineEnd < len && payload[lineEnd] != '\n')
		{
			lineEnd++;
		}
		p = (lineEnd < len) ? lineEnd + 1 : len;

		/* Key: [a-z0-9_]{1,WGB_MAX_KEY} followed by '='. */
		eq = lineStart;
		while (eq < lineEnd && payload[eq] != '=')
		{
			if (!wgb_KeyChar(payload[eq]) || eq - lineStart >= WGB_MAX_KEY)
			{
				ok = 0;
				break;
			}
			eq++;
		}
		if (!ok || eq >= lineEnd || eq == lineStart)
		{
			continue;  /* malformed line: skip, never trust */
		}
		if (eq - lineStart != klen || memcmp(payload + lineStart, key, klen) != 0)
		{
			continue;
		}

		/* Value: copy up to outSize-1 bytes; a trailing '\r' (agent
		 * written on Windows) is dropped. */
		vlen = lineEnd - (eq + 1);
		if (vlen > 0 && payload[eq + vlen] == '\r')
		{
			vlen--;
		}
		n = vlen;
		if (outSize == 0)
		{
			*pos = p;
			return (int)vlen;
		}
		if (n > outSize - 1)
		{
			n = outSize - 1;
		}
		for (i = 0; i < n; i++)
		{
			unsigned char c = payload[eq + 1 + i];

			out[i] = (char)((c >= 0x20 && c <= 0x7e) ? c : '?');
		}
		out[n] = '\0';
		*pos   = p;
		return (int)n;
	}
	*pos = len;
	return -1;
}

int WGB_KvGet(const unsigned char *payload, size_t len, const char *key,
              char *out, size_t outSize)
{
	size_t pos = 0;

	return WGB_KvNext(payload, len, &pos, key, out, outSize);
}

int WGB_ParseInt(const char *s, long min, long max, long *out)
{
	long v   = 0;
	int  neg = 0, digits = 0;

	if (!s || !*s)
	{
		return -1;
	}
	if (*s == '-')
	{
		neg = 1;
		s++;
	}
	while (*s)
	{
		if (*s < '0' || *s > '9')
		{
			return -1;
		}
		/* Overflow guard: limits here are small (slots, tiers, unix
		 * times), so refusing anything above ~2^31 is enough and keeps
		 * the check portable for 32-bit long (214748363 * 10 + 9 still
		 * fits into 2^31 - 1). */
		if (v > 214748363L)
		{
			return -1;
		}
		v = v * 10 + (*s - '0');
		digits++;
		s++;
	}
	if (!digits)
	{
		return -1;
	}
	if (neg)
	{
		v = -v;
	}
	if (v < min || v > max)
	{
		return -1;
	}
	*out = v;
	return 0;
}
