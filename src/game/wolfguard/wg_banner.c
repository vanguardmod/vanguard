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
 */

#include "../g_local.h"           /* G_Printf */
#include "../g_vanguard.h"        /* vg_Fun_IsActive (v0.7.0) */
#include "wg_host.h"              /* WG_Host_ProviderActive/Version */
#include "wg_banner.h"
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

	/* Since v0.8.0 every build links the null provider, so the ACTIVE
	 * branch is unreachable today; it stays (layout fixed by the v0.6.0
	 * spec) for a future open bridge provider that reports
	 * WG_PROVIDER_ACTIVE once it is connected to the WolfGuard agent. */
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
		 * (wg_telemetry, wg_checks, wg_integrity), and the null
		 * provider (wg_stub.c) guarantees nothing is ever kicked or
		 * banned. Yellow, not red: this is the intended state, not an
		 * error. */
		G_Printf("^7  WolfGuard:    ^3phase 1 ^7(log-only signal collection)\n");
		G_Printf("^7  Provider:     ^9null ^7(no enforcement)\n");
		G_Printf("^7  Info:         ^5https://vanguardmod.com\n");
		G_Printf("^7  Mode:         ^%s%s\n",
		         vg_Fun_IsActive() ? "3" : "5",
		         vg_Fun_IsActive() ? "fun-public" : "cup-orthodox");
		G_Printf("^7  Build mode:   ^3community\n");
	}

	G_Printf("^7========================================================\n");
}
