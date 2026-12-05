/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_banlist.c — parser, verifier and lookup of the signed global
 * WolfGuard ban list. Contract, key model and rationale: wg_banlist.h.
 *
 * Structure of WG_Bl_Parse: one pass over the bytes with a line cursor
 * (bl_cursor_t). Every header line is matched by its exact key and a
 * single blank; every value goes through a strict field parser. Only
 * after the whole file has been parsed (and the sig line found as the
 * very last line) is any cryptography done, so a malformed file is
 * rejected cheaply and the signature check always sees exactly the
 * bytes the contract names.
 */

#include <stdlib.h>
#include <string.h>

#include "wg_banlist.h"
#include "wg_ed25519.h"
#include "wg_sha256.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* Copy a message into the caller's error buffer (may be NULL). */
static void bl_Err(char *err, size_t errSize, const char *msg)
{
	size_t n;

	if (!err || !errSize)
	{
		return;
	}
	n = strlen(msg);
	if (n >= errSize)
	{
		n = errSize - 1;
	}
	memcpy(err, msg, n);
	err[n] = '\0';
}

/* Same, with " (line N)" appended so a broken website output can be
 * found quickly. N is 1-based. */
static void bl_ErrLine(char *err, size_t errSize, const char *msg, unsigned long line)
{
	char   num[16];
	char   tmp[160];
	int    i = 0, j;
	size_t n;

	do
	{
		num[i++] = (char)('0' + (int)(line % 10));
		line    /= 10;
	}
	while (line && i < 15);
	n = strlen(msg);
	if (n > sizeof(tmp) - 32)
	{
		n = sizeof(tmp) - 32;
	}
	memcpy(tmp, msg, n);
	memcpy(tmp + n, " (line ", 7);
	n += 7;
	for (j = i - 1; j >= 0; j--)
	{
		tmp[n++] = num[j];
	}
	tmp[n++] = ')';
	tmp[n]   = '\0';
	bl_Err(err, errSize, tmp);
}

/* Line cursor: [pos, end) is what is left of the file; line counts
 * lines for error messages. */
typedef struct
{
	const char    *p;
	const char    *end;
	unsigned long line;
} bl_cursor_t;

/* Take the next line WITHOUT its LF into *s / *n. Returns 0, or -1 when
 * no complete line (terminated by LF) is left: the contract requires
 * the final LF, so a file cut in the middle of a line is malformed.
 * A CR anywhere is rejected later by the field parsers (it is not a
 * valid character in any field). */
static int bl_NextLine(bl_cursor_t *c, const char **s, size_t *n)
{
	const char *lf;

	if (c->p >= c->end)
	{
		return -1;
	}
	lf = (const char *)memchr(c->p, '\n', (size_t)(c->end - c->p));
	if (!lf)
	{
		return -1;
	}
	*s    = c->p;
	*n    = (size_t)(lf - c->p);
	c->p  = lf + 1;
	c->line++;
	return 0;
}

/* Header line "<key> <value>": checks the key and the single blank and
 * returns the value in *v / *vn. Returns 0, or -1 (wrong/missing key —
 * the contract fixes the order, so there is no searching). */
static int bl_KeyLine(bl_cursor_t *c, const char *key, const char **v, size_t *vn)
{
	const char *s;
	size_t     n, k = strlen(key);

	if (bl_NextLine(c, &s, &n) != 0 || n < k + 2 || memcmp(s, key, k) != 0 || s[k] != ' ')
	{
		return -1;
	}
	*v  = s + k + 1;
	*vn = n - k - 1;
	return 0;
}

/* Strict decimal digits: 1.. maxDigits, no leading zero unless the
 * value is "0". */
static int bl_Digits(const char *s, size_t n, size_t maxDigits)
{
	size_t i;

	if (n == 0 || n > maxDigits || (n > 1 && s[0] == '0'))
	{
		return 0;
	}
	for (i = 0; i < n; i++)
	{
		if (s[i] < '0' || s[i] > '9')
		{
			return 0;
		}
	}
	return 1;
}

/* Strict decimal up to 4294967295 into an unsigned long (which has at
 * least 32 bits everywhere). Unix times in the contract fit until the
 * year 2106; anything larger is refused rather than wrapped. */
static int bl_Ulong(const char *s, size_t n, unsigned long *out)
{
	unsigned long v = 0;
	size_t        i;

	if (!bl_Digits(s, n, 10) || (n == 10 && memcmp(s, "4294967295", 10) > 0))
	{
		return -1;
	}
	for (i = 0; i < n; i++)
	{
		v = v * 10UL + (unsigned long)(s[i] - '0');
	}
	*out = v;
	return 0;
}

/* 1 if s[0..n) are lower-case hex digits only. The contract spells
 * hashes and the keyid in lower case; WG_HexDecode would also accept
 * upper case, so this test comes first (one spelling per value). */
static int bl_LowerHex(const char *s, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
	{
		if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
		{
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Base64 (RFC 4648 standard alphabet, padded)                         */
/* ------------------------------------------------------------------ */

static const char bl_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* Value of a base64 character, -1 for anything else (incl. '='). */
static int bl_B64Val(char ch)
{
	if (ch >= 'A' && ch <= 'Z')
	{
		return ch - 'A';
	}
	if (ch >= 'a' && ch <= 'z')
	{
		return ch - 'a' + 26;
	}
	if (ch >= '0' && ch <= '9')
	{
		return ch - '0' + 52;
	}
	if (ch == '+')
	{
		return 62;
	}
	if (ch == '/')
	{
		return 63;
	}
	return -1;
}

int WG_Bl_B64Decode(const char *in, size_t inLen, unsigned char *out, size_t outLen)
{
	size_t groups = (outLen + 2) / 3;
	size_t pad    = groups * 3 - outLen;   /* 0, 1 or 2 '=' at the end */
	size_t i, o = 0;

	if (!in || inLen != groups * 4)
	{
		return -1;
	}
	for (i = 0; i < inLen; i += 4)
	{
		int           v[4], k;
		unsigned long w;
		int           last = (i + 4 == inLen);

		for (k = 0; k < 4; k++)
		{
			/* '=' only in the last group, only in the pad positions. */
			if (last && k >= 4 - (int)pad)
			{
				if (in[i + (size_t)k] != '=')
				{
					return -1;
				}
				v[k] = 0;
				continue;
			}
			v[k] = bl_B64Val(in[i + (size_t)k]);
			if (v[k] < 0)
			{
				return -1;
			}
		}
		w = ((unsigned long)v[0] << 18) | ((unsigned long)v[1] << 12) | ((unsigned long)v[2] << 6)
		    | (unsigned long)v[3];
		/* Canonical form: the bits a padded group does not use must be
		 * zero, otherwise two spellings would decode to the same bytes
		 * (and a signature check could be fed a "different" text). */
		if (last && pad == 1 && (w & 0xffUL) != 0)
		{
			return -1;
		}
		if (last && pad == 2 && (w & 0xffffUL) != 0)
		{
			return -1;
		}
		out[o++] = (unsigned char)((w >> 16) & 0xff);
		if (o < outLen)
		{
			out[o++] = (unsigned char)((w >> 8) & 0xff);
		}
		if (o < outLen)
		{
			out[o++] = (unsigned char)(w & 0xff);
		}
	}
	return 0;
}

void WG_Bl_B64Encode(const unsigned char *in, size_t len, char *out)
{
	size_t i, o = 0;

	for (i = 0; i < len; i += 3)
	{
		unsigned long w = (unsigned long)in[i] << 16;
		size_t        rem = len - i;

		if (rem > 1)
		{
			w |= (unsigned long)in[i + 1] << 8;
		}
		if (rem > 2)
		{
			w |= (unsigned long)in[i + 2];
		}
		out[o++] = bl_b64[(w >> 18) & 63];
		out[o++] = bl_b64[(w >> 12) & 63];
		out[o++] = rem > 1 ? bl_b64[(w >> 6) & 63] : '=';
		out[o++] = rem > 2 ? bl_b64[w & 63] : '=';
	}
	out[o] = '\0';
}

/* ------------------------------------------------------------------ */
/* Key id, certificate message, serials                                */
/* ------------------------------------------------------------------ */

void WG_Bl_KeyId(const unsigned char pub[32], char out[17])
{
	unsigned char h[WG_SHA256_DIGEST];

	WG_Sha256(pub, 32, h);
	WG_HexEncode(h, 8, out);
}

size_t WG_Bl_CertMessage(const char *keyId, const char *keyPubB64, unsigned long notAfter,
                         char *out, size_t size)
{
	char   num[16];
	int    i = 0;
	size_t n = 0, a = strlen(keyId), b = strlen(keyPubB64);

	do
	{
		num[i++]  = (char)('0' + (int)(notAfter % 10));
		notAfter /= 10;
	}
	while (notAfter && i < 15);
	if (9 + a + 1 + b + 1 + (size_t)i + 1 > size)
	{
		return 0;
	}
	memcpy(out, "VGBLKEY1|", 9);
	n = 9;
	memcpy(out + n, keyId, a);
	n         += a;
	out[n++]   = '|';
	memcpy(out + n, keyPubB64, b);
	n       += b;
	out[n++] = '|';
	while (i > 0)
	{
		out[n++] = num[--i];
	}
	out[n] = '\0';
	return n;
}

int WG_Bl_ValidSerial(const char *s)
{
	size_t n;

	if (!s)
	{
		return 0;
	}
	n = strlen(s);
	return bl_Digits(s, n, 20) && !(n == 20 && strcmp(s, "18446744073709551615") > 0);
}

int WG_Bl_SerialCmp(const char *a, const char *b)
{
	size_t na = strlen(a), nb = strlen(b);

	/* Canonical decimals: the longer one is the bigger number; "" (no
	 * list) has length 0 and is therefore smaller than every serial. */
	if (na != nb)
	{
		return na < nb ? -1 : 1;
	}
	return strcmp(a, b);
}

/* ------------------------------------------------------------------ */
/* List life cycle and lookup                                          */
/* ------------------------------------------------------------------ */

void WG_Bl_Init(wg_bl_list_t *l)
{
	memset(l, 0, sizeof(*l));
}

void WG_Bl_Free(wg_bl_list_t *l)
{
	if (l->e)
	{
		free(l->e);
	}
	memset(l, 0, sizeof(*l));
}

void WG_Bl_Move(wg_bl_list_t *dst, wg_bl_list_t *src)
{
	WG_Bl_Free(dst);
	*dst = *src;
	memset(src, 0, sizeof(*src));
}

int WG_Bl_Active(const wg_bl_list_t *l, unsigned long now)
{
	return l->serial[0] && now < l->expires;
}

const wg_bl_entry_t *WG_Bl_Find(const wg_bl_list_t *l, const unsigned char hash[32],
                                unsigned long now)
{
	unsigned long lo = 0, hi;

	if (!WG_Bl_Active(l, now) || !l->e)
	{
		return NULL;
	}
	hi = l->n;
	while (lo < hi)
	{
		unsigned long mid = lo + (hi - lo) / 2;
		int           c   = memcmp(l->e[mid].hash, hash, 32);

		if (c == 0)
		{
			const wg_bl_entry_t *e = &l->e[mid];

			/* An entry past its end no longer bans (until 0 = no end). */
			return (e->until != 0 && e->until <= now) ? NULL : e;
		}
		if (c < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Parse + verify                                                      */
/* ------------------------------------------------------------------ */

/* One entry line "<64 hex> <WG-XXXX-XXXX> <G|T> <until>". */
static int bl_ParseEntry(const char *s, size_t n, wg_bl_entry_t *e)
{
	const char *u;
	size_t     un;

	/* Fixed layout up to the until field: 64 + 1 + 12 + 1 + 1 + 1. */
	if (n < 81 || s[64] != ' ' || s[77] != ' ' || s[79] != ' ')
	{
		return -1;
	}
	if (!bl_LowerHex(s, 64) || WG_HexDecode(s, 64, e->hash, 32) != 0)
	{
		return -1;
	}
	memcpy(e->banId, s + 65, 12);
	e->banId[12] = '\0';
	if (!WG_Msg_ValidBanId(e->banId))
	{
		return -1;
	}
	if (s[78] != WG_BL_TIER_GLOBAL && s[78] != WG_BL_TIER_TEMP)
	{
		return -1;
	}
	e->tier = s[78];
	u       = s + 80;
	un      = n - 80;
	if (bl_Ulong(u, un, &e->until) != 0)
	{
		return -1;
	}
	/* A temporary ban always has an end (as in the deny cache). */
	if (e->tier == WG_BL_TIER_TEMP && e->until == 0)
	{
		return -1;
	}
	return 0;
}

int WG_Bl_Parse(const char *buf, size_t len, const wg_bl_rootkey_t *roots, int nRoots,
                unsigned long now, wg_bl_list_t *out, char *err, size_t errSize)
{
	bl_cursor_t   c;
	const char    *v, *keyPubB64, *s;
	size_t        vn, keyPubLen, n, signedLen;
	unsigned long count, i;
	unsigned char keyPub[32], keyCert[64], sig[64];
	char          keyB64z[45], msg[160], expect[17];
	size_t        msgLen;
	wg_bl_list_t  l;
	int           r, ok;

	WG_Bl_Free(out);
	WG_Bl_Init(&l);
	if (!buf || len == 0 || len > WG_BL_MAX_BYTES)
	{
		bl_Err(err, errSize, "list empty or larger than 4 MiB");
		return WG_BL_E_SIZE;
	}
	c.p    = buf;
	c.end  = buf + len;
	c.line = 0;

	/* --- header, exact order ------------------------------------- */
	if (bl_NextLine(&c, &s, &n) != 0 || n != 11 || memcmp(s, "VGBANLIST 1", 11) != 0)
	{
		bl_ErrLine(err, errSize, "not a VGBANLIST 1 file", 1);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "serial", &v, &vn) != 0 || !bl_Digits(v, vn, 20))
	{
		bl_ErrLine(err, errSize, "bad serial", c.line);
		return WG_BL_E_FORMAT;
	}
	memcpy(l.serial, v, vn);
	l.serial[vn] = '\0';
	if (!WG_Bl_ValidSerial(l.serial))
	{
		bl_ErrLine(err, errSize, "serial out of range", c.line);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "issued", &v, &vn) != 0 || bl_Ulong(v, vn, &l.issued) != 0)
	{
		bl_ErrLine(err, errSize, "bad issued", c.line);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "expires", &v, &vn) != 0 || bl_Ulong(v, vn, &l.expires) != 0)
	{
		bl_ErrLine(err, errSize, "bad expires", c.line);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "keyid", &v, &vn) != 0 || vn != 16 || !bl_LowerHex(v, 16))
	{
		bl_ErrLine(err, errSize, "bad keyid", c.line);
		return WG_BL_E_FORMAT;
	}
	memcpy(l.keyId, v, 16);
	l.keyId[16] = '\0';
	if (bl_KeyLine(&c, "keypub", &keyPubB64, &keyPubLen) != 0
	    || WG_Bl_B64Decode(keyPubB64, keyPubLen, keyPub, 32) != 0)
	{
		bl_ErrLine(err, errSize, "bad keypub", c.line);
		return WG_BL_E_FORMAT;
	}
	memcpy(keyB64z, keyPubB64, 44);   /* 44 = exact length checked above */
	keyB64z[44] = '\0';
	if (bl_KeyLine(&c, "keynotafter", &v, &vn) != 0 || bl_Ulong(v, vn, &l.keyNotAfter) != 0)
	{
		bl_ErrLine(err, errSize, "bad keynotafter", c.line);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "keycert", &v, &vn) != 0 || WG_Bl_B64Decode(v, vn, keyCert, 64) != 0)
	{
		bl_ErrLine(err, errSize, "bad keycert", c.line);
		return WG_BL_E_FORMAT;
	}
	if (bl_KeyLine(&c, "count", &v, &vn) != 0 || bl_Ulong(v, vn, &count) != 0)
	{
		bl_ErrLine(err, errSize, "bad count", c.line);
		return WG_BL_E_FORMAT;
	}
	if (count > WG_BL_MAX_ENTRIES)
	{
		bl_ErrLine(err, errSize, "count above 200000", c.line);
		return WG_BL_E_FORMAT;
	}
	/* A cheap plausibility test before allocating: every entry line is
	 * at least 82 bytes, so a count the remaining bytes cannot hold is
	 * rejected without allocating count * sizeof(entry). */
	if ((unsigned long)(c.end - c.p) / 82UL < count)
	{
		bl_ErrLine(err, errSize, "count larger than the file", c.line);
		return WG_BL_E_FORMAT;
	}

	/* --- entries --------------------------------------------------- */
	if (count > 0)
	{
		l.e = (wg_bl_entry_t *)malloc((size_t)count * sizeof(wg_bl_entry_t));
		if (!l.e)
		{
			bl_Err(err, errSize, "out of memory for the entry table");
			return WG_BL_E_NOMEM;
		}
	}
	for (i = 0; i < count; i++)
	{
		if (bl_NextLine(&c, &s, &n) != 0 || bl_ParseEntry(s, n, &l.e[i]) != 0)
		{
			bl_ErrLine(err, errSize, "malformed entry", c.line);
			WG_Bl_Free(&l);
			return WG_BL_E_FORMAT;
		}
		/* Strictly ascending = sorted and free of duplicates, which is
		 * what makes the binary search in WG_Bl_Find correct. */
		if (i > 0 && memcmp(l.e[i - 1].hash, l.e[i].hash, 32) >= 0)
		{
			bl_ErrLine(err, errSize, "entries not sorted or duplicate", c.line);
			WG_Bl_Free(&l);
			return WG_BL_E_FORMAT;
		}
	}
	l.n = count;

	/* --- signature line: the last line, nothing after it ---------- */
	signedLen = (size_t)(c.p - buf);
	if (bl_KeyLine(&c, "sig", &v, &vn) != 0 || WG_Bl_B64Decode(v, vn, sig, 64) != 0)
	{
		bl_ErrLine(err, errSize, "bad or missing sig line (count mismatch?)", c.line);
		WG_Bl_Free(&l);
		return WG_BL_E_FORMAT;
	}
	if (c.p != c.end)
	{
		bl_ErrLine(err, errSize, "data after the sig line", c.line + 1);
		WG_Bl_Free(&l);
		return WG_BL_E_FORMAT;
	}

	/* --- cryptography, in the contract's order -------------------- */
	msgLen = WG_Bl_CertMessage(l.keyId, keyB64z, l.keyNotAfter, msg, sizeof(msg));
	ok     = 0;
	for (r = 0; r < nRoots && !ok; r++)
	{
		if (msgLen && crypto_ed25519_check(keyCert, roots[r].pub, (const unsigned char *)msg,
		                                   msgLen) == 0)
		{
			ok = 1;
		}
	}
	if (!ok)
	{
		bl_Err(err, errSize, "banlist key not certified by a trusted root key");
		WG_Bl_Free(&l);
		return WG_BL_E_KEYCERT;
	}
	if (l.keyNotAfter <= now)
	{
		bl_Err(err, errSize, "banlist key expired (keynotafter)");
		WG_Bl_Free(&l);
		return WG_BL_E_KEYEXPIRED;
	}
	WG_Bl_KeyId(keyPub, expect);
	if (strcmp(expect, l.keyId) != 0)
	{
		bl_Err(err, errSize, "keyid does not match keypub");
		WG_Bl_Free(&l);
		return WG_BL_E_KEYID;
	}
	if (crypto_ed25519_check(sig, keyPub, (const unsigned char *)buf, signedLen) != 0)
	{
		bl_Err(err, errSize, "list signature invalid");
		WG_Bl_Free(&l);
		return WG_BL_E_SIG;
	}
	if (l.issued > now + WG_BL_ISSUED_SKEW)
	{
		bl_Err(err, errSize, "list issued in the future (check the server clock)");
		WG_Bl_Free(&l);
		return WG_BL_E_FUTURE;
	}
	if (l.expires <= now)
	{
		/* Keep the header so the caller can name the list it refuses. */
		free(l.e);
		l.e = NULL;
		l.n = 0;
		*out = l;
		bl_Err(err, errSize, "list expired");
		return WG_BL_E_EXPIRED;
	}
	*out = l;
	return WG_BL_OK;
}
