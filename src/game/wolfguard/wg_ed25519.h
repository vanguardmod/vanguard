/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_ed25519.h — C89 declarations of the three Monocypher Ed25519
 * functions WolfGuard uses (vendor/monocypher/optional/
 * monocypher-ed25519.{c,h}, Monocypher 4.0.2, CC0-1.0 OR BSD-2-Clause).
 *
 * WHY NOT INCLUDE monocypher-ed25519.h: the vendored headers are C99
 * (// comments, "#endif // X"), and qagame plus the WolfGuard unit
 * tests are compiled as C90 with -pedantic -Werror. The vendored files
 * stay byte-identical to the upstream release (easy to audit and to
 * update), the .c files are compiled as C99 (cmake/ETLBuildMod.cmake,
 * tests/wg_banlist/run_tests.sh), and this header repeats the
 * prototypes with the types spelled the C89 way:
 *
 *   uint8_t -> unsigned char. Identical on every platform the mod is
 *   built for (uint8_t is defined as unsigned char by glibc, MinGW and
 *   Apple's libc), so the declarations below match the definitions
 *   bit for bit. The test build compiles the vendored .c files next to
 *   these declarations, so a future Monocypher version with a changed
 *   signature would be noticed when the vendored copy is updated (the
 *   update must re-check this file; see vendor/monocypher/ and NOTICE).
 *
 * Ed25519 here is standard RFC 8032 Ed25519 (SHA-512), the same
 * algorithm as libsodium's crypto_sign / PHP's sodium_crypto_sign, so
 * the website can sign with its own stock library.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_ED25519_H
#define VANGUARD_GAME_WOLFGUARD_WG_ED25519_H

#include <stddef.h>

/* secret_key = 64 bytes (seed || public key, Monocypher layout),
 * public_key = 32 bytes. The seed (32 random bytes) is WIPED by the
 * call, so pass a copy. Only the offline key tool uses this. */
void crypto_ed25519_key_pair(unsigned char secret_key[64], unsigned char public_key[32],
                             unsigned char seed[32]);

/* Deterministic signature (RFC 8032). Key tool and unit test only. */
void crypto_ed25519_sign(unsigned char signature[64], const unsigned char secret_key[64],
                         const unsigned char *message, size_t message_size);

/* 0 if signature is a valid signature of message by public_key, -1
 * otherwise. The one call the game itself makes. */
int crypto_ed25519_check(const unsigned char signature[64], const unsigned char public_key[32],
                         const unsigned char *message, size_t message_size);

/* Overwrite a secret (Monocypher's crypto_wipe, which the compiler may
 * not optimise away). */
void crypto_wipe(void *secret, size_t size);

#endif /* VANGUARD_GAME_WOLFGUARD_WG_ED25519_H */
