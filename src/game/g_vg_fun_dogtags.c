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
 *
 * Model: the stock mine markers from W:ET pak0,
 * models/multiplayer/mine_marker/axis_marker.md3 and allied_marker.md3 —
 * small team-coloured pennants on a stand with their texture embedded in
 * the model (no skin needed, which an ET_GENERAL entity can not carry).
 * The model's pole lies along +X, so the tag is pitched -90 to stand
 * upright with the pennant on top (v0.13.0 QA fix; it lay flat before).
 * The tag shows the VICTIM's team flag: an Axis tag is what the Allies
 * hunt. It spins (s.apos TR_LINEAR, interpolated by cgame) so it reads
 * as a pickup and not as a spotted mine. Referenced by path only;
 * VanguardMod ships no asset for this. A real dog-tag model is a listed
 * follow-up (NoQuarter's model must not be reused, licence).
 *
 * Why ET_GENERAL with CONTENTS_TRIGGER and not an ET_ITEM: items need a
 * bg_itemlist entry, which is mirrored in cgame and would change the
 * item indices every client and demo relies on. G_TouchTriggers calls
 * the touch function of any CONTENTS_TRIGGER entity; the same pattern
 * as the thrown knife (g_vg_throwknife.c).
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

#define VG_DT_CLASSNAME     "vg_dogtag"
#define VG_DT_MODEL_AXIS    "models/multiplayer/mine_marker/axis_marker.md3"
#define VG_DT_MODEL_ALLIES  "models/multiplayer/mine_marker/allied_marker.md3"
/* Spin speed of a lying tag in degrees per second (yaw). */
#define VG_DT_SPIN          120.0f
/* Upright marker: the model's pole runs along +X (surface "pole" x
 * -6.3..28.5) and the pennant hangs on its far end (surface "flag" x
 * 10..28). Pitch -90 points +X straight UP, so the pole stands with the
 * pennant on top (rig-checked: +90 puts it under the floor, 0 lays it
 * flat). The pole's foot is 6.3 units behind the origin, so the origin
 * is raised by VG_DT_POLE_BASE to put the foot on the floor. See
 * vg_FunDT_PlayerDie. */
#define VG_DT_PITCH_UPRIGHT -90.0f
#define VG_DT_POLE_BASE     6.5f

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

	outcome = vg_FunDCore_TagOutcome(other->client->sess.sessionTeam, tag->count, cfg->dtDeny);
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
	tag->s.eType   = ET_GENERAL;
	tag->s.modelindex = G_ModelIndex(team == TEAM_AXIS ? VG_DT_MODEL_AXIS : VG_DT_MODEL_ALLIES);
	tag->count            = team;
	tag->count2           = self->client->pers.connectTime;
	tag->s.otherEntityNum = self->s.number;
	tag->s.time           = level.time;

	/* Stand the marker up (v0.13.0 QA: it lay flat). The mine marker's
	 * pole runs along the model's +X axis with the pennant on its far
	 * end: unpitched it lies on the ground. Pitch -90 turns +X straight
	 * up, so the pole stands with the pennant on top; the yaw spin then
	 * turns the pennant around the vertical pole (with pitch -90 the
	 * forward axis stays vertical and only right/up rotate with yaw).
	 * The origin is raised so the pole's foot is on the floor. */
	tr.endpos[2] += VG_DT_POLE_BASE;
	G_SetOrigin(tag, tr.endpos);
	/* Spin around the yaw axis; cgame interpolates s.apos itself. */
	tag->s.apos.trType = TR_LINEAR;
	tag->s.apos.trTime = level.time;
	VectorSet(tag->s.apos.trBase, VG_DT_PITCH_UPRIGHT, (float)(rand() % 360), 0.0f);
	VectorSet(tag->s.apos.trDelta, 0.0f, VG_DT_SPIN, 0.0f);
	VectorCopy(tag->s.apos.trBase, tag->r.currentAngles);

	/* Pick-up box: a little larger than the model, so walking over it
	 * always counts. CONTENTS_TRIGGER only — not solid, not shootable. */
	/* The origin sits VG_DT_POLE_BASE above the floor (upright marker),
	 * so the box is shifted down by that much: it spans the same floor
	 * -8 .. floor +24 as before the fix. */
	VectorSet(tag->r.mins, -16.0f, -16.0f, -8.0f - VG_DT_POLE_BASE);
	VectorSet(tag->r.maxs, 16.0f, 16.0f, 24.0f - VG_DT_POLE_BASE);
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
