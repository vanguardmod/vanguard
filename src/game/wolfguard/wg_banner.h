// SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
// SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

/*
 * wg_banner.h — Public entry to the WolfGuard startup banner.
 *
 * Part of every qagame build. The function
 * asks wg_host.c whether an active provider is linked (and its
 * version) to choose between the "active provider" and the
 * "phase 1 (log-only signal collection)" / "Provider: null" banner
 * variants (the latter replaced "[ NOT INCLUDED ]" after v0.8.0). Output goes through G_Printf
 * so the lines land in the server console + log just like every
 * other startup line.
 */

#ifndef VANGUARD_WG_BANNER_H
#define VANGUARD_WG_BANNER_H

void WG_PrintStartupBanner(void);

#endif /* VANGUARD_WG_BANNER_H */
