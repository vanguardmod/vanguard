/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_rootkeys.h — the ROOT public keys every VanguardMod server trusts
 * for the signed global WolfGuard ban list (wg_banlist.h).
 *
 * WHAT: Ed25519 PUBLIC keys only. The matching private keys were
 * generated offline with tools/wg_keytool ("genroot") and never leave
 * the key owner's machine; they are not in this repository and never
 * will be. A list is accepted only if its banlist key is certified
 * (keycert) by one of the keys below.
 *
 * WHY AN ARRAY: root key rotation. To replace a root key, a release
 * first ships the successor NEXT to the current key (both trusted);
 * once that release is widespread, the website switches its keycert to
 * the new root, and a later release drops the old entry. A server
 * that has not updated keeps working throughout.
 *
 * Production builds trust exactly these keys. Test keys are NEVER
 * added here: the unit test passes its own test root to WG_Bl_Parse,
 * and the optional test cvar wg_banlist_testroot exists only in builds
 * configured with -DWG_BANLIST_TEST_ROOT=ON (wg_banlist_game.c), which
 * the release workflows never set.
 *
 * Included by exactly one file (wg_banlist_game.c), so the static
 * table below exists once per module.
 */

#ifndef VANGUARD_GAME_WOLFGUARD_WG_ROOTKEYS_H
#define VANGUARD_GAME_WOLFGUARD_WG_ROOTKEYS_H

#include "wg_banlist.h"   /* wg_bl_rootkey_t */

static const wg_bl_rootkey_t wg_bl_rootKeys[] =
{
	/* wg-root-1, generated 2026-12-05.
	 * base64: QLx6pHTS0uxmt0QVnfTm02R72KwrKi2GTEubTCrImFg=
	 * keyid (first 8 bytes of SHA-256): b441dc9adce1a5f3 */
	{
		"wg-root-1",
		{
			0x40, 0xbc, 0x7a, 0xa4, 0x74, 0xd2, 0xd2, 0xec, 0x66, 0xb7, 0x44, 0x15, 0x9d, 0xf4, 0xe6, 0xd3,
			0x64, 0x7b, 0xd8, 0xac, 0x2b, 0x2a, 0x2d, 0x86, 0x4c, 0x4b, 0x9b, 0x4c, 0x2a, 0xc8, 0x98, 0x58
		}
	}
};

#define WG_BL_NUM_ROOTKEYS ((int)(sizeof(wg_bl_rootKeys) / sizeof(wg_bl_rootKeys[0])))

#endif /* VANGUARD_GAME_WOLFGUARD_WG_ROOTKEYS_H */
