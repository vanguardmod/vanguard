/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 *
 * VanguardMod is built on ETLegacy (https://www.etlegacy.com),
 * which is licensed under GPL-3.0-or-later.
 *
 * VanguardMod is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * VanguardMod is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with VanguardMod. If not, see <https://www.gnu.org/licenses/>.
 */

/*
 * g_vg_fun_packthrow.c — fun mode #17: throw med/ammo packs further and
 * up/down (vg_fun_packthrow, _pitch, _up, _packs).
 *
 * Stock ET (Weapon_Medic / Weapon_MagicAmmo, g_weapon.c) throws a pack
 * with the view pitch clamped to +-30 degrees at 75 units/s plus a hop
 * of 50 +- 25 u/s: it lands about a body length away, and you cannot
 * lob it up to a teammate on a ledge. This hook recomputes the velocity
 * with three knobs:
 *   vg_fun_packthrow        multiplier on the 75 u/s (0.5..10; 1 = stock)
 *   vg_fun_packthrow_pitch  pitch clamp in degrees (30 = stock .. 89):
 *                           look up to lob it up, down to drop it short
 *   vg_fun_packthrow_up     extra upward speed (0..600 u/s)
 *   vg_fun_packthrow_packs  1 health packs, 2 ammo packs, 3 both
 * With all three at their stock values the velocity is left untouched
 * (bit for bit, including the stock random hop), so "feature off" is
 * truly stock even in fun mode. Death drops (g_dropHealth/g_dropAmmo,
 * g_client.c) do not go through Weapon_Medic and are not affected.
 *
 * Server-only: packs are items, their flight is TR_GRAVITY computed by
 * every client from the launch velocity in the entity state; nothing is
 * predicted, so no configstring entry is needed.
 *
 * Clean-room: "pack throw distance" settings exist in other mods; this
 * is our own velocity model (g_vg_fun_a_core.c, unit tested).
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "g_vg_fun_a.h"

void vg_FunPackThrow_Velocity(gentity_t *ent, int pack, vec3_t velocity)
{
	const vg_funa_t *fa = vg_FunA();
	float           randomUp;

	if (!ent || !ent->client || !(fa->packPacks & pack))
	{
		return;
	}
	/* Stock values on all three knobs = feature off: keep the stock
	 * velocity the caller already computed. */
	if (fa->packScale == 1.0f && fa->packPitch == 30.0f && fa->packUp == 0.0f)
	{
		return;
	}

	/* Keep the stock random hop (crandom() * 25) so packs still scatter
	 * a little when several are thrown in a row. */
	randomUp = crandom() * 25.0f;
	vg_FunACore_PackVelocity(ent->client->ps.viewangles[PITCH], ent->client->ps.viewangles[YAW],
	                         fa->packPitch, fa->packScale, fa->packUp, randomUp, velocity);

	vg_FunA_Diag("packthrow client=%d pack=%d vel=(%.0f %.0f %.0f)", ent->s.number, pack,
	             (double)velocity[0], (double)velocity[1], (double)velocity[2]);
}
