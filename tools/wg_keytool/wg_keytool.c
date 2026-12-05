/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_keytool.c — offline key tool for the signed WolfGuard ban list
 * (contract and key model: src/game/wolfguard/wg_banlist.h).
 *
 * NOT part of any release: built only with -DBUILD_WG_KEYTOOL=ON (see
 * CMakeLists.txt) and never packed into the release ZIPs. It is meant
 * to run on the key owner's machine, ideally offline:
 *
 *   wg_keytool genroot <root.key>
 *       New ROOT keypair. Writes the private key file (mode 0600, never
 *       overwrites) and <root.key>.pub, prints the public key. Only the
 *       public key goes into src/game/wolfguard/wg_rootkeys.h.
 *   wg_keytool genkey <banlist.key>
 *       New BANLIST keypair (the website's signing key), same files.
 *   wg_keytool certify <root.key> <banlist.pub> <notafter>
 *       Prints the four public header lines keyid / keypub /
 *       keynotafter / keycert that the website copies into every list.
 *   wg_keytool sign <banlist.key> <unsigned-list>
 *       Prints the list followed by its "sig" line. Reference signer
 *       for test fixtures; the website signs with its own Ed25519
 *       library (libsodium / PHP sodium — same algorithm).
 *   wg_keytool verify <list> <root.pub> [now]
 *       Runs the mod's own verifier (WG_Bl_Parse) against a root public
 *       key, to cross-check the website's output.
 *
 * KEY FILE FORMAT (text, so it survives copy/paste and is easy to load
 * from any language):
 *
 *   # comment lines
 *   role root|banlist
 *   seed <base64 of the 32-byte RFC 8032 Ed25519 seed>
 *   pub <base64 of the 32-byte public key>
 *
 * libsodium / PHP: sodium_crypto_sign_seed_keypair(base64_decode(seed))
 * gives the same keypair; the pub line lets a loader check it read the
 * right file. A .pub file is the single base64 line of the public key.
 *
 * Randomness: /dev/urandom (the tool is POSIX-only; it is never built
 * for Windows, see CMakeLists.txt).
 *
 * C89 like the game code it shares (wg_banlist.c, wg_sha256.c,
 * wg_messages.c); Monocypher is linked as compiled C99 objects.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "wolfguard/wg_banlist.h"
#include "wolfguard/wg_ed25519.h"

/* Largest file the tool reads (a list is at most 4 MiB). */
#define KT_MAX_FILE (WG_BL_MAX_BYTES + 1)

static void kt_Die(const char *msg)
{
	fprintf(stderr, "wg_keytool: %s\n", msg);
	exit(1);
}

/* Read a whole file into a malloc'd, NUL-terminated buffer. */
static char *kt_ReadFile(const char *path, size_t *len)
{
	FILE   *f = fopen(path, "rb");
	char   *buf;
	size_t n;

	if (!f)
	{
		fprintf(stderr, "wg_keytool: cannot open %s: %s\n", path, strerror(errno));
		exit(1);
	}
	buf = (char *)malloc(KT_MAX_FILE + 1);
	if (!buf)
	{
		kt_Die("out of memory");
	}
	n = fread(buf, 1, KT_MAX_FILE, f);
	fclose(f);
	if (n >= KT_MAX_FILE)
	{
		kt_Die("file too large");
	}
	buf[n] = '\0';
	*len   = n;
	return buf;
}

/* 32 random bytes from the kernel CSPRNG. */
static void kt_Random(unsigned char *out, size_t len)
{
	FILE *f = fopen("/dev/urandom", "rb");

	if (!f || fread(out, 1, len, f) != len)
	{
		kt_Die("cannot read /dev/urandom");
	}
	fclose(f);
}

/* Create path with mode, refusing to overwrite (O_EXCL): replacing a
 * root key by accident would orphan every certificate made with it. */
static FILE *kt_CreateExcl(const char *path, int mode)
{
	int  fd = open(path, O_WRONLY | O_CREAT | O_EXCL, mode);
	FILE *f;

	if (fd < 0)
	{
		fprintf(stderr, "wg_keytool: cannot create %s: %s\n", path, strerror(errno));
		exit(1);
	}
	f = fdopen(fd, "w");
	if (!f)
	{
		kt_Die("fdopen failed");
	}
	return f;
}

/* Value of "key <value>" in a key file (first match), copied into out.
 * Returns 0, or -1 if absent. */
static int kt_Field(const char *text, const char *key, char *out, size_t size)
{
	size_t     k = strlen(key);
	const char *p = text;

	while (*p)
	{
		const char *eol = strchr(p, '\n');
		size_t     n    = eol ? (size_t)(eol - p) : strlen(p);

		if (n > k + 1 && memcmp(p, key, k) == 0 && p[k] == ' ' && n - k - 1 < size)
		{
			memcpy(out, p + k + 1, n - k - 1);
			out[n - k - 1] = '\0';
			return 0;
		}
		p += n;
		if (*p == '\n')
		{
			p++;
		}
	}
	return -1;
}

/* Load a private key file: seed -> 64-byte Monocypher secret key and
 * the public key; checks the role and that the stored pub matches. */
static void kt_LoadKey(const char *path, const char *role, unsigned char sk[64],
                       unsigned char pk[32])
{
	size_t        len;
	char          *text = kt_ReadFile(path, &len);
	char          val[128];
	unsigned char seed[32], stored[32];

	if (kt_Field(text, "role", val, sizeof(val)) != 0 || strcmp(val, role) != 0)
	{
		fprintf(stderr, "wg_keytool: %s is not a %s key\n", path, role);
		exit(1);
	}
	if (kt_Field(text, "seed", val, sizeof(val)) != 0
	    || WG_Bl_B64Decode(val, strlen(val), seed, 32) != 0)
	{
		kt_Die("bad seed line in key file");
	}
	if (kt_Field(text, "pub", val, sizeof(val)) != 0
	    || WG_Bl_B64Decode(val, strlen(val), stored, 32) != 0)
	{
		kt_Die("bad pub line in key file");
	}
	crypto_wipe(text, len);
	free(text);
	crypto_ed25519_key_pair(sk, pk, seed);   /* wipes seed */
	if (memcmp(pk, stored, 32) != 0)
	{
		kt_Die("key file damaged: seed and pub do not match");
	}
}

/* Read a .pub file (one base64 line, trailing whitespace allowed). */
static void kt_LoadPub(const char *path, unsigned char pk[32], char b64[45])
{
	size_t len;
	char   *text = kt_ReadFile(path, &len);

	while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' '))
	{
		text[--len] = '\0';
	}
	if (WG_Bl_B64Decode(text, len, pk, 32) != 0)
	{
		kt_Die("public key file is not one base64 line of 32 bytes");
	}
	WG_Bl_B64Encode(pk, 32, b64);
	free(text);
}

/* genroot / genkey */
static int kt_Gen(const char *path, const char *role)
{
	unsigned char seed[32], seedCopy[32], sk[64], pk[32];
	char          seedB64[45], pkB64[45], keyId[17], pubPath[4096];
	FILE          *f;

	if (strlen(path) + 5 >= sizeof(pubPath))
	{
		kt_Die("path too long");
	}
	kt_Random(seed, sizeof(seed));
	memcpy(seedCopy, seed, sizeof(seed));
	crypto_ed25519_key_pair(sk, pk, seedCopy);
	WG_Bl_B64Encode(seed, 32, seedB64);
	WG_Bl_B64Encode(pk, 32, pkB64);
	WG_Bl_KeyId(pk, keyId);

	f = kt_CreateExcl(path, 0600);
	fprintf(f, "# VanguardMod WolfGuard Ed25519 private key (%s). KEEP SECRET, never commit.\n",
	        role);
	fprintf(f, "# seed = RFC 8032 seed; libsodium: sodium_crypto_sign_seed_keypair(seed)\n");
	fprintf(f, "role %s\nseed %s\npub %s\n", role, seedB64, pkB64);
	if (fclose(f) != 0)
	{
		kt_Die("write failed");
	}
	sprintf(pubPath, "%s.pub", path);
	f = kt_CreateExcl(pubPath, 0644);
	fprintf(f, "%s\n", pkB64);
	if (fclose(f) != 0)
	{
		kt_Die("write failed");
	}
	crypto_wipe(seed, sizeof(seed));
	crypto_wipe(sk, sizeof(sk));
	crypto_wipe(seedB64, sizeof(seedB64));
	/* Only public data on stdout. */
	printf("role %s\npub %s\nkeyid %s\npubfile %s\n", role, pkB64, keyId, pubPath);
	return 0;
}

static int kt_Certify(const char *rootKey, const char *pubFile, const char *notAfterStr)
{
	unsigned char sk[64], rootPk[32], pk[32], cert[64];
	char          pkB64[45], certB64[89], keyId[17], msg[160];
	unsigned long notAfter;
	char          *endp;
	size_t        msgLen;

	errno    = 0;
	notAfter = strtoul(notAfterStr, &endp, 10);
	if (errno || *endp || !*notAfterStr || notAfter <= (unsigned long)time(NULL))
	{
		kt_Die("notafter must be a future Unix time");
	}
	kt_LoadKey(rootKey, "root", sk, rootPk);
	kt_LoadPub(pubFile, pk, pkB64);
	WG_Bl_KeyId(pk, keyId);
	msgLen = WG_Bl_CertMessage(keyId, pkB64, notAfter, msg, sizeof(msg));
	if (!msgLen)
	{
		kt_Die("internal: certificate message too long");
	}
	crypto_ed25519_sign(cert, sk, (const unsigned char *)msg, msgLen);
	crypto_wipe(sk, sizeof(sk));
	if (crypto_ed25519_check(cert, rootPk, (const unsigned char *)msg, msgLen) != 0)
	{
		kt_Die("internal: fresh certificate does not verify");
	}
	WG_Bl_B64Encode(cert, 64, certB64);
	printf("keyid %s\nkeypub %s\nkeynotafter %lu\nkeycert %s\n", keyId, pkB64, notAfter, certB64);
	return 0;
}

static int kt_Sign(const char *key, const char *listPath)
{
	unsigned char sk[64], pk[32], sig[64];
	char          sigB64[89];
	size_t        len;
	char          *body = kt_ReadFile(listPath, &len);

	if (len == 0 || body[len - 1] != '\n')
	{
		kt_Die("unsigned list must end with a newline");
	}
	kt_LoadKey(key, "banlist", sk, pk);
	crypto_ed25519_sign(sig, sk, (const unsigned char *)body, len);
	crypto_wipe(sk, sizeof(sk));
	WG_Bl_B64Encode(sig, 64, sigB64);
	fwrite(body, 1, len, stdout);
	printf("sig %s\n", sigB64);
	free(body);
	return 0;
}

static int kt_Verify(const char *listPath, const char *rootPub, const char *nowStr)
{
	wg_bl_rootkey_t root;
	wg_bl_list_t    l;
	char            b64[45], err[160];
	size_t          len;
	char            *buf = kt_ReadFile(listPath, &len);
	unsigned long   now  = nowStr ? strtoul(nowStr, NULL, 10) : (unsigned long)time(NULL);
	int             rc;

	root.name = "cli";
	kt_LoadPub(rootPub, root.pub, b64);
	WG_Bl_Init(&l);
	rc = WG_Bl_Parse(buf, len, &root, 1, now, &l, err, sizeof(err));
	free(buf);
	if (rc != WG_BL_OK)
	{
		printf("REJECTED (%d): %s\n", rc, err);
		WG_Bl_Free(&l);
		return 2;
	}
	printf("OK serial %s, %lu entries, keyid %s, expires %lu\n", l.serial, l.n, l.keyId,
	       l.expires);
	WG_Bl_Free(&l);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "genroot"))
	{
		return kt_Gen(argv[2], "root");
	}
	if (argc == 3 && !strcmp(argv[1], "genkey"))
	{
		return kt_Gen(argv[2], "banlist");
	}
	if (argc == 5 && !strcmp(argv[1], "certify"))
	{
		return kt_Certify(argv[2], argv[3], argv[4]);
	}
	if (argc == 4 && !strcmp(argv[1], "sign"))
	{
		return kt_Sign(argv[2], argv[3]);
	}
	if ((argc == 4 || argc == 5) && !strcmp(argv[1], "verify"))
	{
		return kt_Verify(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
	}
	fprintf(stderr,
	        "usage: wg_keytool genroot <root.key>\n"
	        "       wg_keytool genkey <banlist.key>\n"
	        "       wg_keytool certify <root.key> <banlist.pub> <notafter>\n"
	        "       wg_keytool sign <banlist.key> <unsigned-list>\n"
	        "       wg_keytool verify <list> <root.pub> [now]\n");
	return 1;
}
