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
 * g_vg_fun_sprees.c — fun-mode features around kills and deaths
 * (group C, v0.13.0), server side only:
 *
 *   announcements   vg_fun_sprees (bitmask), _step, _ended_min,
 *                   _multikill_ms, _revive_step, _print, _maxpersec,
 *                   _sound_spree/_multikill/_firstblood/_revenge/
 *                   _ended/_revive
 *   killer info     vg_fun_killerhp (bitmask), _unitspermetre
 *   fear            vg_fun_fear (window in ms), _announce, _xp
 *
 * Everything is off by default and cup-locked: the cvars are read
 * through vg_Fun_Get* (cup default = off whenever vg_fun is 0), once
 * per server frame into s_sp (vg_FunC_SpreesRefresh), so the hooks in
 * player_die / Cmd_Kill_f / the revive code only read the cache.
 *
 * Why text first: the catalogue's voice announcer needs new sounds,
 * and VanguardMod ships no assets from other mods. So every event is a
 * translatable text line (EN+DE, docs/I18N.md); each family has an
 * optional sound cvar that may name any sound file the clients have
 * (stock WET/ETL sounds such as sound/misc/referee.wav or
 * sound/osp/fight.wav, or a server pk3 with own CC0 voice lines).
 *
 * State lives in a module-static per-slot table (like s_fm in
 * g_vg_funmods.c) instead of new gclient_t fields, so the shared
 * g_local.h does not grow for a feature that is off on most servers.
 * The table is cleared on every map start (vg_FunC_SpreesInit) and per
 * slot on disconnect, so a new player in a slot never inherits a spree
 * or a revenge target.
 *
 * Log lines: every announcement also writes "VG_Spree: <kind> ..." to
 * games.log (always, not only with g_developer): stats tools can count
 * sprees, and the headless smoke test tests/fun_c/smoke.sh checks them.
 *
 * Clean-room note: sprees, multikills, first blood, revenge, killer HP
 * and "g_fear" exist in other ET mods (Jaymod, ETPub, NoQuarter,
 * N!tmod); only their public behaviour descriptions were used.
 */

#include "g_local.h"
#include "g_vanguard.h"
#include "bg_vg_i18n.h"          /* vg_Tr: translatable player texts */
#include "g_vg_fun_c_core.h"     /* SDK-free rules, unit-tested      */

/* ------------------------------------------------------------------ */
/* Cache                                                              */
/* ------------------------------------------------------------------ */

/* Sound families, index into vg_sprees_t.sound[]. */
enum
{
	VG_SPS_SPREE = 0,
	VG_SPS_MULTIKILL,
	VG_SPS_FIRSTBLOOD,
	VG_SPS_REVENGE,
	VG_SPS_ENDED,
	VG_SPS_REVIVE,
	VG_SPS_COUNT
};

/* Cvar names of the sound families, same order as the enum. */
static const char *s_soundCvars[VG_SPS_COUNT] =
{
	"vg_fun_sprees_sound_spree",
	"vg_fun_sprees_sound_multikill",
	"vg_fun_sprees_sound_firstblood",
	"vg_fun_sprees_sound_revenge",
	"vg_fun_sprees_sound_ended",
	"vg_fun_sprees_sound_revive"
};

/* A configured announcement sound. path is the cvar value as typed;
 * ok says whether it passed the checks (see vg_SP_CheckSound), which
 * run only when the value changes, not per frame. */
typedef struct
{
	char     path[MAX_QPATH];
	qboolean ok;
} vg_sprees_sound_t;

typedef struct
{
	int flags;            /* vg_fun_sprees bitmask (VG_SPREE_F_*), 0 = off      */
	int step;             /* kills between two spree lines, 2..50               */
	int endedMin;         /* shortest spree whose end is announced, 2..100      */
	int multikillMs;      /* multikill window in ms, 500..10000                 */
	int reviveStep;       /* revives between two revive-spree lines, 2..50      */
	int print;            /* 0 popup (cpm), 1 centre (cp), 2 chat               */
	int maxPerSec;        /* server-wide announcement cap per second, 1..20     */

	int   killerHp;       /* vg_fun_killerhp bitmask, 0 = off                    */
	float unitsPerMetre;  /* distance scale, 8..200                             */

	int      fearMs;      /* vg_fun_fear window in ms, 0 = off, else 100..30000 */
	qboolean fearAnnounce;
	qboolean fearXp;

	vg_sprees_sound_t sound[VG_SPS_COUNT];
} vg_sprees_t;

static vg_sprees_t s_sp;

/* vg_fun_killerhp bits */
#define VG_KHP_HP       1   /* victim sees the killer's health         */
#define VG_KHP_DIST     2   /* victim sees the distance                */
#define VG_KHP_KILLER   4   /* the killer gets "you killed X from N m" */

/* Per-slot state. Only meaningful while the slot is in use. */
typedef struct
{
	int spreeKills;     /* enemy kills since the last death              */
	int spreeRevives;   /* revives since the last death (medics)         */
	int multiCount;     /* length of the running multikill chain         */
	int multiLast;      /* level.time of the last kill of that chain     */
	int revengeOn;      /* slot + 1 of the enemy who killed us last, 0   */
} vg_sprees_client_t;

static vg_sprees_client_t s_spc[MAX_CLIENTS];

/* Map-wide state. */
static qboolean s_firstBloodDone;
/* Times of the last announcements for the per-second cap (ring). */
#define VG_SP_RATE_RING 20
static int s_annTimes[VG_SP_RATE_RING];
static int s_annHead;

/* ------------------------------------------------------------------ */
/* Refresh                                                            */
/* ------------------------------------------------------------------ */

static int vg_SP_Clamp(int v, int lo, int hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

/**
 * @brief Check an announcement sound path once per change.
 *
 * Accepted: a relative path under sound/ with a .wav or .ogg ending,
 * no quotes, semicolons, backslashes or "..", that exists in the
 * server's file system (pk3 or loose file). Why so strict: the value
 * becomes a configstring the engine sends to every client
 * (G_SoundIndex), and a non-existing file would make every client
 * print a warning on each announcement. The admin gets one console
 * line per rejected value.
 */
static void vg_SP_CheckSound(vg_sprees_sound_t *snd, const char *cvarName, const char *value)
{
	fileHandle_t f;
	int          len, n;

	if (!Q_stricmp(snd->path, value))
	{
		return;   /* unchanged: keep the earlier verdict */
	}
	Q_strncpyz(snd->path, value, sizeof(snd->path));
	snd->ok = qfalse;

	if (!value[0])
	{
		return;   /* "" = no sound, the default */
	}
	n = (int)strlen(value);
	if (Q_stricmpn(value, "sound/", 6) || strchr(value, '"') || strchr(value, ';')
	    || strchr(value, '\\') || strstr(value, "..") || n < 10
	    || (Q_stricmp(value + n - 4, ".wav") && Q_stricmp(value + n - 4, ".ogg")))
	{
		G_Printf("VG_Spree: %s \"%s\" ignored (must be sound/....wav or .ogg)\n", cvarName, value);
		return;
	}
	len = trap_FS_FOpenFile(value, &f, FS_READ);
	if (len <= 0)
	{
		if (len == 0)
		{
			trap_FS_FCloseFile(f);
		}
		G_Printf("VG_Spree: %s \"%s\" ignored (file not found)\n", cvarName, value);
		return;
	}
	trap_FS_FCloseFile(f);
	snd->ok = qtrue;
}

void vg_FunC_SpreesRefresh(void)
{
	char buf[MAX_QPATH];
	int  i;

	s_sp.flags       = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees", 0), 0, VG_SPREE_F_ALL);
	s_sp.step        = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_step", 5), 2, 50);
	s_sp.endedMin    = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_ended_min", 5), 2, 100);
	s_sp.multikillMs = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_multikill_ms", 3000), 500, 10000);
	s_sp.reviveStep  = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_revive_step", 5), 2, 50);
	s_sp.print       = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_print", 0), 0, 2);
	s_sp.maxPerSec   = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_sprees_maxpersec", 4), 1, 20);

	s_sp.killerHp      = vg_SP_Clamp(vg_Fun_GetInt("vg_fun_killerhp", 0), 0, 7);
	s_sp.unitsPerMetre = Com_Clamp(8.0f, 200.0f, vg_Fun_GetFloat("vg_fun_killerhp_unitspermetre", 40.0f));

	/* Fear: 0 or less = off, any other value clamped. Below 100 ms the
	 * window could not even cover one server frame at sv_fps 20; above
	 * 30 s every /kill of a long fight would be credited. */
	s_sp.fearMs = vg_Fun_GetInt("vg_fun_fear", 0);
	s_sp.fearMs = s_sp.fearMs > 0 ? vg_SP_Clamp(s_sp.fearMs, 100, 30000) : 0;
	s_sp.fearAnnounce = vg_Fun_GetInt("vg_fun_fear_announce", 1) ? qtrue : qfalse;
	s_sp.fearXp       = vg_Fun_GetInt("vg_fun_fear_xp", 1) ? qtrue : qfalse;

	/* Sounds: only meaningful while announcements are on; skipping the
	 * reads otherwise keeps the per-frame cost of an "off" server at
	 * the three toggles above. */
	if (s_sp.flags)
	{
		for (i = 0; i < VG_SPS_COUNT; i++)
		{
			vg_Fun_GetString(s_soundCvars[i], "", buf, sizeof(buf));
			vg_SP_CheckSound(&s_sp.sound[i], s_soundCvars[i], buf);
		}
	}
}

void vg_FunC_SpreesInit(void)
{
	/* New map or map_restart (also warmup -> match): a fresh round, so
	 * no spree survives and first blood is up for grabs again. The
	 * sound verdicts are reset too: the file system may have changed
	 * with the map (a map pk3 with own sounds). */
	Com_Memset(s_spc, 0, sizeof(s_spc));
	Com_Memset(s_annTimes, 0, sizeof(s_annTimes));
	Com_Memset(s_sp.sound, 0, sizeof(s_sp.sound));
	s_annHead        = 0;
	s_firstBloodDone = qfalse;
}

void vg_FunC_SpreesClientDisconnect(int clientNum)
{
	int i;

	if (clientNum < 0 || clientNum >= MAX_CLIENTS)
	{
		return;
	}
	Com_Memset(&s_spc[clientNum], 0, sizeof(s_spc[clientNum]));
	/* Nobody may take revenge on a player who left: the next player in
	 * that slot did not kill anyone. */
	for (i = 0; i < MAX_CLIENTS; i++)
	{
		if (s_spc[i].revengeOn == clientNum + 1)
		{
			s_spc[i].revengeOn = 0;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Output                                                             */
/* ------------------------------------------------------------------ */

/**
 * @brief Server-wide cap: may one more announcement go out now?
 *        Kills come in bursts (a panzer into a group, an airstrike):
 *        without a cap one explosion could print a screenful of
 *        multikill and spree-ended lines. Lines over the cap are
 *        dropped (still logged), never queued, so the chat cannot lag
 *        behind the game.
 */
static qboolean vg_SP_RateOk(void)
{
	int i, recent = 0;

	for (i = 0; i < VG_SP_RATE_RING; i++)
	{
		if (s_annTimes[i] && level.time - s_annTimes[i] < 1000 && s_annTimes[i] <= level.time)
		{
			recent++;
		}
	}
	if (recent >= s_sp.maxPerSec)
	{
		return qfalse;
	}
	s_annTimes[s_annHead] = level.time ? level.time : 1;
	s_annHead             = (s_annHead + 1) % VG_SP_RATE_RING;
	return qtrue;
}

/**
 * @brief Send one announcement (an already encoded vg_Tr text) to
 *        everybody, play the family's sound and log it.
 * @param kind   short tag for the log line ("spree", "multikill", ...)
 * @param snd    VG_SPS_* sound family
 * @param text   vg_Tr segment(s)
 * @param who    slot the event is about (for the log)
 * @param count  the number in the event (kills, chain length, ...)
 */
static void vg_SP_Announce(const char *kind, int snd, const char *text, int who, int count)
{
	if (!vg_SP_RateOk())
	{
		G_LogPrintf("VG_Spree: %s client=%d count=%d dropped=ratecap\n", kind, who, count);
		return;
	}

	switch (s_sp.print)
	{
	case 1:
		trap_SendServerCommand(-1, va("cp \"%s\"", text));
		break;
	case 2:
		/* "chat" lines go to the chat area and the console. No
		 * sender argument: cgame then treats it as a console message
		 * (clientNum -1), so no player is shown as the author. */
		trap_SendServerCommand(-1, va("chat \"%s\"", text));
		break;
	default:
		trap_SendServerCommand(-1, va("cpm \"%s\n\"", text));
		break;
	}

	if (snd >= 0 && snd < VG_SPS_COUNT && s_sp.sound[snd].ok)
	{
		G_globalSound(s_sp.sound[snd].path);
	}

	G_LogPrintf("VG_Spree: %s client=%d count=%d text=%s\n", kind, who, count, vg_TrEnglish(text));
}

/* ------------------------------------------------------------------ */
/* Kill / death / revive hooks                                        */
/* ------------------------------------------------------------------ */

/**
 * @brief Spree tier line. One whole sentence per tier, because German
 *        (and any other language) needs the full sentence to translate
 *        "is on a rampage" naturally (docs/I18N.md).
 */
static const char *vg_SP_SpreeText(int tier, const char *name, int kills)
{
	switch (tier)
	{
	case 1:  return vg_Tr("^3%s^3 is on a killing spree! ^7(%d kills)", name, kills);
	case 2:  return vg_Tr("^3%s^3 is on a rampage! ^7(%d kills)", name, kills);
	case 3:  return vg_Tr("^3%s^3 is dominating! ^7(%d kills)", name, kills);
	case 4:  return vg_Tr("^3%s^3 is unstoppable! ^7(%d kills)", name, kills);
	case 5:  return vg_Tr("^1%s^1 is godlike! ^7(%d kills)", name, kills);
	default: return vg_Tr("^1%s^1 is legendary! ^7(%d kills)", name, kills);
	}
}

static const char *vg_SP_MultikillText(int idx, const char *name, int chain)
{
	switch (idx)
	{
	case 0:  return vg_Tr("^3Double kill!^7 %s", name);
	case 1:  return vg_Tr("^3Triple kill!^7 %s", name);
	case 2:  return vg_Tr("^3Multi kill!^7 %s^7 (%d)", name, chain);
	case 3:  return vg_Tr("^1Mega kill!^7 %s^7 (%d)", name, chain);
	default: return vg_Tr("^1Monster kill!^7 %s^7 (%d)", name, chain);
	}
}

/*
 * Called from player_die once per real death (after the PM_DEAD early
 * return, inside the GS_PLAYING block, so warmup kills and the second
 * "death" of a gibbed body never count).
 *
 * Rules:
 *   - every death ends the victim's kill and revive spree and his
 *     multikill chain; a spree of at least _ended_min kills is
 *     announced as ended (by the enemy who killed him, or "ended" for
 *     suicides, world and team kills);
 *   - only ENEMY kills count for the attacker: team kills and self
 *     kills never feed a spree, a multikill or first blood;
 *   - revenge: the victim remembers the enemy who killed him; killing
 *     that enemy later (before being killed by someone else) is
 *     announced once.
 */
void vg_FunC_SpreesPlayerDie(gentity_t *self, gentity_t *attacker, int meansOfDeath)
{
	int                victim;
	int                killer = -1;
	vg_sprees_client_t *v, *k = NULL;
	char               vName[MAX_NETNAME], kName[MAX_NETNAME];

	(void)meansOfDeath;

	if (!s_sp.flags || !self || !self->client)
	{
		return;
	}
	victim = (int)(self - g_entities);
	if (victim < 0 || victim >= MAX_CLIENTS)
	{
		return;
	}
	v = &s_spc[victim];
	Q_strncpyz(vName, self->client->pers.netname, sizeof(vName));

	if (attacker && attacker->client && attacker != self && !OnSameTeam(self, attacker))
	{
		killer = (int)(attacker - g_entities);
		k      = &s_spc[killer];
		Q_strncpyz(kName, attacker->client->pers.netname, sizeof(kName));
	}

	/* 1. The victim's spree ends. */
	if ((s_sp.flags & VG_SPREE_F_ENDED) && v->spreeKills >= s_sp.endedMin)
	{
		if (k)
		{
			vg_SP_Announce("ended", VG_SPS_ENDED,
			               vg_Tr("^7%s^7 ended ^3%s^7's killing spree ^7(%d kills)", kName, vName, v->spreeKills),
			               victim, v->spreeKills);
		}
		else
		{
			vg_SP_Announce("ended", VG_SPS_ENDED,
			               vg_Tr("^3%s^7's killing spree is over ^7(%d kills)", vName, v->spreeKills),
			               victim, v->spreeKills);
		}
	}
	v->spreeKills   = 0;
	v->spreeRevives = 0;
	v->multiCount   = 0;

	if (!k)
	{
		return;   /* no enemy credit: nothing else to count */
	}

	/* 2. First blood: the first enemy kill of the round. */
	if (!s_firstBloodDone)
	{
		s_firstBloodDone = qtrue;
		if (s_sp.flags & VG_SPREE_F_FIRSTBLOOD)
		{
			vg_SP_Announce("firstblood", VG_SPS_FIRSTBLOOD,
			               vg_Tr("^1First blood:^7 %s^7 killed %s", kName, vName), killer, 1);
		}
	}

	/* 3. Revenge: the victim was the last enemy who killed the killer. */
	if (k->revengeOn == victim + 1)
	{
		k->revengeOn = 0;
		if (s_sp.flags & VG_SPREE_F_REVENGE)
		{
			vg_SP_Announce("revenge", VG_SPS_REVENGE,
			               vg_Tr("^3Revenge!^7 %s^7 got even with %s", kName, vName), killer, 1);
		}
	}
	/* The victim now wants revenge on his killer (replaces an older
	 * target: revenge is about the LAST one who got you). */
	v->revengeOn = killer + 1;

	/* 4. The killer's spree and multikill chain. */
	k->spreeKills++;
	k->multiCount = vg_FunC_MultikillNext(k->multiCount, k->multiLast, level.time, s_sp.multikillMs);
	k->multiLast  = level.time;

	if (s_sp.flags & VG_SPREE_F_MULTIKILL)
	{
		int idx = vg_FunC_MultikillName(k->multiCount);

		if (idx >= 0)
		{
			vg_SP_Announce("multikill", VG_SPS_MULTIKILL,
			               vg_SP_MultikillText(idx, kName, k->multiCount), killer, k->multiCount);
		}
	}
	if (s_sp.flags & VG_SPREE_F_SPREE)
	{
		int tier = vg_FunC_SpreeTier(k->spreeKills, s_sp.step);

		if (tier)
		{
			vg_SP_Announce("spree", VG_SPS_SPREE,
			               vg_SP_SpreeText(tier, kName, k->spreeKills), killer, k->spreeKills);
		}
	}
}

/*
 * Called after a successful revive of a teammate (Weapon_Syringe, only
 * during GS_PLAYING like the stock revive XP). Teamkilled players count
 * too: the medic still did the work, and the revive-spree is about the
 * medic, not about the score.
 */
void vg_FunC_SpreesRevive(gentity_t *medic, gentity_t *revived)
{
	int                m;
	vg_sprees_client_t *c;

	if (!(s_sp.flags & VG_SPREE_F_REVIVES) || !medic || !medic->client || !revived
	    || g_gamestate.integer != GS_PLAYING)
	{
		return;
	}
	m = (int)(medic - g_entities);
	if (m < 0 || m >= MAX_CLIENTS)
	{
		return;
	}
	c = &s_spc[m];
	c->spreeRevives++;
	if (vg_FunC_SpreeTier(c->spreeRevives, s_sp.reviveStep))
	{
		vg_SP_Announce("revive", VG_SPS_REVIVE,
		               vg_Tr("^2%s^2 is on a revive spree! ^7(%d revives)", medic->client->pers.netname, c->spreeRevives),
		               m, c->spreeRevives);
	}
}

/* ------------------------------------------------------------------ */
/* Killer info                                                        */
/* ------------------------------------------------------------------ */

/*
 * Replaces the stock "Killed by X" centre print in player_die when
 * vg_fun_killerhp is on: the victim also reads the killer's remaining
 * health and/or the distance, e.g. "Killed by X (37 HP, 24 m)".
 * Returns qfalse when off, so the caller sends the stock line.
 *
 * Health: the killer's current health, at least 0 (both can die in
 * the same frame, e.g. a grenade duel; "0 HP" then says exactly that).
 * Distance: between the two origins at the moment of death, in metres
 * (vg_fun_killerhp_unitspermetre, default 40: a player is 72 units,
 * ~1.8 m, tall).
 *
 * Not for cup: it is information the victim would not have; the cup
 * lock (vg_fun 0) keeps the stock line.
 */
qboolean vg_FunC_KillerInfo(gentity_t *self, gentity_t *attacker)
{
	int hp, m;

	if (!s_sp.killerHp || !self || !self->client || !attacker || !attacker->client || attacker == self)
	{
		return qfalse;
	}

	hp = attacker->health > 0 ? attacker->health : 0;
	m  = vg_FunC_Metres(Distance(self->r.currentOrigin, attacker->r.currentOrigin), s_sp.unitsPerMetre);

	/* Three whole sentences instead of glued pieces (i18n rule). */
	if ((s_sp.killerHp & VG_KHP_HP) && (s_sp.killerHp & VG_KHP_DIST))
	{
		trap_SendServerCommand(self - g_entities, va("cp \"%s\" 1",
		                       vg_Tr("Killed by %s^7 (^1%d HP^7, %d m)", attacker->client->pers.netname, hp, m)));
	}
	else if (s_sp.killerHp & VG_KHP_HP)
	{
		trap_SendServerCommand(self - g_entities, va("cp \"%s\" 1",
		                       vg_Tr("Killed by %s^7 (^1%d HP^7)", attacker->client->pers.netname, hp)));
	}
	else if (s_sp.killerHp & VG_KHP_DIST)
	{
		trap_SendServerCommand(self - g_entities, va("cp \"%s\" 1",
		                       vg_Tr("Killed by %s^7 (%d m)", attacker->client->pers.netname, m)));
	}
	else
	{
		/* Only the killer bit: the victim keeps the stock line. */
		trap_SendServerCommand(self - g_entities, va("cp \"Killed by %s\" 1", attacker->client->pers.netname));
	}

	/* Killer side as a popup, so it does not hide his own centre
	 * prints (objective messages, "You have been revived"). Bots get
	 * nothing: they have no screen, and it saves reliable commands. */
	if ((s_sp.killerHp & VG_KHP_KILLER) && !(attacker->r.svFlags & SVF_BOT) && !OnSameTeam(self, attacker))
	{
		trap_SendServerCommand(attacker - g_entities, va("cpm \"%s\n\"",
		                       vg_Tr("You killed %s^7 from %d m", self->client->pers.netname, m)));
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Fear                                                               */
/* ------------------------------------------------------------------ */

/*
 * Called by Cmd_Kill_f after its stock refusals (pause, frozen, spawn
 * shield, already dead, spectator/limbo), right before the stock
 * suicide. When the player was hurt by a living-or-dead ENEMY player
 * within the last vg_fun_fear ms, this function performs the death
 * itself with that enemy as the killer and returns qtrue (the caller
 * then returns); otherwise it returns qfalse and the normal /kill
 * happens.
 *
 * Why: a player who is about to die and quickly types /kill denies
 * the enemy his kill, his XP and the spree. With fear on, the kill
 * goes to the enemy who hurt him last, with the weapon that did it
 * (lasthurt_mod), so obituary, stats, XP and the sprees above treat
 * it like a normal kill.
 *
 * Details:
 *   - "enemy" = lasthurt_client is a connected player on the other
 *     team; self damage (own grenade, falling) and team damage reset
 *     nothing but simply do not count, because lasthurt_* then names
 *     oneself or a teammate.
 *   - inflictor = the killer too: player_die treats a death whose
 *     inflictor belongs to the victim's own team as a team kill.
 *   - damage passed to player_die = the health the victim had left,
 *     not the 100000 of the stock /kill (that number would end up in
 *     the killer's damage stats).
 *   - XP: G_AddKillSkillPoints like a real kill (vg_fun_fear_xp 1),
 *     body hit, no splash.
 */
qboolean vg_FunC_FearKill(gentity_t *ent)
{
	gclient_t *cl;
	gentity_t *killer;
	int       mod, leftHp;

	if (!s_sp.fearMs || !ent || !ent->client || g_gamestate.integer != GS_PLAYING)
	{
		return qfalse;
	}
	cl = ent->client;
	if (cl->lasthurt_client < 0 || cl->lasthurt_client >= MAX_CLIENTS
	    || cl->lasthurt_client == ent->s.number
	    || !vg_FunC_FearCounts(level.time, cl->lasthurt_time, s_sp.fearMs))
	{
		return qfalse;
	}
	killer = &g_entities[cl->lasthurt_client];
	if (!killer->inuse || !killer->client || killer->client->pers.connected != CON_CONNECTED
	    || OnSameTeam(ent, killer)
	    || (killer->client->sess.sessionTeam != TEAM_AXIS && killer->client->sess.sessionTeam != TEAM_ALLIES))
	{
		return qfalse;
	}
	mod = cl->lasthurt_mod;
	if (!IS_VALID_MOD(mod) || mod == MOD_SUICIDE || mod == MOD_SWITCHTEAM || mod == MOD_UNKNOWN)
	{
		return qfalse;
	}

	leftHp = ent->health > 0 ? ent->health : 0;

	/* The stock suicide's state changes (see Cmd_Kill_f), then the
	 * death with the enemy as attacker and inflictor. */
	ent->flags                                 &= ~FL_GODMODE;
	cl->ps.stats[STAT_HEALTH]                   = ent->health = 0;
	cl->ps.persistant[PERS_HWEAPON_USE]         = 0;
	ent->sound1to2                              = HR_NUM_HITREGIONS;   /* not a headshot kill */

	if (s_sp.fearXp)
	{
		/* Before player_die, like G_Damage does for a real kill. */
		G_AddKillSkillPoints(killer, (meansOfDeath_t)mod, HR_BODY, qfalse);
	}
	G_LogPrintf("VG_Fear: victim=%d killer=%d mod=%d ago=%d\n",
	            ent->s.number, killer->s.number, mod, level.time - cl->lasthurt_time);

	player_die(ent, killer, killer, leftHp, (meansOfDeath_t)mod);

	if (s_sp.fearAnnounce)
	{
		trap_SendServerCommand(-1, va("cpm \"%s\n\"",
		                       vg_Tr("^7%s^7 was scared to death by %s", cl->pers.netname, killer->client->pers.netname)));
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Info                                                               */
/* ------------------------------------------------------------------ */

/*
 * Entries for the active-feature list (/vg_funinfo, join line,
 * vg_status). Appended by the group-C info function in
 * g_vg_fun_insanity.c through this helper, so both files stay in one
 * place in vg_FM_BuildActiveList.
 */
void vg_FunC_SpreesAddInfo(char *buf, int size)
{
#define VG_SP_ADD(text) \
	do { if (buf[0]) { Q_strcat(buf, size, ", "); } Q_strcat(buf, size, (text)); } while (0)

	if (s_sp.flags)
	{
		VG_SP_ADD(vg_Tr("kill announcements"));
	}
	if (s_sp.killerHp)
	{
		VG_SP_ADD(vg_Tr("killer health on death"));
	}
	if (s_sp.fearMs)
	{
		VG_SP_ADD(vg_Tr("fear kills (%d ms)", s_sp.fearMs));
	}
#undef VG_SP_ADD
}
