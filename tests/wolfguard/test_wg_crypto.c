/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_wg_crypto.c — unit tests for the WolfGuard bridge's in-tree
 * SHA-256 / HMAC-SHA-256 (wg_sha256.c) and wire codec
 * (wg_bridge_proto.c). Standalone: both files are SDK-free, so this
 * compiles with a plain C compiler, no game build needed:
 *
 *   cc -std=c90 -Isrc/game/wolfguard tests/wolfguard/test_wg_crypto.c \
 *      src/game/wolfguard/wg_sha256.c src/game/wolfguard/wg_bridge_proto.c
 *
 * Run by CI (.github/workflows/ci.yml, job build-linux) and by
 * tests/wolfguard/run_tests.sh. Exit code 0 = all passed.
 *
 * Reference values:
 *   - SHA-256: the FIPS 180-4 / NIST CSRC example messages ("abc", the
 *     448- and 896-bit messages, one million 'a') and the empty string.
 *   - HMAC-SHA-256: all seven test cases of RFC 4231 (test case 5 is
 *     compared truncated to 128 bits, as the RFC specifies).
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "wg_sha256.h"
#include "wg_bridge_proto.h"

static int s_failed, s_passed;

static void check(int ok, const char *what)
{
	if (ok)
	{
		s_passed++;
	}
	else
	{
		s_failed++;
		printf("FAIL: %s\n", what);
	}
}

/* Compare a digest (or its first n bytes) with a hex string. */
static int hexeq(const unsigned char *d, size_t n, const char *hex)
{
	char buf[2 * WG_SHA256_DIGEST + 1];

	WG_HexEncode(d, n, buf);
	return strcmp(buf, hex) == 0;
}

static void test_sha256(void)
{
	unsigned char d[WG_SHA256_DIGEST];
	wg_sha256_t   s;
	unsigned char *mil;
	int           i;

	WG_Sha256("", 0, d);
	check(hexeq(d, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
	      "sha256 empty");
	WG_Sha256("abc", 3, d);
	check(hexeq(d, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
	      "sha256 abc");
	WG_Sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
	check(hexeq(d, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
	      "sha256 448-bit message (padding spills into a second block)");
	WG_Sha256("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
	          "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu", 112, d);
	check(hexeq(d, 32, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"),
	      "sha256 896-bit message");

	/* One million 'a', fed in uneven chunks to exercise the buffering. */
	mil = (unsigned char *)malloc(1000000);
	memset(mil, 'a', 1000000);
	WG_Sha256_Init(&s);
	for (i = 0; i < 1000000; )
	{
		int n = (i % 7) * 13 + 1;

		if (i + n > 1000000)
		{
			n = 1000000 - i;
		}
		WG_Sha256_Update(&s, mil + i, (size_t)n);
		i += n;
	}
	WG_Sha256_Final(&s, d);
	free(mil);
	check(hexeq(d, 32, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"),
	      "sha256 one million 'a' (chunked)");
}

static void test_hmac(void)
{
	unsigned char d[WG_SHA256_DIGEST];
	unsigned char key[131], data[160];
	const char    *long1 = "Test Using Larger Than Block-Size Key - Hash Key First";
	const char    *long2 = "This is a test using a larger than block-size key and a larger "
	                       "than block-size data. The key needs to be hashed before being "
	                       "used by the HMAC algorithm.";
	int           i;

	/* RFC 4231 4.2 */
	memset(key, 0x0b, 20);
	WG_HmacSha256(key, 20, "Hi There", 8, NULL, 0, NULL, 0, d);
	check(hexeq(d, 32, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
	      "hmac rfc4231 tc1");
	/* 4.3 — also split over the three message parts, as the bridge does */
	WG_HmacSha256((const unsigned char *)"Jefe", 4, "what do ya", 10, " want for ", 10,
	              "nothing?", 8, d);
	check(hexeq(d, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
	      "hmac rfc4231 tc2 (three parts)");
	/* 4.4 */
	memset(key, 0xaa, 20);
	memset(data, 0xdd, 50);
	WG_HmacSha256(key, 20, data, 50, NULL, 0, NULL, 0, d);
	check(hexeq(d, 32, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"),
	      "hmac rfc4231 tc3");
	/* 4.5 */
	for (i = 0; i < 25; i++)
	{
		key[i] = (unsigned char)(i + 1);
	}
	memset(data, 0xcd, 50);
	WG_HmacSha256(key, 25, data, 50, NULL, 0, NULL, 0, d);
	check(hexeq(d, 32, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"),
	      "hmac rfc4231 tc4");
	/* 4.6 — truncated to 128 bits */
	memset(key, 0x0c, 20);
	WG_HmacSha256(key, 20, "Test With Truncation", 20, NULL, 0, NULL, 0, d);
	check(hexeq(d, 16, "a3b6167473100ee06e0c796c2955552b"), "hmac rfc4231 tc5 (truncated)");
	/* 4.7 / 4.8 — key longer than a block */
	memset(key, 0xaa, 131);
	WG_HmacSha256(key, 131, long1, strlen(long1), NULL, 0, NULL, 0, d);
	check(hexeq(d, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"),
	      "hmac rfc4231 tc6");
	WG_HmacSha256(key, 131, long2, strlen(long2), NULL, 0, NULL, 0, d);
	check(hexeq(d, 32, "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"),
	      "hmac rfc4231 tc7");
}

static void test_helpers(void)
{
	unsigned char a[4] = { 1, 2, 3, 4 }, b[4] = { 1, 2, 3, 4 }, out[4];

	check(WG_ConstTimeEqual(a, b, 4) == 1, "consttime equal");
	b[3] = 5;
	check(WG_ConstTimeEqual(a, b, 4) == 0, "consttime differs in last byte");
	b[3] = 4;
	b[0] = 0;
	check(WG_ConstTimeEqual(a, b, 4) == 0, "consttime differs in first byte");

	check(WG_HexDecode("0aFf10", 6, out, 3) == 0 && out[0] == 0x0a && out[1] == 0xff
	      && out[2] == 0x10, "hex decode mixed case");
	check(WG_HexDecode("0aF", 3, out, 2) == -1, "hex decode wrong length");
	check(WG_HexDecode("zz", 2, out, 1) == -1, "hex decode junk");
}

static void test_proto(void)
{
	unsigned char       buf[WGB_MAX_FRAME];
	wgb_frame_t         f;
	size_t              n, plen, flen, pos;
	int                 type;
	const unsigned char *payload;
	char                v[64];
	long                l;
	unsigned char       big[WGB_HDR_SIZE] = { 0x00, 0x01, 0x00, 0x00, 0x00, 0x41 };

	WGB_FrameBegin(&f, buf, sizeof(buf));
	WGB_FrameStr(&f, "map", "oasis");
	WGB_FrameStr(&f, "evil", "a\nb\rc\x01");
	WGB_FrameInt(&f, "neg", -2147483647L - 1L);
	WGB_FrameFloat(&f, "f", -12.3456f, 2);
	WGB_FrameFloat(&f, "z", -0.001f, 2);
	WGB_FrameStr(&f, "cls", "aim");
	WGB_FrameStr(&f, "cls", "fire");
	n = WGB_FrameFinish(&f, 0x41);
	check(n > WGB_HDR_SIZE, "frame finish");

	/* Incomplete, then complete. */
	check(WGB_FramePeek(buf, n - 1, &type, &payload, &plen, &flen) == 0, "peek incomplete");
	check(WGB_FramePeek(buf, n, &type, &payload, &plen, &flen) == 1 && type == 0x41 && flen == n
	      && plen == n - WGB_HDR_SIZE, "peek complete");
	/* A length over the limit is rejected before any payload arrives. */
	check(WGB_FramePeek(big, sizeof(big), &type, &payload, &plen, &flen) == -1,
	      "peek rejects oversized length");

	check(WGB_KvGet(payload, plen, "map", v, sizeof(v)) == 5 && !strcmp(v, "oasis"), "kv map");
	check(WGB_KvGet(payload, plen, "evil", v, sizeof(v)) >= 0 && !strcmp(v, "a?b?c?"),
	      "kv sanitised value (no newline injection)");
	check(WGB_KvGet(payload, plen, "neg", v, sizeof(v)) >= 0 && !strcmp(v, "-2147483648"),
	      "kv int min");
	check(WGB_KvGet(payload, plen, "f", v, sizeof(v)) >= 0 && !strcmp(v, "-12.35"), "kv float");
	check(WGB_KvGet(payload, plen, "z", v, sizeof(v)) >= 0 && !strcmp(v, "0.00"),
	      "kv float rounds -0.001 to 0.00 without a sign");
	check(WGB_KvGet(payload, plen, "missing", v, sizeof(v)) == -1, "kv missing key");
	pos = 0;
	check(WGB_KvNext(payload, plen, &pos, "cls", v, sizeof(v)) >= 0 && !strcmp(v, "aim")
	      && WGB_KvNext(payload, plen, &pos, "cls", v, sizeof(v)) >= 0 && !strcmp(v, "fire")
	      && WGB_KvNext(payload, plen, &pos, "cls", v, sizeof(v)) == -1, "kv repeated key");

	/* Malformed lines are skipped, a final line without newline works,
	 * values are truncated to the output buffer. */
	{
		const char *raw = "BAD=1\nno_equals\n=empty\nx=\r\nlong=0123456789\nlast=ok";

		check(WGB_KvGet((const unsigned char *)raw, strlen(raw), "bad", v, sizeof(v)) == -1,
		      "kv upper-case key ignored");
		check(WGB_KvGet((const unsigned char *)raw, strlen(raw), "x", v, sizeof(v)) == 0,
		      "kv empty value, CR stripped");
		check(WGB_KvGet((const unsigned char *)raw, strlen(raw), "long", v, 5) == 4
		      && !strcmp(v, "0123"), "kv truncation");
		check(WGB_KvGet((const unsigned char *)raw, strlen(raw), "last", v, sizeof(v)) == 2,
		      "kv last line without newline");
	}

	check(WGB_ParseInt("42", 0, 63, &l) == 0 && l == 42, "parseint ok");
	check(WGB_ParseInt("64", 0, 63, &l) == -1, "parseint range");
	check(WGB_ParseInt("4x", 0, 63, &l) == -1, "parseint junk");
	check(WGB_ParseInt("", 0, 63, &l) == -1, "parseint empty");
	check(WGB_ParseInt("99999999999", 0, 2147483647L, &l) == -1, "parseint overflow");

	/* Overflow: a frame that cannot hold a field is invalid, never cut. */
	WGB_FrameBegin(&f, buf, 16);
	WGB_FrameStr(&f, "key", "a value that does not fit");
	check(WGB_FrameFinish(&f, 1) == 0, "frame overflow is refused");
}

int main(void)
{
	test_sha256();
	test_hmac();
	test_helpers();
	test_proto();
	printf("%d passed, %d failed\n", s_passed, s_failed);
	return s_failed ? 1 : 0;
}
