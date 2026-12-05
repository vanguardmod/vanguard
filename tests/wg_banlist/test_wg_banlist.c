/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * test_wg_banlist.c — unit test of the signed global WolfGuard ban
 * list core (src/game/wolfguard/wg_banlist.c) against the
 * "VGBANLIST 1" contract in wg_banlist.h.
 *
 * Keys: a TEST root and a TEST banlist key derived from fixed seeds
 * below. They exist only in this file — the production root key in
 * wg_rootkeys.h is never used or needed here, and these test keys are
 * never trusted by the game (WG_Bl_Parse gets the root list from its
 * caller). Ed25519 is deterministic, so every list built here is
 * byte-for-byte reproducible.
 *
 * Covered: RFC 8032 test vector 1 (proves Monocypher's Ed25519 is the
 * standard algorithm the website's libsodium also implements); base64,
 * keyid and certificate message; a valid list with lookups (G, T,
 * ended entry, miss, expired list); bad keycert; bad signature; key
 * past keynotafter; keyid mismatch; issued in the future; expired list;
 * serial ordering (the rollback rule); oversized input and count;
 * a long series of malformed files; and the committed fixture
 * tests/wg_banlist/fixture/ (rebuilt here and compared byte for byte,
 * so the fixture and the parser can never drift apart).
 *
 * C90 with -pedantic -Werror like qagame (run_tests.sh); Monocypher is
 * linked as C99 objects through the C89 declarations of wg_ed25519.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wolfguard/wg_banlist.h"
#include "wolfguard/wg_ed25519.h"
#include "wolfguard/wg_sha256.h"

static int s_fail, s_pass;

#define CHECK(cond, what) \
	do { if (cond) { s_pass++; } else { s_fail++; printf("FAIL line %d: %s\n", __LINE__, what); } } while (0)

/* Fixed clock for every test: 2026-12-05 00:00:00 UTC. */
#define NOW 1796428800UL

/* ---- test keys ---------------------------------------------------- */

static unsigned char s_rootSk[64], s_rootPk[32];
static unsigned char s_otherSk[64], s_otherPk[32];
static unsigned char s_blSk[64], s_blPk[32];
static wg_bl_rootkey_t s_root;

static void keyFromSeed(unsigned char fill, unsigned char sk[64], unsigned char pk[32])
{
	unsigned char seed[32];

	memset(seed, fill, sizeof(seed));
	crypto_ed25519_key_pair(sk, pk, seed);
}

static void setupKeys(void)
{
	keyFromSeed(0x11, s_rootSk, s_rootPk);    /* TEST root            */
	keyFromSeed(0x22, s_otherSk, s_otherPk);  /* an untrusted "root"  */
	keyFromSeed(0x33, s_blSk, s_blPk);        /* TEST banlist key     */
	s_root.name = "TEST";
	memcpy(s_root.pub, s_rootPk, 32);
}

/* ---- list builder ------------------------------------------------- */

typedef struct
{
	const char    *serial;
	unsigned long issued, expires, notAfter;
	const unsigned char *certSk;   /* signs the keycert                 */
	const unsigned char *pk;       /* banlist public key in the header  */
	const unsigned char *sigSk;    /* signs the list                    */
	const char    *keyIdOverride;  /* NULL = correct keyid              */
	const char    *countOverride;  /* NULL = number of entry lines      */
	const char    *entries;        /* entry lines, each ending in \n    */
} spec_t;

static char s_buf[1 << 16];

/* Build a list into s_buf; returns its length. */
static size_t build(const spec_t *sp)
{
	char          keyId[17], pkB64[45], certB64[89], sigB64[89], msg[160], cnt[16];
	unsigned char cert[64], sig[64];
	size_t        n, ml;
	int           lines = 0;
	const char    *p;

	WG_Bl_KeyId(sp->pk, keyId);
	if (sp->keyIdOverride)
	{
		strcpy(keyId, sp->keyIdOverride);
	}
	WG_Bl_B64Encode(sp->pk, 32, pkB64);
	ml = WG_Bl_CertMessage(keyId, pkB64, sp->notAfter, msg, sizeof(msg));
	crypto_ed25519_sign(cert, sp->certSk, (const unsigned char *)msg, ml);
	WG_Bl_B64Encode(cert, 64, certB64);
	for (p = sp->entries; *p; p++)
	{
		lines += (*p == '\n');
	}
	sprintf(cnt, "%d", lines);
	sprintf(s_buf, "VGBANLIST 1\nserial %s\nissued %lu\nexpires %lu\nkeyid %s\nkeypub %s\n"
	        "keynotafter %lu\nkeycert %s\ncount %s\n%s", sp->serial, sp->issued, sp->expires, keyId,
	        pkB64, sp->notAfter, certB64, sp->countOverride ? sp->countOverride : cnt, sp->entries);
	n = strlen(s_buf);
	crypto_ed25519_sign(sig, sp->sigSk, (const unsigned char *)s_buf, n);
	WG_Bl_B64Encode(sig, 64, sigB64);
	sprintf(s_buf + n, "sig %s\n", sigB64);
	return strlen(s_buf);
}

/* SHA-256 of a test GUID as hex (what the website lists). */
static void guidHex(const char *guid, char out[65])
{
	WG_GuidSha256Hex(guid, out);
}

/* Three sorted entries: a permanent G, a T until NOW+1 day, and a G
 * that ended an hour ago. Sorted by hash at run time. */
static char s_entries[1024];
static char s_hA[65], s_hB[65], s_hC[65];

static void setupEntries(void)
{
	char        lines[3][160];
	int         i, j;
	const char  *hs[3];

	guidHex("TESTGUID-ALPHA", s_hA);
	guidHex("TESTGUID-BRAVO", s_hB);
	guidHex("TESTGUID-CHARLIE", s_hC);
	sprintf(lines[0], "%s WG-7K3M-9Q2D G 0\n", s_hA);
	sprintf(lines[1], "%s WG-ABCD-EF12 T %lu\n", s_hB, NOW + 86400UL);
	sprintf(lines[2], "%s WG-0000-0001 G %lu\n", s_hC, NOW - 3600UL);
	hs[0] = lines[0];
	hs[1] = lines[1];
	hs[2] = lines[2];
	/* Tiny sort of three lines by their hash prefix. */
	for (i = 0; i < 3; i++)
	{
		for (j = i + 1; j < 3; j++)
		{
			if (memcmp(hs[i], hs[j], 64) > 0)
			{
				const char *t = hs[i];

				hs[i] = hs[j];
				hs[j] = t;
			}
		}
	}
	sprintf(s_entries, "%s%s%s", hs[0], hs[1], hs[2]);
}

static spec_t validSpec(void)
{
	spec_t sp;

	sp.serial        = "42";
	sp.issued        = NOW - 60;
	sp.expires       = NOW + 7UL * 86400UL;
	sp.notAfter      = NOW + 365UL * 86400UL;
	sp.certSk        = s_rootSk;
	sp.pk            = s_blPk;
	sp.sigSk         = s_blSk;
	sp.keyIdOverride = NULL;
	sp.countOverride = NULL;
	sp.entries       = s_entries;
	return sp;
}

static int parse(const char *buf, size_t len, unsigned long now, wg_bl_list_t *l, char *err)
{
	return WG_Bl_Parse(buf, len, &s_root, 1, now, l, err, 160);
}

/* Parse a modified copy of the valid list: replace the first occurrence
 * of from by to (no re-signing unless resign). */
static int parseEdited(const char *from, const char *to, int resign)
{
	spec_t       sp = validSpec();
	size_t       n  = build(&sp);
	char         *copy, *hit, err[160];
	wg_bl_list_t l;
	int          rc;

	(void)n;
	copy = (char *)malloc(sizeof(s_buf) + 64);
	hit  = strstr(s_buf, from);
	if (!copy || !hit)
	{
		printf("test bug: '%s' not found\n", from);
		exit(2);
	}
	memcpy(copy, s_buf, (size_t)(hit - s_buf));
	strcpy(copy + (hit - s_buf), to);
	strcat(copy, hit + strlen(from));
	if (resign)
	{
		/* Re-sign the edited body so only the FORMAT check can fail. */
		char          *sigLine = strstr(copy, "sig ");
		unsigned char sig[64];
		char          b64[89];

		*sigLine = '\0';
		crypto_ed25519_sign(sig, s_blSk, (const unsigned char *)copy, strlen(copy));
		WG_Bl_B64Encode(sig, 64, b64);
		sprintf(sigLine, "sig %s\n", b64);
	}
	WG_Bl_Init(&l);
	rc = parse(copy, strlen(copy), NOW, &l, err);
	WG_Bl_Free(&l);
	free(copy);
	return rc;
}

/* ---- tests -------------------------------------------------------- */

static void testRfc8032(void)
{
	/* RFC 8032, 7.1, TEST 1 (empty message). */
	static const char *pkHex  = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
	static const char *sigHex = "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555"
	                            "fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b";
	static const char *seedHex = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
	unsigned char     pk[32], sig[64], seed[32], sk[64], pk2[32], sig2[64];

	WG_HexDecode(pkHex, 64, pk, 32);
	WG_HexDecode(sigHex, 128, sig, 64);
	WG_HexDecode(seedHex, 64, seed, 32);
	CHECK(crypto_ed25519_check(sig, pk, (const unsigned char *)"", 0) == 0, "RFC 8032 vector verifies");
	sig[0] ^= 1;
	CHECK(crypto_ed25519_check(sig, pk, (const unsigned char *)"", 0) != 0, "RFC 8032 flipped sig fails");
	crypto_ed25519_key_pair(sk, pk2, seed);
	CHECK(memcmp(pk, pk2, 32) == 0, "RFC 8032 seed -> public key");
	crypto_ed25519_sign(sig2, sk, (const unsigned char *)"", 0);
	sig[0] ^= 1;
	CHECK(memcmp(sig, sig2, 64) == 0, "RFC 8032 deterministic signature");
}

static void testHelpers(void)
{
	unsigned char b[64], pk[32];
	char          out[100], msg[160];
	size_t        n;

	WG_Bl_B64Encode((const unsigned char *)"foob", 4, out);
	CHECK(strcmp(out, "Zm9vYg==") == 0, "base64 encode");
	CHECK(WG_Bl_B64Decode("Zm9vYg==", 8, b, 4) == 0 && memcmp(b, "foob", 4) == 0, "base64 decode");
	CHECK(WG_Bl_B64Decode("Zm9vYh==", 8, b, 4) != 0, "base64 non-canonical bits refused");
	CHECK(WG_Bl_B64Decode("Zm9vYg=", 7, b, 4) != 0, "base64 wrong length refused");
	CHECK(WG_Bl_B64Decode("Zm9v Yg=", 8, b, 4) != 0, "base64 blank refused");
	CHECK(WG_Bl_B64Decode("Zm9vYgA=", 8, b, 4) != 0, "base64 padding count enforced");

	/* keyid = first 8 bytes of SHA-256(pub). SHA-256 of 32 zero bytes
	 * is 66687aadf862bd776c8fc18b8e9f8e20... */
	memset(pk, 0, sizeof(pk));
	WG_Bl_KeyId(pk, out);
	CHECK(strcmp(out, "66687aadf862bd77") == 0, "keyid of zero key");

	n = WG_Bl_CertMessage("0123456789abcdef", "KEY=", 1700000000UL, msg, sizeof(msg));
	CHECK(n > 0 && strcmp(msg, "VGBLKEY1|0123456789abcdef|KEY=|1700000000") == 0, "cert message");

	CHECK(WG_Bl_ValidSerial("0") && WG_Bl_ValidSerial("18446744073709551615"), "serial valid");
	CHECK(!WG_Bl_ValidSerial("18446744073709551616") && !WG_Bl_ValidSerial("01")
	      && !WG_Bl_ValidSerial("") && !WG_Bl_ValidSerial("1a"), "serial invalid");
	/* The rollback rule of the caller: new > last accepted. */
	CHECK(WG_Bl_SerialCmp("10", "9") > 0, "serial 10 > 9 (numeric, not text)");
	CHECK(WG_Bl_SerialCmp("41", "42") < 0, "serial 41 < 42 (rollback)");
	CHECK(WG_Bl_SerialCmp("42", "42") == 0, "serial equal (no change)");
	CHECK(WG_Bl_SerialCmp("1", "") > 0, "any serial > no list");
}

static void testValid(void)
{
	spec_t              sp = validSpec();
	size_t              n  = build(&sp);
	wg_bl_list_t        l;
	char                err[160];
	unsigned char       h[32];
	const wg_bl_entry_t *e;

	WG_Bl_Init(&l);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_OK, "valid list accepted");
	CHECK(strcmp(l.serial, "42") == 0 && l.n == 3, "serial and count");
	CHECK(WG_Bl_Active(&l, NOW), "list active");

	WG_HexDecode(s_hA, 64, h, 32);
	e = WG_Bl_Find(&l, h, NOW);
	CHECK(e && e->tier == 'G' && e->until == 0 && !strcmp(e->banId, "WG-7K3M-9Q2D"), "G hit");
	WG_HexDecode(s_hB, 64, h, 32);
	e = WG_Bl_Find(&l, h, NOW);
	CHECK(e && e->tier == 'T' && !strcmp(e->banId, "WG-ABCD-EF12"), "T hit");
	CHECK(WG_Bl_Find(&l, h, NOW + 86400UL) == NULL, "T entry ends at until");
	WG_HexDecode(s_hC, 64, h, 32);
	CHECK(WG_Bl_Find(&l, h, NOW) == NULL, "ended G entry does not match");
	memset(h, 0x5a, sizeof(h));
	CHECK(WG_Bl_Find(&l, h, NOW) == NULL, "miss");
	WG_HexDecode(s_hA, 64, h, 32);
	CHECK(WG_Bl_Find(&l, h, sp.expires) == NULL, "expired list is not enforced");
	WG_Bl_Free(&l);

	/* An empty list is valid (count 0). */
	sp.entries = "";
	n          = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_OK && l.n == 0, "empty list accepted");
	WG_Bl_Free(&l);
}

static void testCrypto(void)
{
	spec_t       sp;
	size_t       n;
	wg_bl_list_t l;
	char         err[160];

	WG_Bl_Init(&l);

	sp        = validSpec();
	sp.certSk = s_otherSk;   /* keycert by an untrusted root */
	n         = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_KEYCERT, "bad keycert refused");

	sp       = validSpec();
	sp.sigSk = s_otherSk;    /* list signed by a key other than keypub */
	n        = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_SIG, "bad sig refused");

	sp = validSpec();
	n  = build(&sp);
	s_buf[n - 10] = (char)(s_buf[n - 10] == 'A' ? 'B' : 'A');   /* inside the sig */
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_SIG, "tampered sig refused");

	CHECK(parseEdited("WG-7K3M-9Q2D", "WG-7K3M-9Q2E", 0) == WG_BL_E_SIG,
	      "edited entry without re-signing refused");

	sp          = validSpec();
	sp.notAfter = NOW;       /* key no longer valid */
	n           = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_KEYEXPIRED, "key past keynotafter refused");

	sp               = validSpec();
	sp.keyIdOverride = "0000000000000000";   /* certified, but wrong */
	n                = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_KEYID, "keyid mismatch refused");

	sp        = validSpec();
	sp.issued = NOW + 301;
	n         = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_FUTURE, "issued > now + 300 refused");
	sp.issued = NOW + 300;
	n         = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_OK, "issued == now + 300 accepted (skew)");
	WG_Bl_Free(&l);

	sp         = validSpec();
	sp.expires = NOW;
	n          = build(&sp);
	CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_EXPIRED, "expired list refused");
	CHECK(strcmp(l.serial, "42") == 0 && l.n == 0 && l.e == NULL,
	      "expired list keeps its header only");
	CHECK(!WG_Bl_Active(&l, NOW), "expired list inactive");
	WG_Bl_Free(&l);
}

static void testSize(void)
{
	char         *big;
	wg_bl_list_t l;
	char         err[160];

	WG_Bl_Init(&l);
	big = (char *)malloc(WG_BL_MAX_BYTES + 1);
	memset(big, 'A', WG_BL_MAX_BYTES + 1);
	CHECK(parse(big, WG_BL_MAX_BYTES + 1, NOW, &l, err) == WG_BL_E_SIZE, "oversized refused");
	free(big);
	CHECK(parse("", 0, NOW, &l, err) == WG_BL_E_SIZE, "empty refused");
	CHECK(parseEdited("count 3\n", "count 200001\n", 1) == WG_BL_E_FORMAT, "count > 200000 refused");
	CHECK(parseEdited("count 3\n", "count 199999\n", 1) == WG_BL_E_FORMAT,
	      "count larger than the file refused");
}

static void testMalformed(void)
{
	char hdr[80];

	CHECK(parseEdited("VGBANLIST 1\n", "VGBANLIST 2\n", 1) == WG_BL_E_FORMAT, "version 2 refused");
	CHECK(parseEdited("VGBANLIST 1\n", "VGBANLIST 1\r\n", 1) == WG_BL_E_FORMAT, "CR refused");
	CHECK(parseEdited("serial 42\n", "serial 042\n", 1) == WG_BL_E_FORMAT, "leading zero serial");
	CHECK(parseEdited("serial 42\n", "serial  42\n", 1) == WG_BL_E_FORMAT, "double blank");
	CHECK(parseEdited("serial 42\n", "serial 42 \n", 1) == WG_BL_E_FORMAT, "trailing blank");
	CHECK(parseEdited("serial 42\n", "serial 99999999999999999999\n", 1) == WG_BL_E_FORMAT,
	      "serial above uint64");
	CHECK(parseEdited("serial 42\n", "serial 42\nextra 1\n", 1) == WG_BL_E_FORMAT, "unknown key");
	CHECK(parseEdited("serial 42\n", "Serial 42\n", 1) == WG_BL_E_FORMAT, "key case");
	sprintf(hdr, "issued %lu\nexpires %lu\n", NOW - 60, NOW + 7UL * 86400UL);
	{
		char swapped[80];

		sprintf(swapped, "expires %lu\nissued %lu\n", NOW + 7UL * 86400UL, NOW - 60);
		CHECK(parseEdited(hdr, swapped, 1) == WG_BL_E_FORMAT, "field order enforced");
	}
	CHECK(parseEdited("count 3\n", "count 2\n", 1) == WG_BL_E_FORMAT, "count too small");
	CHECK(parseEdited("count 3\n", "count 4\n", 1) == WG_BL_E_FORMAT, "count too large");
	CHECK(parseEdited("WG-7K3M-9Q2D", "WG-7K3M-9Q2O", 1) == WG_BL_E_FORMAT, "ban id with O");
	CHECK(parseEdited("WG-7K3M-9Q2D", "wg-7k3m-9q2d", 1) == WG_BL_E_FORMAT, "ban id case");
	CHECK(parseEdited("WG-7K3M-9Q2D G 0", "WG-7K3M-9Q2D X 0", 1) == WG_BL_E_FORMAT, "unknown tier");
	CHECK(parseEdited("WG-7K3M-9Q2D G 0", "WG-7K3M-9Q2D T 0", 1) == WG_BL_E_FORMAT,
	      "T without end refused");
	CHECK(parseEdited("WG-7K3M-9Q2D G 0", "WG-7K3M-9Q2D G 00", 1) == WG_BL_E_FORMAT,
	      "leading zero until");
	CHECK(parseEdited("WG-7K3M-9Q2D G 0", "WG-7K3M-9Q2D G 0 x", 1) == WG_BL_E_FORMAT,
	      "trailing field");
	{
		/* Upper-case hash. */
		char from[70], to[70];
		int  i;

		sprintf(from, "%.64s ", s_hA);
		strcpy(to, from);
		for (i = 0; i < 64; i++)
		{
			if (to[i] >= 'a' && to[i] <= 'f')
			{
				to[i] = (char)(to[i] - 'a' + 'A');
				break;
			}
		}
		CHECK(parseEdited(from, to, 1) == WG_BL_E_FORMAT, "upper-case hash refused");
	}
	{
		/* Duplicate and unsorted entries: replace the last entry line
		 * by a copy of the first / swap first and last. */
		char        first[200], last[200];
		const char  *p = s_entries, *nl;
		const char  *lastStart;
		char        twoFirst[400];

		nl = strchr(p, '\n');
		memcpy(first, p, (size_t)(nl - p + 1));
		first[nl - p + 1] = '\0';
		lastStart = strrchr(s_entries, '\n');
		while (lastStart > s_entries && lastStart[-1] != '\n')
		{
			lastStart--;
		}
		strcpy(last, lastStart);
		CHECK(parseEdited(last, first, 1) == WG_BL_E_FORMAT, "duplicate entry refused");
		sprintf(twoFirst, "%s%s", last, first);
		CHECK(parseEdited(first, twoFirst, 1) == WG_BL_E_FORMAT, "unsorted entries refused");
	}
	CHECK(parseEdited("keypub ", "keypub  ", 1) == WG_BL_E_FORMAT, "keypub blank");
	CHECK(parseEdited("keycert ", "keycert A", 1) == WG_BL_E_FORMAT, "keycert length");
	{
		/* Missing final LF, and data after the sig line. */
		spec_t       sp = validSpec();
		size_t       n  = build(&sp);
		wg_bl_list_t l;
		char         err[160];

		WG_Bl_Init(&l);
		CHECK(parse(s_buf, n - 1, NOW, &l, err) == WG_BL_E_FORMAT, "missing final LF refused");
		strcpy(s_buf + n, "\n");
		CHECK(parse(s_buf, n + 1, NOW, &l, err) == WG_BL_E_FORMAT, "data after sig refused");
		s_buf[n - 1] = '\0';
		CHECK(parse(s_buf, n, NOW, &l, err) == WG_BL_E_FORMAT, "NUL byte refused");
	}
}

/* The committed fixture: built here from the fixed test keys at a fixed
 * time and compared with tests/wg_banlist/fixture/banlist.txt, then
 * parsed from the file. root.pub holds the TEST root public key. */
static void testFixture(const char *dir)
{
	spec_t       sp = validSpec();
	size_t       n;
	char         path[1024], *file, pkB64[45], rootLine[64], err[160];
	FILE         *f;
	size_t       flen;
	wg_bl_list_t l;

	sp.serial   = "1000";
	sp.issued   = NOW;
	sp.expires  = NOW + 7UL * 86400UL;
	sp.notAfter = NOW + 365UL * 86400UL;
	n           = build(&sp);

	if (getenv("WG_BL_WRITE_FIXTURE"))
	{
		/* Regenerate: WG_BL_WRITE_FIXTURE=1 run_tests.sh */
		sprintf(path, "%s/banlist.txt", dir);
		f = fopen(path, "wb");
		fwrite(s_buf, 1, n, f);
		fclose(f);
		sprintf(path, "%s/root.pub", dir);
		f = fopen(path, "wb");
		WG_Bl_B64Encode(s_rootPk, 32, pkB64);
		fprintf(f, "%s\n", pkB64);
		fclose(f);
		printf("fixture written to %s\n", dir);
	}

	sprintf(path, "%s/banlist.txt", dir);
	f = fopen(path, "rb");
	CHECK(f != NULL, "fixture banlist.txt present");
	if (!f)
	{
		return;
	}
	file = (char *)malloc(sizeof(s_buf));
	flen = fread(file, 1, sizeof(s_buf), f);
	fclose(f);
	CHECK(flen == n && memcmp(file, s_buf, n) == 0, "fixture matches the reproducible build");
	WG_Bl_Init(&l);
	CHECK(parse(file, flen, NOW, &l, err) == WG_BL_OK && strcmp(l.serial, "1000") == 0,
	      "fixture verifies");
	WG_Bl_Free(&l);
	free(file);

	sprintf(path, "%s/root.pub", dir);
	f = fopen(path, "rb");
	CHECK(f != NULL, "fixture root.pub present");
	if (f)
	{
		size_t r = fread(rootLine, 1, sizeof(rootLine) - 1, f);

		rootLine[r] = '\0';
		fclose(f);
		WG_Bl_B64Encode(s_rootPk, 32, pkB64);
		CHECK(strncmp(rootLine, pkB64, 44) == 0 && rootLine[44] == '\n', "fixture root.pub");
	}
}

int main(int argc, char **argv)
{
	setupKeys();
	setupEntries();
	testRfc8032();
	testHelpers();
	testValid();
	testCrypto();
	testSize();
	testMalformed();
	testFixture(argc > 1 ? argv[1] : "tests/wg_banlist/fixture");
	printf("wg_banlist: %d passed, %d failed\n", s_pass, s_fail);
	return s_fail ? 1 : 0;
}
