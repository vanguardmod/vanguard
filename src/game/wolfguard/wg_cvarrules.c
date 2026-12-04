/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_cvarrules.c — named client cvar rule sets and the server-side
 * rate/snaps check (DESIGN.md §6.11.4, PHASE2.md MOD-12, v0.9.0).
 * Contract and precedence: wg_cvarrules.h. User docs: docs/CVAR_RULES.md.
 *
 * How a set is applied (per map):
 *
 *   G_InitGame        WG_Cvr_Init: register wg_cvarrules, reset state.
 *   first frame       WG_Cvr_Frame: decide the set (needs the netcode
 *                     profile, which vg_Netcode_Init registers AFTER
 *                     WG_Host_Init — reading it in WG_Cvr_Init could see
 *                     a not-yet-applied latched value), check that the
 *                     file exists, then queue with EXEC_APPEND:
 *                         wg_cvarrules_apply begin <name>
 *                         exec configs/vanguard_cvarrules_<name>.cfg
 *                         wg_cvarrules_apply end <name>
 *   "begin"           snapshot of level.svCvars (the rules in force
 *                     before the set).
 *   the exec          ETLegacy's sv_cvar adds/replaces rules.
 *   "end"             diff against the snapshot: which cvars did THIS
 *                     set add or change. Schedule the measurement.
 *   a later frame     (WG_CVR_SETTLE_MS after "end") measure CS_SVCVAR.
 *                     <= 960 bytes: log the set. > 960 bytes: refuse it
 *                     (gap G7): put back exactly the rules the set added
 *                     or changed, as they were before; everything else
 *                     (e.g. .config rules) stays. Then re-check rate/
 *                     snaps of every connected client.
 *
 * Why the measurement is deferred (found on the test rig): a map load
 * is often two game-module instances in a row. With a g_customConfig
 * .config, G_configSet queues the config's commands AND a
 * "map_restart 0 <GS_RESET>", so after an rcon "map" the command buffer
 * holds our markers, the .config's sv_cvar lines, the restart, and then
 * the markers of the restarted instance. Measuring at "end" logged a
 * configstring the .config changed right afterwards. One command-buffer
 * pass later everything has settled. A marker that reaches a module
 * instance which did not queue it is ignored (developer message only);
 * a repeated exec of the same set writes the same rules again. The
 * name-based refusal stays correct whatever ran in between.
 *
 * The engine runs a few game frames inside SV_SpawnServer right after
 * G_InitGame and only then reconnects the clients of the previous map,
 * so the exec is queued before any client of the new map exists.
 *
 * Grace period for the rate/snaps check (v0.9.0, fixed after rc1): the
 * rc1 regression on a cup server logged "cvar_violation ... cvar=snaps
 * value=20 src=userinfo" for EVERY connecting player. The server sees
 * the client's userinfo at ClientConnect, i.e. the client's own
 * defaults; the sv_cvar rules reach the client only as CS_SVCVAR in the
 * gamestate, and cgame enforces them (CG_ProcessCvars, every frame)
 * once it runs — after the connect-time check. So a clean client looked
 * like a violator for a moment. Now a client's userinfo is not judged
 * before WG_CVR_GRACE_MS after its ClientBegin; at the end of the grace
 * the CURRENT userinfo is checked (not the connect-time value), and
 * every later change is checked immediately as before (30 s line limit,
 * count= unchanged).
 */

#include "../g_local.h"
#include "wg_telemetry.h"     /* WG_Tel_ClientGuidHash (D9 pseudonym) */
#include "wg_players.h"       /* WG_Pl_NoteCvar (wg_players cv column) */
#include "wg_cvarrules.h"

/* Builds and publishes CS_SVCVAR from level.svCvars (g_svcmds.c, has
 * the v0.8.1 byte guard). Not declared in g_local.h upstream. */
void G_UpdateSvCvars(void);

/* Largest CS_SVCVAR a named set may produce. Same number as the
 * soft-budget warning of G_UpdateSvCvars (VG_SVCVAR_SOFT_BUDGET): the
 * hard limit is MAX_INFO_STRING (1024); 64 bytes head-room keep room for
 * a few hand-added rules and make the drop path in G_UpdateSvCvars
 * unreachable for a set this module accepted. */
#define WG_CVR_MAX_BYTES     960

/* Set names become part of a file path: letters, digits, '_' and '-'
 * only (no '/', no '.', so no path traversal), at most this long. */
#define WG_CVR_NAME_MAX      32

/* At most one cvar_violation line per slot and cvar in this interval;
 * same interval as the usercmd checks (wg_checks.c). Findings in
 * between are still counted (count=). */
#define WG_CVR_LOG_INTERVAL  30000

/* Delay between the end marker and the measurement (see the header):
 * one command-buffer pass is enough; half a second leaves margin. */
#define WG_CVR_SETTLE_MS     500

/* Grace period after ClientBegin before a client's rate/snaps userinfo
 * is judged (see the header). 10 s, chosen from what has to happen in
 * it: cgame applies the CS_SVCVAR rules in its first rendered frame
 * (CG_ProcessCvars runs every frame), the client sends the changed
 * userinfo with its next packet — but the engine's
 * sv_userInfoFloodProtect (on by default) holds back a userinfo that
 * arrives within 5 s of the previous one once the client is active, and
 * a connecting client often sends one right at begin (name, cl_guid,
 * ...). 5 s flood window + a few frames + network latency < 10 s, with
 * margin for a slow client still loading. A longer grace would only let
 * a real violator play longer unlogged; nothing is enforced here, so
 * 10 s of delay costs nothing. */
#define WG_CVR_GRACE_MS      10000

/* Longest value written into a cvar_violation line. */
#define WG_CVR_VALUE_MAX     32

/* The cvars the server can read from userinfo. Only these two: they are
 * the network cvars whose userinfo value is what the server actually
 * uses (a client cannot report one value and run another), so a finding
 * here needs no trust in the client. */
typedef enum
{
	WG_CVR_UI_RATE = 0,
	WG_CVR_UI_SNAPS,
	WG_CVR_UI_NUM
} wg_cvr_ui_t;

static const char *s_wg_cvr_uiNames[WG_CVR_UI_NUM] = { "rate", "snaps" };

typedef struct
{
	/* Value seen at the previous check, so a finding is counted when the
	 * value CHANGES into a violating one — not every time the client
	 * re-sends its userinfo for an unrelated reason (name change,
	 * team change, ...). "" = not checked yet / compliant. */
	char lastBad[WG_CVR_UI_NUM][WG_CVR_VALUE_MAX + 1];
	int  count[WG_CVR_UI_NUM];       /* findings this map (count=) */
	int  countLogged[WG_CVR_UI_NUM]; /* count= of the last line written */
	int  lastLog[WG_CVR_UI_NUM];     /* level.time of the last line */
	int  logged[WG_CVR_UI_NUM];      /* a line was written (lastLog valid) */

	/* Grace period (see WG_CVR_GRACE_MS): graceUntil = level.time at
	 * which it ends, 0 = not begun yet on this map; checked = grace is
	 * over, userinfo is judged from now on. Both reset per map (the
	 * whole state is cleared in WG_Cvr_Init) and per slot (disconnect),
	 * so a client entering the next map gets a fresh grace too — its
	 * values are already compliant then, the grace just costs nothing. */
	int  graceUntil;
	int  checked;
} wg_cvr_client_t;

typedef struct
{
	vmCvar_t cvar;                   /* wg_cvarrules */
	int      decided;                /* first-frame decision done */
	int      cvarMod;                /* modificationCount at decision */
	int      changeNoted;            /* "applies next map" already printed */
	int      nextCvarCheck;          /* level.time of the next cvar poll */

	/* The set queued this map ("" = none) and whether its end marker
	 * accepted it. applied stays "" when the set was refused. */
	char     queued[WG_CVR_NAME_MAX + 1];
	char     applied[WG_CVR_NAME_MAX + 1];
	int      refused;                /* bytes of a refused set, 0 = none */

	/* Snapshot taken by the begin marker. */
	int      haveSnap;
	int      snapCount;
	svCvar_t snap[MAX_SVCVARS];

	/* Cvars the set added or changed (from the end marker's diff), the
	 * only rules a refusal touches, and when to measure. */
	int      nChanged;
	char     changed[MAX_SVCVARS][MAX_CVAR_VALUE_STRING];
	char     measureName[WG_CVR_NAME_MAX + 1];
	int      measureAt;              /* level.time; 0 = nothing pending */

	wg_cvr_client_t cl[MAX_CLIENTS];
} wg_cvr_state_t;

static wg_cvr_state_t s_wg_cvr;

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

/* Current CS_SVCVAR: rule count (the N key the clients read) and length
 * in bytes — the number the 1024-byte limit applies to. Reads the
 * configstring rather than level.svCvarsCount because G_UpdateSvCvars
 * may have dropped rules that did not fit. */
static void wg_CvrMeasure(int *rules, int *bytes)
{
	char cs[MAX_INFO_STRING];

	trap_GetConfigstring(CS_SVCVAR, cs, sizeof(cs));
	*bytes = (int)strlen(cs);
	*rules = cs[0] ? atoi(Info_ValueForKey(cs, "N")) : 0;
}

static qboolean wg_CvrValidName(const char *n)
{
	int len = 0;

	for (; *n; n++, len++)
	{
		if (!((*n >= 'a' && *n <= 'z') || (*n >= 'A' && *n <= 'Z') || (*n >= '0' && *n <= '9')
		      || *n == '_' || *n == '-'))
		{
			return qfalse;
		}
	}
	return (len > 0 && len <= WG_CVR_NAME_MAX) ? qtrue : qfalse;
}

/* Short mode keyword as admins write it in sv_cvar (EQ, IN, ...), for
 * the rule= field. */
static const char *wg_CvrModeName(int mode)
{
	switch (mode)
	{
	case SVC_EQUAL:        return "EQ";
	case SVC_GREATER:      return "G";
	case SVC_GREATEREQUAL: return "GE";
	case SVC_LOWER:        return "L";
	case SVC_LOWEREQUAL:   return "LE";
	case SVC_INSIDE:       return "IN";
	case SVC_OUTSIDE:      return "OUT";
	case SVC_INCLUDE:      return "INC";
	case SVC_EXCLUDE:      return "EXC";
	case SVC_WITHBITS:     return "WB";
	case SVC_WITHOUTBITS:  return "WOB";
	default:               return "?";
	}
}

/* qtrue if value breaks rule r. Mirrors the client-side enforcement in
 * src/cgame/cg_view.c CG_ProcessCvars exactly — including its quirks —
 * so the server flags precisely the values the client would snap:
 *   - EQ is a case-insensitive string compare;
 *   - IN / OUT treat a bound of 0 as "no bound" (gap G4);
 *   - numbers are parsed with atof/atoi like Q_atof/Q_atoi.
 * A value the client would leave alone is never a violation here. */
static qboolean wg_CvrBreaks(const svCvar_t *r, const char *value)
{
	float c  = (float)atof(value);
	float v1 = (float)atof(r->Val1);
	float v2 = (float)atof(r->Val2);
	int   v1i = atoi(r->Val1);
	int   v2i = atoi(r->Val2);

	switch (r->mode)
	{
	case SVC_EQUAL:
		return Q_stricmp(r->Val1, value) ? qtrue : qfalse;
	case SVC_GREATER:
		return c <= v1 ? qtrue : qfalse;
	case SVC_GREATEREQUAL:
		return c < v1 ? qtrue : qfalse;
	case SVC_LOWER:
		return c >= v1 ? qtrue : qfalse;
	case SVC_LOWEREQUAL:
		return c > v1 ? qtrue : qfalse;
	case SVC_INSIDE:
		if ((v1 != 0.f || v1i) && c < v1)
		{
			return qtrue;
		}
		if ((v2 != 0.f || v2i) && c > v2)
		{
			return qtrue;
		}
		return qfalse;
	case SVC_OUTSIDE:
		/* Same two tests as the client: inside [v1, v2) with an active
		 * lower bound, or inside (v1, v2] with an active upper bound. */
		if ((v1 != 0.f || v1i) && c >= v1 && (v2 == 0.f || c < v2))
		{
			return qtrue;
		}
		if ((v2 != 0.f || v2i) && c <= v2 && c > v1)
		{
			return qtrue;
		}
		return qfalse;
	case SVC_INCLUDE:
		return strstr(value, r->Val1) ? qfalse : qtrue;
	case SVC_EXCLUDE:
		return strstr(value, r->Val1) ? qtrue : qfalse;
	case SVC_WITHBITS:
		return (atoi(value) & v1i) != v1i ? qtrue : qfalse;
	case SVC_WITHOUTBITS:
		return (atoi(value) & v1i) ? qtrue : qfalse;
	default:
		return qfalse;
	}
}

/* Copy a client-supplied value into a log-safe token: printable ASCII
 * without spaces, quotes or backslashes (each becomes '?'), cut at
 * WG_CVR_VALUE_MAX. The value comes from the client, so it must not be
 * able to forge log fields or lines. Empty -> "-". */
static void wg_CvrSafeValue(const char *in, char *out, int size)
{
	int i;

	for (i = 0; in[i] && i < size - 1 && i < WG_CVR_VALUE_MAX; i++)
	{
		char ch = in[i];

		out[i] = (ch > ' ' && ch < 127 && ch != '"' && ch != '\\') ? ch : '?';
	}
	out[i] = '\0';
	if (!out[0])
	{
		Q_strncpyz(out, "-", size);
	}
}

/* ------------------------------------------------------------------ */
/* Server-side rate/snaps check                                       */
/* ------------------------------------------------------------------ */

static void wg_CvrCheckClient(int clientNum, const char *userinfo)
{
	wg_cvr_client_t *c;
	int             k, i;

	if (clientNum < 0 || clientNum >= MAX_CLIENTS || !userinfo
	    || (g_entities[clientNum].r.svFlags & SVF_BOT))
	{
		/* Bots have no client-side cvars; their userinfo values are
		 * generated by the server. */
		return;
	}
	c = &s_wg_cvr.cl[clientNum];

	/* Still connecting or inside the grace period: the userinfo may
	 * still hold the client's defaults from before cgame applied the
	 * rules. Not judged now; WG_Cvr_Frame checks the userinfo the
	 * client has at the end of the grace. */
	if (!c->checked)
	{
		return;
	}

	for (k = 0; k < WG_CVR_UI_NUM; k++)
	{
		const svCvar_t *rule = NULL;
		char           value[WG_CVR_VALUE_MAX + 1];

		/* Rule names are stored lowercase by CC_svcvar; at most one
		 * rule per cvar (a second sv_cvar line replaces the first). */
		for (i = 0; i < level.svCvarsCount; i++)
		{
			if (!Q_stricmp(level.svCvars[i].cvarName, s_wg_cvr_uiNames[k]))
			{
				rule = &level.svCvars[i];
				break;
			}
		}

		wg_CvrSafeValue(Info_ValueForKey(userinfo, s_wg_cvr_uiNames[k]), value, sizeof(value));

		/* No rule, or the key is missing (a stock client always sends
		 * both; a missing key is not a cvar value we could compare). */
		if (!rule || !Q_stricmp(value, "-") || !wg_CvrBreaks(rule, value))
		{
			c->lastBad[k][0] = '\0';
			continue;
		}

		/* Same violating value as at the previous check: the client only
		 * re-sent its userinfo for another reason. Not a new finding. */
		if (!Q_stricmp(c->lastBad[k], value))
		{
			continue;
		}
		Q_strncpyz(c->lastBad[k], value, sizeof(c->lastBad[k]));
		c->count[k]++;

		if (c->logged[k] && level.time - c->lastLog[k] < WG_CVR_LOG_INTERVAL)
		{
			continue;
		}
		c->logged[k]  = 1;
		c->lastLog[k] = level.time;

		{
			char gh[24];

			/* D9: slot + salted GUID pseudonym only — never the name,
			 * IP or raw GUID (games.log is often published). Field
			 * order = DESIGN.md §6.11.4; class=net for both cvars. */
			WG_Tel_ClientGuidHash(clientNum, gh, sizeof(gh));
			G_LogPrintf("WolfGuard: cvar_violation client=%d guid_hash=%s cvar=%s rule=%s "
			            "value=%s src=userinfo class=net count=%d\n",
			            clientNum, gh[0] ? gh : "-", s_wg_cvr_uiNames[k],
			            wg_CvrModeName(rule->mode), value, c->count[k]);
		}

		/* wg_players cv column: the findings this line reports (this one
		 * plus the rate-limited ones since the previous line), so the
		 * view equals the count= increments in games.log. */
		WG_Pl_NoteCvar(clientNum, c->count[k] - c->countLogged[k]);
		c->countLogged[k] = c->count[k];
	}
}

/* Re-check every connected human against the rules now in force. Used
 * after the set changed (end marker), because clients of the previous
 * map sent their userinfo before the set of this map existed. */
static void wg_CvrCheckAll(void)
{
	int  i;
	char userinfo[MAX_INFO_STRING];

	for (i = 0; i < level.maxclients; i++)
	{
		if (level.clients[i].pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		/* Forget the transition state: the rules changed, so a value
		 * that was already bad counts as a finding under the new set. */
		memset(s_wg_cvr.cl[i].lastBad, 0, sizeof(s_wg_cvr.cl[i].lastBad));
		trap_GetUserinfo(i, userinfo, sizeof(userinfo));
		wg_CvrCheckClient(i, userinfo);
	}
}

void WG_Cvr_ClientUserinfo(int clientNum, const char *userinfo)
{
	wg_CvrCheckClient(clientNum, userinfo);
}

void WG_Cvr_ClientBegin(int clientNum)
{
	wg_cvr_client_t *c;

	if (clientNum < 0 || clientNum >= MAX_CLIENTS
	    || (g_entities[clientNum].r.svFlags & SVF_BOT))
	{
		return;
	}
	c = &s_wg_cvr.cl[clientNum];
	/* ClientBegin also runs on every team change (SetTeam): only the
	 * first one of the map starts the grace, otherwise a player could
	 * keep postponing the check by switching teams. */
	if (c->checked || c->graceUntil)
	{
		return;
	}
	/* level.time is > 0 once a client can begin; the clamp below only
	 * guarantees that 0 keeps meaning "not begun" whatever happens. */
	c->graceUntil = level.time + WG_CVR_GRACE_MS;
	if (c->graceUntil <= 0)
	{
		c->graceUntil = 1;
	}
}

/* End of the grace periods that are due: judge the userinfo the client
 * has NOW (after cgame applied the rules), exactly once. */
static void wg_CvrGraceFrame(int levelTime)
{
	int  i;
	char userinfo[MAX_INFO_STRING];

	for (i = 0; i < level.maxclients && i < MAX_CLIENTS; i++)
	{
		wg_cvr_client_t *c = &s_wg_cvr.cl[i];

		if (c->checked || !c->graceUntil || levelTime < c->graceUntil)
		{
			continue;
		}
		c->checked = 1;
		if (level.clients[i].pers.connected == CON_DISCONNECTED)
		{
			continue;
		}
		trap_GetUserinfo(i, userinfo, sizeof(userinfo));
		wg_CvrCheckClient(i, userinfo);
	}
}

void WG_Cvr_ClientDisconnect(int clientNum)
{
	if (clientNum >= 0 && clientNum < MAX_CLIENTS)
	{
		memset(&s_wg_cvr.cl[clientNum], 0, sizeof(s_wg_cvr.cl[clientNum]));
	}
}

/* ------------------------------------------------------------------ */
/* Applying a set                                                     */
/* ------------------------------------------------------------------ */

/* Which set applies this map, with the reason for the console line.
 * Writes "" into out when none applies. See wg_cvarrules.h for the
 * precedence. Read once, at the first frame of the map. */
static const char *wg_CvrDecide(char *out, int size)
{
	char profile[MAX_CVAR_VALUE_STRING];
	char cup[MAX_CVAR_VALUE_STRING];

	out[0] = '\0';

	if (s_wg_cvr.cvar.string[0])
	{
		if (!Q_stricmp(s_wg_cvr.cvar.string, "off") || !Q_stricmp(s_wg_cvr.cvar.string, "none"))
		{
			return "wg_cvarrules off";
		}
		Q_strncpyz(out, s_wg_cvr.cvar.string, size);
		return "wg_cvarrules";
	}

	/* v0.8.1 compatibility: an empty wg_cvarrules keeps the behaviour of
	 * vanguard_cup_cvarrules exactly. vanguard_cup_cvarrules is
	 * registered by vg_Netcode_Init (default "1"); an empty string here
	 * means "never registered" and therefore also the default. */
	trap_Cvar_VariableStringBuffer("vanguard_netcode_profile", profile, sizeof(profile));
	if (Q_stricmp(profile, "cup"))
	{
		return "profile is not cup";
	}
	trap_Cvar_VariableStringBuffer("vanguard_cup_cvarrules", cup, sizeof(cup));
	if (cup[0] && !atoi(cup))
	{
		return "vanguard_cup_cvarrules 0";
	}
	Q_strncpyz(out, "cup", size);
	return "auto: cup profile + vanguard_cup_cvarrules 1";
}

static void wg_CvrQueue(void)
{
	char         name[MAX_CVAR_VALUE_STRING];
	const char   *why;
	char         path[MAX_QPATH];
	fileHandle_t f = 0;

	why = wg_CvrDecide(name, sizeof(name));
	if (!name[0])
	{
		G_Printf("WolfGuard: cvarrules none (%s)\n", why);
		return;
	}

	if (!wg_CvrValidName(name))
	{
		G_LogPrintf("WolfGuard: [warn] cvarrules name invalid - use letters, digits, _ or -, "
		            "at most %d characters; no set applied\n", WG_CVR_NAME_MAX);
		return;
	}

	/* Check the file first: a plain "exec" of a missing file only
	 * prints "couldn't exec" on the console, which is easy to miss. */
	Com_sprintf(path, sizeof(path), "configs/vanguard_cvarrules_%s.cfg", name);
	if (trap_FS_FOpenFile(path, &f, FS_READ) < 0 || !f)
	{
		G_LogPrintf("WolfGuard: [warn] cvarrules=%s file %s not found - no set applied\n",
		            name, path);
		return;
	}
	trap_FS_FCloseFile(f);

	Q_strncpyz(s_wg_cvr.queued, name, sizeof(s_wg_cvr.queued));
	G_Printf("WolfGuard: cvarrules applying %s (%s)\n", path, why);

	/* EXEC_APPEND: sv_cvar needs the game module up and level
	 * initialised, and appending puts our lines after the .config
	 * commands G_InitGame queued, so a .config's sv_cvarempty cannot
	 * wipe the set (the reason the v0.8.1 cup exec did the same). */
	trap_SendConsoleCommand(EXEC_APPEND, va("wg_cvarrules_apply begin %s\n", name));
	trap_SendConsoleCommand(EXEC_APPEND, va("exec %s\n", path));
	trap_SendConsoleCommand(EXEC_APPEND, va("wg_cvarrules_apply end %s\n", name));
}

void WG_Cvr_ApplyCmd(void)
{
	char what[16];
	char name[MAX_CVAR_VALUE_STRING];

	trap_Argv(1, what, sizeof(what));
	trap_Argv(2, name, sizeof(name));

	/* Only the markers this module queued for the current set are
	 * honoured; anything else (a hand-typed call, a stale marker after
	 * an early map change, markers of the instance replaced by the
	 * .config's map_restart, see the file header) is ignored.
	 * Developer-only message: this happens on every such map load. */
	if (!s_wg_cvr.queued[0] || Q_stricmp(name, s_wg_cvr.queued))
	{
		G_DPrintf("wg_cvarrules_apply: internal command, nothing to do\n");
		return;
	}

	if (!Q_stricmp(what, "begin"))
	{
		/* Rules in force before the set (e.g. from a .config). */
		s_wg_cvr.snapCount = level.svCvarsCount;
		memcpy(s_wg_cvr.snap, level.svCvars, sizeof(s_wg_cvr.snap));
		s_wg_cvr.haveSnap = 1;
		return;
	}

	if (Q_stricmp(what, "end") || !s_wg_cvr.haveSnap)
	{
		return;
	}
	s_wg_cvr.haveSnap  = 0;
	s_wg_cvr.queued[0] = '\0';

	/* Diff: a rule of the current list that is new or differs from the
	 * snapshot was written by this set. */
	{
		int i, j;

		s_wg_cvr.nChanged = 0;
		for (i = 0; i < level.svCvarsCount; i++)
		{
			const svCvar_t *r    = &level.svCvars[i];
			qboolean       same  = qfalse;

			for (j = 0; j < s_wg_cvr.snapCount; j++)
			{
				const svCvar_t *o = &s_wg_cvr.snap[j];

				if (!Q_stricmp(o->cvarName, r->cvarName))
				{
					same = (o->mode == r->mode && !strcmp(o->Val1, r->Val1)
					        && !strcmp(o->Val2, r->Val2)) ? qtrue : qfalse;
					break;
				}
			}
			if (!same && s_wg_cvr.nChanged < MAX_SVCVARS)
			{
				Q_strncpyz(s_wg_cvr.changed[s_wg_cvr.nChanged++], r->cvarName,
				           sizeof(s_wg_cvr.changed[0]));
			}
		}
	}

	Q_strncpyz(s_wg_cvr.measureName, name, sizeof(s_wg_cvr.measureName));
	/* +1: level.time may still be 0 in the init frames; 0 = "none". */
	s_wg_cvr.measureAt = level.time + WG_CVR_SETTLE_MS + 1;
}

/* Undo the set: every rule it added is removed, every rule it changed
 * gets its previous content back. Rules it did not touch (a .config,
 * hand-typed sv_cvar lines) stay as they are. */
static void wg_CvrRevert(void)
{
	int k, i, j;

	for (k = 0; k < s_wg_cvr.nChanged; k++)
	{
		const char     *n   = s_wg_cvr.changed[k];
		const svCvar_t *old = NULL;

		for (j = 0; j < s_wg_cvr.snapCount; j++)
		{
			if (!Q_stricmp(s_wg_cvr.snap[j].cvarName, n))
			{
				old = &s_wg_cvr.snap[j];
				break;
			}
		}
		for (i = 0; i < level.svCvarsCount; i++)
		{
			if (Q_stricmp(level.svCvars[i].cvarName, n))
			{
				continue;
			}
			if (old)
			{
				level.svCvars[i] = *old;
			}
			else
			{
				/* Close the gap: CS_SVCVAR is rebuilt from the list in
				 * order, and clients stop at the first missing key. */
				memmove(&level.svCvars[i], &level.svCvars[i + 1],
				        (size_t)(level.svCvarsCount - i - 1) * sizeof(svCvar_t));
				level.svCvarsCount--;
				memset(&level.svCvars[level.svCvarsCount], 0, sizeof(svCvar_t));
			}
			break;
		}
	}
	G_UpdateSvCvars();
}

/* The deferred half of the end marker (see the file header). */
static void wg_CvrMeasureAndLog(void)
{
	int rules, bytes;

	wg_CvrMeasure(&rules, &bytes);
	if (bytes > WG_CVR_MAX_BYTES)
	{
		/* Refuse (G7): the clients must not run a set at or near the
		 * limit, where G_UpdateSvCvars starts dropping rules one by
		 * one and the set no longer means what its file says. */
		s_wg_cvr.refused = bytes;
		wg_CvrRevert();
		wg_CvrMeasure(&rules, &bytes);
		G_LogPrintf("WolfGuard: [warn] cvarrules=%s refused: %d bytes > %d - previous rules kept "
		            "(rules=%d bytes=%d)\n", s_wg_cvr.measureName, s_wg_cvr.refused,
		            WG_CVR_MAX_BYTES, rules, bytes);
	}
	else
	{
		Q_strncpyz(s_wg_cvr.applied, s_wg_cvr.measureName, sizeof(s_wg_cvr.applied));
		s_wg_cvr.refused = 0;
		/* The log line of the spec (PHASE2.md MOD-12), once per map. */
		G_LogPrintf("WolfGuard: cvarrules=%s rules=%d bytes=%d\n", s_wg_cvr.measureName, rules,
		            bytes);
	}

	wg_CvrCheckAll();
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                          */
/* ------------------------------------------------------------------ */

void WG_Cvr_Init(void)
{
	memset(&s_wg_cvr, 0, sizeof(s_wg_cvr));

	/* CVAR_ARCHIVE like vanguard_cup_cvarrules: the admin's choice is a
	 * server setting. Not latched: it is read once per map anyway. */
	trap_Cvar_Register(&s_wg_cvr.cvar, "wg_cvarrules", "", CVAR_ARCHIVE);
}

void WG_Cvr_Frame(int levelTime)
{
	if (!s_wg_cvr.decided)
	{
		s_wg_cvr.decided = 1;
		trap_Cvar_Update(&s_wg_cvr.cvar);
		s_wg_cvr.cvarMod       = s_wg_cvr.cvar.modificationCount;
		s_wg_cvr.nextCvarCheck = levelTime + 1000;
		wg_CvrQueue();
		return;
	}

	wg_CvrGraceFrame(levelTime);

	if (s_wg_cvr.measureAt && levelTime >= s_wg_cvr.measureAt)
	{
		s_wg_cvr.measureAt = 0;
		wg_CvrMeasureAndLog();
	}

	/* Once a second: tell an admin who changes wg_cvarrules mid-map
	 * that it applies at the next map (the rules of the running map are
	 * not touched — swapping sets mid-round would surprise players). */
	if (levelTime >= s_wg_cvr.nextCvarCheck)
	{
		s_wg_cvr.nextCvarCheck = levelTime + 1000;
		trap_Cvar_Update(&s_wg_cvr.cvar);
		if (s_wg_cvr.cvar.modificationCount != s_wg_cvr.cvarMod && !s_wg_cvr.changeNoted)
		{
			s_wg_cvr.changeNoted = 1;
			G_Printf("WolfGuard: wg_cvarrules changed to \"%s\" - takes effect at the next map "
			         "or map_restart\n", s_wg_cvr.cvar.string);
		}
	}
}

/* ------------------------------------------------------------------ */
/* Status                                                             */
/* ------------------------------------------------------------------ */

void WG_Cvr_Summary(const char **name, int *rules, int *bytes)
{
	*name = s_wg_cvr.applied[0] ? s_wg_cvr.applied : "-";
	wg_CvrMeasure(rules, bytes);
}

void WG_Cvr_PrintStatus(void)
{
	const char *name;
	int        rules, bytes;

	WG_Cvr_Summary(&name, &rules, &bytes);
	G_Printf("^7  Cvar rules:   set=^5%s^7 rules=%d bytes=%d/%d (wg_cvarrules \"%s\")\n",
	         name, rules, bytes, MAX_INFO_STRING, s_wg_cvr.cvar.string);
	if (s_wg_cvr.refused)
	{
		G_Printf("^7                ^3last set refused: %d bytes > %d^7\n",
		         s_wg_cvr.refused, WG_CVR_MAX_BYTES);
	}
}
