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
 * g_vg_fun_dogtags.c — fun mode "dog tags" (vg_fun_dogtags).
 *
 * A player killed by an enemy drops his tag where he fell. An enemy who
 * walks over it collects it ("kill confirmed": +1 on his tally, optional
 * battle-sense XP); a team mate of the victim who gets there first takes
 * it away ("denied"). Tags vanish after vg_fun_dogtags_lifetime s, at
 * most vg_fun_dogtags_max lie on the map (the oldest goes first), and a
 * revive removes the tag of the revived player (vg_fun_dogtags_revive).
 * The tally is shown by /vg_dogtags and as a top-3 line at intermission.
 * Since v0.15.0 it is also part of the ET player stats (only while the
 * feature is on): a scoreboard column (vg_FunDT_SendScores -> "vgdt"),
 * a line in the weapon-stats window (vg_FunDT_WsTail), the "Soul
 * Collector" end-of-match award (vg_FunDT_AppendEndgameAward) and a
 * games.log stats block at the start of the intermission
 * (vg_DT_LogStats). Formats and their compatibility rules: bg_vg_dogtags.h.
 *
 * Model: VanguardMod's own dog tags (made by wahke after v0.13.1,
 * shipped in the mod pk3 under etmain/models/vanguard/dogtag/; Blender
 * sources in assets-source/dogtag/): two oval plates on a short chain,
 * one MD3 per team - dogtag_axis.md3 (grey plates, red AXIS label) and
 * dogtag_allies.md3 (olive plates, blue ALLIED label; wahke brightened
 * that texture after v0.13.1 - +15 % luma, -15 % chroma on the plates -
 * because the darker olive vanished in shadowed corners; see
 * assets-source/dogtag/README.txt). Each MD3 names
 * its own TGA as the surface shader, so no skin is needed (the entity
 * sets no modelindex2, so CG_General uses none) and no shader script
 * either: the renderer builds its default image shader from the TGA
 * path. The tag shows the VICTIM's team: an Axis tag is what the Allies
 * hunt, and the victim's team mates see whose tag they must save. Up to
 * v0.13.1 the stock W:ET mine markers stood in (pitched -90 and raised
 * to stand them up, vanguard#82); the own model needs no such hack.
 *
 * Presentation: the plates are modelled flat in the model's XY plane
 * (7.5 x 6.4 units, 1.4 thick, origin in the centre, chain along +Y).
 * Lying flat they vanish into the floor texture a few metres away, so
 * the tag is drawn at VG_DT_SCALE, rolled +90 to stand upright with the
 * chain on top, hovers a little above the floor, spins around the
 * vertical axis (s.apos TR_LINEAR) and bobs (s.pos TR_SINE) - the
 * classic "collectible" look. Both motions are plain trajectories that
 * cgame evaluates itself (BG_EvaluateTrajectory): no bandwidth after
 * the spawn and no cgame change. Rig-checked on oasis.
 *
 * Why ET_GAMEMODEL (ET_GENERAL up to v0.13.1) with CONTENTS_TRIGGER and
 * not an ET_ITEM: items need a bg_itemlist entry, which is mirrored in
 * cgame and would change the item indices every client and demo relies
 * on. G_TouchTriggers calls the touch function of any CONTENTS_TRIGGER
 * entity; the same pattern as the thrown knife (g_vg_throwknife.c).
 * ET_GAMEMODEL rather than ET_GENERAL only for the scale (s.angles2,
 * see VG_DT_SCALE); cgame draws both through CG_General.
 *
 * Entity budget: one entity per tag, hard cap 128 (vg_fun_dogtags_max),
 * each frees itself after its lifetime; a map change frees them all.
 *
 * Tally: clientPersistant_t (pers.vgDogTags / vgDogTagsDenied). pers
 * survives respawns and revives but ClientConnect clears it on every
 * map load and map_restart, so the tally is per map (and the warmup
 * tally is gone when the match starts).
 *
 * Cup lock: vg_fun_dogtags defaults to 0 (cup: always 0), so no tag is
 * ever spawned and the command answers that the feature is off.
 *
 * Clean-room note: dog tags exist in NoQuarter ("Soul Collector"). Only
 * the public behaviour description was used; no NoQuarter code or asset.
 */

#include "g_vg_fun_d.h"
#include "bg_vg_i18n.h"           /* vg_Tr: translatable player texts (docs/I18N.md) */
#include "bg_vg_dogtags.h"        /* stats wire/log formats + award rule (v0.15.0) */
#include "g_vg_link_core.h"       /* vg_Link_GuidValid / vg_Link_GuidHash: guid_sha256 for the log */

#define VG_DT_CLASSNAME     "vg_dogtag"
/* Team models, the VICTIM's team (see the file comment). The paths are
 * baked into the client pk3 (etmain/models/vanguard/dogtag/), so every
 * client that joined a VanguardMod server has them; pure servers check
 * the pk3 as a whole. */
#define VG_DT_MODEL_AXIS    "models/vanguard/dogtag/dogtag_axis.md3"
#define VG_DT_MODEL_ALLIES  "models/vanguard/dogtag/dogtag_allies.md3"
/* Pickup sound for collector and denier alike. A stock W:ET sound (the
 * weapon pickup click, pak0) until an own "dog tag jingle" exists; the
 * asset wishlist names sound/vanguard/fun/dogtag_pickup.wav for it. */
#define VG_DT_SOUND         "sound/misc/w_pkup.wav"
/* Spin speed of a tag in degrees per second (yaw). */
#define VG_DT_SPIN          120.0f
/* Stand the flat plates up: roll +90 turns the model's +Y axis (the
 * chain side) to world up, so the plates face sideways and the yaw spin
 * shows front and back in turn. Rig-checked: -90 hangs the chain at the
 * bottom, 0 lays the plates flat on the floor. */
#define VG_DT_ROLL_UPRIGHT  90.0f
/* Drawn size: the model is built to the wishlist's "hand size" (7.5 x
 * 6.4 units), which in game is 16 cm - at 1280x720 a lying tag is
 * ~75 px tall from 40 units and a few pixels from across a courtyard,
 * so players walked past it (rig check). Drawn at 2x it is
 * about as big as an ammo pack, still clearly a small trinket next to
 * a player (72 units), and the 128x128 texture holds up at that size.
 * The scale is s.angles2 of an ET_GAMEMODEL entity, which stock cgame
 * applies in CG_General (the misc_gamemodel "modelscale" path), so no
 * cgame change is needed. */
#define VG_DT_SCALE         2.0f
/* Height of the model's centre above the floor. The upright plates
 * reach 3.2 * VG_DT_SCALE = 6.4 units below the centre, so 11 leaves a
 * gap of about 3 units under the lowest point of the bob
 * (VG_DT_BOB_AMP): the tag clearly hovers and does not clip into
 * uneven floors. */
#define VG_DT_HOVER         11.0f
/* Bob: +-VG_DT_BOB_AMP units over VG_DT_BOB_MS milliseconds. Slow and
 * small on purpose - it only has to say "pick me up". */
#define VG_DT_BOB_AMP       1.5f
#define VG_DT_BOB_MS        2000

/** Was the feature on in the previous frame (to clean up on switch-off). */
static qboolean s_dtPrevOn;
/** Has the intermission ranking been printed for this intermission? */
static qboolean s_dtRankPrinted;

/*
 * Tag entity field use (all server-only, nothing extra is networked):
 *   count            team of the victim (TEAM_AXIS / TEAM_ALLIES)
 *   s.otherEntityNum client number of the victim
 *   count2           pers.connectTime of the victim at drop time, to
 *                    recognise a different player in the same slot
 *   s.time           level.time of the drop (oldest-first removal)
 *   nextthink        level.time of the expiry (think = G_FreeEntity)
 */

/**
 * @brief Name of the tag's owner, or NULL when he left the server (or the
 *        slot belongs to somebody else by now).
 */
static const char *vg_DT_OwnerName(gentity_t *tag)
{
	gclient_t *vc = &level.clients[tag->s.otherEntityNum];

	if (vc->pers.connected != CON_CONNECTED || vc->pers.connectTime != tag->count2)
	{
		return NULL;
	}
	return vc->pers.netname;
}

static void vg_DT_Free(gentity_t *tag, const char *why)
{
	if (g_developer.integer)
	{
		G_Printf("VG_DogTag: remove tag=%d victim=%d why=%s\n", tag->s.number, tag->s.otherEntityNum, why);
	}
	G_FreeEntity(tag);
}

static void vg_DT_Expire(gentity_t *tag)
{
	vg_DT_Free(tag, "expired");
}

static void vg_DT_Touch(gentity_t *tag, gentity_t *other, trace_t *trace)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	vg_tag_outcome_t    outcome;
	const char          *owner;
	gentity_t           *ent; /* for CP() */

	(void)trace;

	if (!other->client || other->health <= 0 || other->client->ps.pm_type != PM_NORMAL
	    || (other->client->ps.eFlags & EF_VG_PLAYDEAD))
	{
		/* Corpses, spectators and play-dead players lying on it do not
		 * pick it up. */
		return;
	}
	if (!cfg->dtOn)
	{
		return;     /* vg_FunDT_Frame removes the tags on switch-off */
	}

	/* Is the collector the victim himself? Same slot (s.otherEntityNum)
	 * AND the same connection (count2 = pers.connectTime at drop time),
	 * so a new player who got the slot after the victim left is treated
	 * by his team like anybody else. Passed to the core so that the
	 * identity is checked before the team: a victim who switched team
	 * after his death denies his own tag instead of confirming it. */
	outcome = vg_FunDCore_TagOutcome(other->client->sess.sessionTeam, tag->count,
	                                 other->s.number == tag->s.otherEntityNum
	                                 && other->client->pers.connectTime == tag->count2,
	                                 cfg->dtDeny);
	if (outcome == VG_TAG_IGNORE)
	{
		return;
	}

	ent   = other;
	owner = vg_DT_OwnerName(tag);

	if (outcome == VG_TAG_CONFIRM)
	{
		other->client->pers.vgDogTags++;
		if (cfg->dtXp > 0)
		{
			/* Battle sense: the "awareness" skill fits collecting; also
			 * adds to the scoreboard score like every XP. */
			G_AddSkillPoints(other, SK_BATTLE_SENSE, (float)cfg->dtXp, "dog tag");
		}
		if (cfg->dtAnnounce & VG_TAG_ANN_COLLECTOR)
		{
			if (owner)
			{
				CP(va("cpm \"%s\n\"", vg_Tr("^7Kill confirmed: %s^7's dog tag (^3%d^7 total).", owner, other->client->pers.vgDogTags)));
			}
			else
			{
				CP(va("cpm \"%s\n\"", vg_Tr("^7Kill confirmed: dog tag collected (^3%d^7 total).", other->client->pers.vgDogTags)));
			}
		}
		if (owner && (cfg->dtAnnounce & VG_TAG_ANN_VICTIM))
		{
			trap_SendServerCommand(tag->s.otherEntityNum,
			                       va("cpm \"%s\n\"", vg_Tr("^7%s^7 took your dog tag.", other->client->pers.netname)));
		}
		if (cfg->dtAnnounce & VG_TAG_ANN_ALL)
		{
			trap_SendServerCommand(-1, va("cpm \"%s\n\"", owner
			                              ? vg_Tr("^7%s^7 collected %s^7's dog tag.", other->client->pers.netname, owner)
			                              : vg_Tr("^7%s^7 collected a dog tag.", other->client->pers.netname)));
		}
		G_LogPrintf("VG_DogTag: confirm %d %d: %s collected the tag of %s\n",
		            other->s.number, tag->s.otherEntityNum, other->client->pers.netname, owner ? owner : "<gone>");
	}
	else /* VG_TAG_DENY */
	{
		other->client->pers.vgDogTagsDenied++;
		if (cfg->dtAnnounce & VG_TAG_ANN_COLLECTOR)
		{
			if (owner && tag->s.otherEntityNum != other->s.number)
			{
				CP(va("cpm \"%s\n\"", vg_Tr("^7Denied: you saved %s^7's dog tag.", owner)));
			}
			else
			{
				CP(va("cpm \"%s\n\"", vg_Tr("^7Denied: dog tag saved.")));
			}
		}
		if (owner && tag->s.otherEntityNum != other->s.number && (cfg->dtAnnounce & VG_TAG_ANN_VICTIM))
		{
			trap_SendServerCommand(tag->s.otherEntityNum,
			                       va("cpm \"%s\n\"", vg_Tr("^7%s^7 saved your dog tag.", other->client->pers.netname)));
		}
		G_LogPrintf("VG_DogTag: deny %d %d: %s denied the tag of %s\n",
		            other->s.number, tag->s.otherEntityNum, other->client->pers.netname, owner ? owner : "<gone>");
	}

	/* Audible feedback for both outcomes: a temp entity at the player
	 * (G_Sound), so the collector and players close by hear the pickup -
	 * the same way the engine plays an item pickup sound. */
	G_Sound(other, G_SoundIndex(VG_DT_SOUND));

	vg_DT_Free(tag, outcome == VG_TAG_CONFIRM ? "confirmed" : "denied");
}

/**
 * @brief Count the lying tags; *oldest gets the one dropped first.
 *        Optionally only those of victim (>= 0); *newest the last one.
 */
static int vg_DT_Scan(int victim, gentity_t **oldest, gentity_t **newest)
{
	int       i, n = 0;
	gentity_t *e;

	*oldest = NULL;
	*newest = NULL;
	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		e = &g_entities[i];
		if (!e->inuse || !e->classname || Q_stricmp(e->classname, VG_DT_CLASSNAME))
		{
			continue;
		}
		if (victim >= 0 && e->s.otherEntityNum != victim)
		{
			continue;
		}
		n++;
		if (!*oldest || e->s.time < (*oldest)->s.time)
		{
			*oldest = e;
		}
		if (!*newest || e->s.time >= (*newest)->s.time)
		{
			*newest = e;
		}
	}
	return n;
}

void vg_FunDT_PlayerDie(gentity_t *self, gentity_t *attacker, int mod)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();
	gentity_t           *tag, *oldest, *newest;
	trace_t             tr;
	vec3_t              start, end;
	vec3_t              tmins = { -8.0f, -8.0f, 0.0f };
	vec3_t              tmaxs = { 8.0f, 8.0f, 8.0f };
	int                 team;

	if (!cfg->dtOn)
	{
		return;
	}
	team = self->client->sess.sessionTeam;
	if (team != TEAM_AXIS && team != TEAM_ALLIES)
	{
		return;
	}
	/* Only real kills by an enemy, unless _anydeath: no tag farming with
	 * /kill, team kills or jumping off a cliff. */
	if (!cfg->dtAnyDeath)
	{
		if (!attacker || !attacker->client || attacker == self || OnSameTeam(self, attacker))
		{
			return;
		}
	}
	/* A swap (covert-ops uniform trick, MOD_SWAP_PLACES) is not a death
	 * worth a tag. */
	if (mod == MOD_SWAP_PLACES)
	{
		return;
	}

	/* Cap: make room by removing the oldest tag. */
	if (vg_DT_Scan(-1, &oldest, &newest) >= cfg->dtMax && oldest)
	{
		vg_DT_Free(oldest, "cap");
	}

	/* Put the tag on the floor below the body (a player killed in the
	 * air drops it where he will land, not in mid-air). */
	VectorCopy(self->r.currentOrigin, start);
	VectorCopy(start, end);
	end[2] -= 4096.0f;
	trap_Trace(&tr, start, tmins, tmaxs, end, self->s.number, MASK_SOLID);
	if (tr.startsolid || tr.allsolid)
	{
		VectorCopy(start, tr.endpos);
	}

	tag            = G_Spawn();
	tag->classname = VG_DT_CLASSNAME;
	/* ET_GAMEMODEL, not ET_GENERAL: both are drawn by CG_General, but
	 * only ET_GAMEMODEL honours a per-axis scale in s.angles2 (see
	 * VG_DT_SCALE). No frames, skin or animation fields are set, so the
	 * misc_gamemodel animation code in CG_General stays idle. */
	tag->s.eType   = ET_GAMEMODEL;
	VectorSet(tag->s.angles2, VG_DT_SCALE, VG_DT_SCALE, VG_DT_SCALE);
	tag->s.modelindex = G_ModelIndex(team == TEAM_AXIS ? VG_DT_MODEL_AXIS : VG_DT_MODEL_ALLIES);
	tag->count            = team;
	tag->count2           = self->client->pers.connectTime;
	tag->s.otherEntityNum = self->s.number;
	tag->s.time           = level.time;

	/* Hover above the floor, upright, spinning and bobbing (see the file
	 * comment and the VG_DT_* constants). G_SetOrigin sets s.pos to
	 * TR_STATIONARY and r.currentOrigin to the hover point; s.pos is then
	 * turned into a sine bob around that point. The server never evaluates
	 * s.pos for an ET_GAMEMODEL entity, so r.currentOrigin - and with it the
	 * pick-up box below - stays fixed while only the drawn model moves. */
	tr.endpos[2] += VG_DT_HOVER;
	G_SetOrigin(tag, tr.endpos);
	tag->s.pos.trType     = TR_SINE;
	tag->s.pos.trTime     = level.time;
	tag->s.pos.trDuration = VG_DT_BOB_MS;
	VectorSet(tag->s.pos.trDelta, 0.0f, 0.0f, VG_DT_BOB_AMP);
	/* Spin around the yaw axis; cgame interpolates s.apos itself. With
	 * pitch 0 the roll is applied in the yawed frame, so the plates stay
	 * upright while the yaw turns them. Random start yaw: several tags
	 * on one spot do not spin in lockstep. */
	tag->s.apos.trType = TR_LINEAR;
	tag->s.apos.trTime = level.time;
	VectorSet(tag->s.apos.trBase, 0.0f, (float)(rand() % 360), VG_DT_ROLL_UPRIGHT);
	VectorSet(tag->s.apos.trDelta, 0.0f, VG_DT_SPIN, 0.0f);
	VectorCopy(tag->s.apos.trBase, tag->r.currentAngles);

	/* Pick-up box: a little larger than the model, so walking over it
	 * always counts. CONTENTS_TRIGGER only - not solid, not shootable.
	 * The box is relative to the origin, which sits VG_DT_HOVER above
	 * the floor, so it is shifted down by that much: it spans the same
	 * floor -8 .. floor +24 (32 x 32 wide) as in every release before. */
	VectorSet(tag->r.mins, -16.0f, -16.0f, -8.0f - VG_DT_HOVER);
	VectorSet(tag->r.maxs, 16.0f, 16.0f, 24.0f - VG_DT_HOVER);
	tag->r.contents = CONTENTS_TRIGGER;
	tag->touch      = vg_DT_Touch;
	tag->think      = vg_DT_Expire;
	tag->nextthink  = level.time + cfg->dtLifetimeSec * 1000;

	trap_LinkEntity(tag);

	if (g_developer.integer)
	{
		G_Printf("VG_DogTag: drop tag=%d victim=%d team=%d attacker=%d pos=(%.0f %.0f %.0f)\n",
		         tag->s.number, self->s.number, team,
		         attacker ? (int)(attacker - g_entities) : -1,
		         (double)tr.endpos[0], (double)tr.endpos[1], (double)tr.endpos[2]);
	}
}

void vg_FunD_DogTagRevived(gentity_t *ent)
{
	gentity_t *oldest, *newest;

	if (!vg_FunD_Cfg()->dtOn || !vg_FunD_Cfg()->dtReviveRemoves || !ent || !ent->client)
	{
		return;
	}
	/* The tag of the death this revive undoes = the newest one of this
	 * player (an older one from an earlier death stays collectable). */
	if (vg_DT_Scan(ent->s.number, &oldest, &newest) > 0 && newest
	    && newest->count2 == ent->client->pers.connectTime)
	{
		vg_DT_Free(newest, "revived");
	}
}

static void vg_DT_RemoveAll(const char *why)
{
	int       i;
	gentity_t *e;

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		e = &g_entities[i];
		if (e->inuse && e->classname && !Q_stricmp(e->classname, VG_DT_CLASSNAME))
		{
			vg_DT_Free(e, why);
		}
	}
}

/**
 * @brief Top-3 line at the start of the intermission (only if anybody
 *        collected a tag), so the "Soul Collector" of the map is named.
 */
static void vg_DT_PrintRanking(void)
{
	int  counts[MAX_CLIENTS], order[MAX_CLIENTS];
	int  i, shown = 0;
	char line[MAX_STRING_CHARS];

	for (i = 0; i < level.maxclients && i < MAX_CLIENTS; i++)
	{
		counts[i] = (level.clients[i].pers.connected == CON_CONNECTED) ? level.clients[i].pers.vgDogTags : 0;
	}
	vg_FunDCore_RankDescending(counts, i, order);

	line[0] = '\0';
	for (i = 0; i < 3 && i < level.maxclients; i++)
	{
		if (counts[order[i]] <= 0)
		{
			break;
		}
		if (line[0])
		{
			Q_strcat(line, sizeof(line), "^7, ");
		}
		Q_strcat(line, sizeof(line), va("%d. %s^7 %d", i + 1, level.clients[order[i]].pers.netname, counts[order[i]]));
		shown++;
	}
	if (shown)
	{
		trap_SendServerCommand(-1, va("chat \"%s\"", vg_Tr("^3Dog tags^7: %s", line)));
		G_LogPrintf("VG_DogTag: ranking %s\n", line);
	}
}

/* ------------------------------------------------------------------ */
/* Dog tags in the ET player stats (v0.15.0)                          */
/* ------------------------------------------------------------------ */

/**
 * @brief Collect the per-client tally into plain arrays (index = client
 *        number) for the SDK-free rules in bg_vg_dogtags.c.
 *
 * Eligible = connected and on Axis or Allies: spectators have no
 * scoreboard column, cannot win the award and are not logged (a player
 * who moved to spectator keeps his pers tally, but his match is over as
 * far as the stats are concerned - the same rule the stock awards use
 * with sessionTeam).
 *
 * @return the number of slots filled (level.maxclients, capped)
 */
static int vg_DT_Snapshot(int *eligible, int *collected, int *denied)
{
	int i, n = level.maxclients < MAX_CLIENTS ? level.maxclients : MAX_CLIENTS;

	for (i = 0; i < n; i++)
	{
		gclient_t *c = &level.clients[i];

		eligible[i] = c->pers.connected == CON_CONNECTED
		              && (c->sess.sessionTeam == TEAM_AXIS || c->sess.sessionTeam == TEAM_ALLIES);
		collected[i] = eligible[i] ? c->pers.vgDogTags : 0;
		denied[i]    = eligible[i] ? c->pers.vgDogTagsDenied : 0;
	}
	return n;
}

void vg_FunDT_SendScores(gentity_t *ent)
{
	int  eligible[MAX_CLIENTS], collected[MAX_CLIENTS], denied[MAX_CLIENTS];
	char cmd[MAX_STRING_CHARS];
	int  n;

	/* Feature off: send nothing at all, so a cup or non-dog-tag server
	 * puts exactly the stock bytes on the wire (owner requirement). */
	if (!vg_FunD_Cfg()->dtOn || !ent || !ent->client)
	{
		return;
	}
	/* Bots never draw a scoreboard; skip the useless command. */
	if (ent->r.svFlags & SVF_BOT)
	{
		return;
	}
	n = vg_DT_Snapshot(eligible, collected, denied);
	/* MAX_STRING_CHARS (1024) holds 64 clients at the clamp limit (see
	 * VG_DTS_MAX_COUNT); -1 would mean a cut command, which the builder
	 * already emptied, so nothing is sent then. */
	if (vg_DTS_BuildScoreCmd(cmd, sizeof(cmd), eligible, collected, denied, n) >= 0)
	{
		trap_SendServerCommand(ent - g_entities, cmd);
	}
}

const char *vg_FunDT_WsTail(gentity_t *target)
{
	/* Static: the callers paste it straight into one va()/CP() call;
	 * va()'s own buffers are already used by G_createStats there. */
	static char tail[32];

	tail[0] = '\0';
	if (!vg_FunD_Cfg()->dtOn || !target || !target->client)
	{
		return tail;
	}
	vg_DTS_BuildWsTail(tail, sizeof(tail), target->client->pers.vgDogTags, target->client->pers.vgDogTagsDenied);
	return tail;
}

void vg_FunDT_AppendEndgameAward(char *buffer, int size)
{
	int eligible[MAX_CLIENTS], collected[MAX_CLIENTS], denied[MAX_CLIENTS];
	int n, w;

	/* Off: no extra triple, CS_ENDGAME_STATS stays byte-identical to
	 * stock, and the cgame (which reads the triple only when present)
	 * shows no "Soul Collector" line. */
	if (!vg_FunD_Cfg()->dtOn)
	{
		return;
	}
	n = vg_DT_Snapshot(eligible, collected, denied);
	w = vg_DTS_Winner(collected, denied, eligible, n);
	if (w >= 0)
	{
		/* "<clientNum> <value> <team>" like every stock award; the value
		 * is the collected count the debriefing shows in brackets. */
		Q_strcat(buffer, size, va("%i %i %i ", w, vg_DTS_Clamp(collected[w]), level.clients[w].sess.sessionTeam));
	}
	else
	{
		/* Stock "nobody" encoding: client -1, team TEAM_FREE = hidden. */
		Q_strcat(buffer, size, "-1 0 0 ");
	}
}

/**
 * @brief games.log stats block at the start of the intermission: one
 *        line per player on a team, then a trailer with the line count
 *        so a parser can tell a complete block from a cut log.
 *
 * Contract (docs/VG_FUN_MODE.md "Dog tags in the stats", parsed by the
 * website): see vg_DTS_FormatStatsLine. The GUID is the guid_sha256 that
 * WolfGuard and /vg_link report (players.guid on the website), never the
 * raw cl_guid; bots get "bot", a client without a valid GUID "-".
 */
static void vg_DT_LogStats(void)
{
	int  eligible[MAX_CLIENTS], collected[MAX_CLIENTS], denied[MAX_CLIENTS];
	int  i, n, lines = 0;
	char guid[VG_LINK_G_LEN + 1];
	char line[MAX_STRING_CHARS];

	n = vg_DT_Snapshot(eligible, collected, denied);
	for (i = 0; i < n; i++)
	{
		gentity_t *e = &g_entities[i];
		gclient_t *c = &level.clients[i];

		if (!eligible[i])
		{
			continue;
		}
		if (e->r.svFlags & SVF_BOT)
		{
			Q_strncpyz(guid, "bot", sizeof(guid));
		}
		else if (!vg_Link_GuidValid(c->pers.cl_guid) || vg_Link_GuidHash(c->pers.cl_guid, guid) != 0)
		{
			Q_strncpyz(guid, "-", sizeof(guid));
		}
		vg_DTS_FormatStatsLine(line, sizeof(line), i, c->sess.sessionTeam == TEAM_AXIS ? "axis" : "allies",
		                       collected[i], denied[i], guid, vg_Fun_ModeString(), c->pers.netname);
		G_LogPrintf("VG_DogTag: %s\n", line);
		lines++;
	}
	G_LogPrintf("VG_DogTag: stats end players=%d\n", lines);
}

void vg_FunDT_Frame(void)
{
	const vg_fund_cfg_t *cfg = vg_FunD_Cfg();

	if (s_dtPrevOn && !cfg->dtOn)
	{
		vg_DT_RemoveAll("featureoff");
	}
	s_dtPrevOn = cfg->dtOn;

	if (!level.intermissiontime)
	{
		s_dtRankPrinted = qfalse;
	}
	else if (!s_dtRankPrinted)
	{
		s_dtRankPrinted = qtrue;
		if (cfg->dtOn)
		{
			vg_DT_PrintRanking();
			/* Same moment as the ranking and as G_BuildEndgameStats
			 * (intermission start): the tally is final, nobody can pick
			 * up a tag during the intermission. */
			vg_DT_LogStats();
		}
	}
}

void vg_FunDT_List(void)
{
	int       i, n = 0;
	gentity_t *e;

	for (i = MAX_CLIENTS; i < level.num_entities; i++)
	{
		e = &g_entities[i];
		if (e->inuse && e->classname && !Q_stricmp(e->classname, VG_DT_CLASSNAME))
		{
			G_Printf("VG_DogTag: tag=%d victim=%d team=%d age=%dms expires_in=%dms pos=(%.0f %.0f %.0f)\n",
			         i, e->s.otherEntityNum, e->count, level.time - e->s.time, e->nextthink - level.time,
			         (double)e->r.currentOrigin[0], (double)e->r.currentOrigin[1], (double)e->r.currentOrigin[2]);
			n++;
		}
	}
	G_Printf("VG_DogTag: %d tag(s) lying\n", n);
}

void vg_DogTags_Cmd(gentity_t *ent, unsigned int dwCommand, int value)
{
	int counts[MAX_CLIENTS], order[MAX_CLIENTS];
	int i, n;

	(void)dwCommand;
	(void)value;

	if (!vg_FunD_Cfg()->dtOn)
	{
		CP(va("print \"%s\n\"", vg_Tr("Dog tags are disabled on this server (fun mode feature: vg_fun 1 + vg_fun_dogtags 1).")));
		return;
	}

	n = level.maxclients < MAX_CLIENTS ? level.maxclients : MAX_CLIENTS;
	for (i = 0; i < n; i++)
	{
		counts[i] = (level.clients[i].pers.connected == CON_CONNECTED) ? level.clients[i].pers.vgDogTags : -1;
	}
	vg_FunDCore_RankDescending(counts, n, order);

	CP(va("print \"%s\n\"", vg_Tr("^3Dog tags this map^7 (collected / denied):")));
	for (i = 0; i < n; i++)
	{
		gclient_t *c = &level.clients[order[i]];

		if (counts[order[i]] < 0)
		{
			break;     /* not connected: sorted to the end */
		}
		if (c->sess.sessionTeam != TEAM_AXIS && c->sess.sessionTeam != TEAM_ALLIES)
		{
			continue;
		}
		/* Table row: numbers and a name only, nothing to translate, so
		 * plain va() (docs/I18N.md: tables are sent as plain text). */
		CP(va("print \"  %3d / %-3d  %s\n\"", c->pers.vgDogTags, c->pers.vgDogTagsDenied, c->pers.netname));
	}
}
