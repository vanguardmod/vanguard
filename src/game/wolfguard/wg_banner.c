// SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
// SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

/*
 * wg_banner.c — Startup banner printer.
 *
 * Asks the host (WG_Host_ProviderActive / WG_Host_ProviderVersion,
 * i.e. the flags and version of the table returned by WG_GetProvider)
 * which variant to print, and emits a fixed-width banner via
 * G_Printf. Called once from G_InitGame and on demand by the
 * `wg_status` server console command.
 *
 * Banner content is part of the v0.6.0 spec — line widths, color
 * codes, and label spacing are pixel-fixed; do not reformat. Every
 * value must fit the 56-column frame: 2 spaces + 14-column label +
 * value, so a value may be at most 40 characters long.
 *
 * Wording change after v0.8.0: the null-provider variant used to say
 * "WolfGuard: [ NOT INCLUDED ]" / "Protection: disabled". Since v0.8.0
 * the open phase 1 code (wg_telemetry/wg_checks/wg_integrity) is
 * compiled into EVERY build, so "not included" read as "this build has
 * no WolfGuard at all", which is wrong. The banner now says what is
 * actually running (phase 1, collecting signals, log-only) and names
 * the provider separately (null = nothing ever kicks or bans). The
 * phrase "log-only signal collection" is also the marker CI greps for
 * in the binary (.github/workflows/ci.yml); change both together.
 *
 * v0.9.0: the null provider was replaced by the bridge provider
 * (wg_bridge.c). The Provider line now names the bridge state instead
 * of "null": "bridge off" (wg_bridge "", the default), "agent not
 * connected", "agent handshake" or "agent connected", followed by what
 * that means for enforcement (WG_Host_EnforcementText): "(no
 * enforcement)" with the bridge off, "(deny cache only)" while the
 * agent is not connected (known bans from the persisted deny cache are
 * still refused at connect), "(enforcing)" with the agent connected
 * (KICK/TEMP_BAN/GLOBAL_BAN verdicts are carried out since the
 * enforcement path, PHASE2 MOD-4). The banner is printed before the
 * bridge starts, so a configured bridge always shows "agent not
 * connected (deny cache only)" here; wg_status shows the live state.
 * The bridge does not set WG_PROVIDER_ACTIVE (that variant claims a
 * verified backend link), so the community banner (with the CI marker)
 * is printed in every case.
 *
 * v0.9.0 (fixed after rc1): the WolfGuard line still read "phase 1
 * (log-only signal collection)" even when the Provider line right below
 * it said "agent connected (enforcing)" — two lines contradicting each
 * other. It now reads "phase 2 bridge (verdicts via agent)": the phase 1
 * collectors still run underneath, but what this build is, is the
 * phase 2 bridge, and every kick/ban it can carry out comes from an
 * agent verdict (live, or remembered in the deny cache). Whether that
 * happens right now is the Provider line's job (bridge off / agent not
 * connected / agent connected), so the WolfGuard line stays static and
 * never claims more than the build can do. 35 characters, inside the
 * 40-column limit. "verdicts via agent" (the part after the ^7 color
 * code, contiguous in the binary) is the new CI marker
 * (.github/workflows/ci.yml); change both together.
 */

#include "../g_local.h"           /* G_Printf */
#include "../g_vanguard.h"        /* vg_Fun_IsActive (v0.7.0) */
#include "wg_host.h"              /* WG_Host_ProviderActive/Version */
#include "wg_banner.h"
#include "wg_banlist_game.h"      /* Ban list line (global ban list) */
#include "version_generated.h"    /* ETL_BUILD_VERSION */

/* The v0.6.0 spec refers to this string as VANGUARD_VERSION. The
 * underlying value is the existing ETL_BUILD_VERSION macro that
 * cmake substitutes from the git tag (see
 * cmake/version_generated.h.in). The "v" prefix is already part
 * of the macro string ("v0.6.0"), so the banner format below uses
 * a bare %s rather than `v%s` to avoid double-prefixing. */
#define VANGUARD_VERSION ETL_BUILD_VERSION

void WG_PrintStartupBanner(void)
{
	G_Printf("^7========================================================\n");
	G_Printf("^7  ^8VANGUARD^7MOD ^3%s\n", VANGUARD_VERSION);
	G_Printf("^7--------------------------------------------------------\n");

	/* The ACTIVE branch is unreachable today: the bridge provider
	 * (v0.9.0) leaves WG_PROVIDER_ACTIVE clear because the mod cannot
	 * verify a backend link (see wg_interface.h). The branch stays
	 * (layout fixed by the v0.6.0 spec) for a verified provider. */
	if (WG_Host_ProviderActive())
	{
		/* Phase 1 collection still runs; on top of it an active
		 * provider may act on the signals, so "log-only" would be
		 * wrong here. */
		G_Printf("^7  WolfGuard:    ^2phase 1 ^7+ active provider\n");
		G_Printf("^7  Provider:     ^2active ^9v%s\n", WG_Host_ProviderVersion());
		G_Printf("^7  Backend:      ^5api.vanguardmod.com\n");
		G_Printf("^7  Mode:         ^%s%s\n",
		         vg_Fun_IsActive() ? "3" : "5",
		         vg_Fun_IsActive() ? "fun-public" : "cup-orthodox");
		G_Printf("^7  Build mode:   ^5protected\n");
	}
	else
	{
		/* Every shipped build lands here: phase 1 collects and logs
		 * (wg_telemetry, wg_checks, wg_integrity), the bridge provider
		 * forwards those signals to a WolfGuard agent and, since v0.9.0,
		 * the host carries out its verdicts and the deny cache. The
		 * WolfGuard line names that (static: "verdicts via agent", the
		 * mod itself never decides a kick/ban); the Provider line says
		 * which of it applies right now.
		 * Yellow, not red: this is the intended state, not an error.
		 * State (<= 19) + enforcement text (<= 17) stay within the
		 * 40-column limit above. */
		const char *st = WG_Host_ProviderState();

		G_Printf("^7  WolfGuard:    ^3phase 2 bridge ^7(verdicts via agent)\n");
		G_Printf("^7  Provider:     ^%s%s ^7(%s)\n",
		         !Q_stricmp(st, "agent connected") ? "2" : "9", st, WG_Host_EnforcementText());
		G_Printf("^7  Info:         ^5https://vanguardmod.com\n");
		G_Printf("^7  Mode:         ^%s%s\n",
		         vg_Fun_IsActive() ? "3" : "5",
		         vg_Fun_IsActive() ? "fun-public" : "cup-orthodox");
		G_Printf("^7  Build mode:   ^3community\n");
	}

	/* Global ban list (host-side, enforced with or without an agent,
	 * so it gets its own line instead of changing the Provider line,
	 * which is about agent verdicts). WG_BlG_Init is idempotent: the
	 * banner is printed before WG_Host_Init, and this makes the line
	 * show the stored list that will be enforced on this map rather
	 * than "not loaded". Short text <= 26 chars for a 20-digit serial
	 * plus "(200000 entries)" stays near the 40-column budget. */
	{
		char bl[64];

		WG_BlG_Init();
		WG_BlG_ShortText(bl, sizeof(bl));
		G_Printf("^7  Ban list:     ^%s%s\n", !Q_strncmp(bl, "serial", 6) ? "2" : "9", bl);
	}

	G_Printf("^7========================================================\n");
}
