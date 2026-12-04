/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 wahke <info@wahke.lu> (https://wahke.lu)
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * wg_stub.c — the null WolfGuard provider.
 *
 * Linked into every qagame (cmake/ETLBuildMod.cmake); since v0.8.0 there
 * is no build option that replaces it with a closed provider — owner
 * decision D1 puts the closed logic into a separate agent process that
 * is never linked into the GPL modules. A future in-tree, open bridge
 * provider (DESIGN.md P1.8) would replace this file in the tree itself.
 * Defines WG_GetProvider() and hands the host a complete API-v2 table in
 * which every hook does nothing. It doubles as the reference
 * for what a minimal compliant provider looks like: fill in api_version
 * and struct_size, keep every mandatory hook non-NULL, leave the
 * optional hot-path hooks NULL when unused.
 *
 * Why the hot-path hooks (usercmd, weapon_fire, damage, snapshot_filter)
 * are NULL here instead of empty functions: the host skips a NULL hook
 * with a single pointer test, so a community server pays nothing per
 * usercmd for a provider that does not exist.
 *
 * Never put logic into this file beyond what keeps the build linkable.
 * The open signal collection (telemetry, plausibility checks) lives in
 * the host (wg_host.c and friends), not in a provider, because it must
 * run identically in every build.
 */

#include <stddef.h>         /* NULL — this file deliberately avoids the SDK headers */

#include "wg_interface.h"

static int wg_stub_init(const wg_host_t *host, const wg_init_info_t *info)
{
	(void)host;
	(void)info;
	return 0;
}

static void wg_stub_shutdown(int restart)
{
	(void)restart;
}

static int wg_stub_client_connect(int clientNum, const char *userinfo, int firstTime,
                                  int isBot)
{
	(void)clientNum;
	(void)userinfo;
	(void)firstTime;
	(void)isBot;
	return 0;
}

static void wg_stub_client_begin(int clientNum)
{
	(void)clientNum;
}

static void wg_stub_client_userinfo_changed(int clientNum, const char *userinfo)
{
	(void)clientNum;
	(void)userinfo;
}

static void wg_stub_client_disconnect(int clientNum)
{
	(void)clientNum;
}

static void wg_stub_client_command(int clientNum, const char *cmd)
{
	(void)clientNum;
	(void)cmd;
}

static void wg_stub_frame(int levelTime)
{
	(void)levelTime;
}

/* Positional initialiser (C89 has no designated initialisers): the order
 * must match wg_interface_t member for member. */
static const wg_interface_t wg_stub_iface =
{
	WG_API_VERSION,
	sizeof(wg_interface_t),
	"null",
	"n/a",
	0,                                  /* flags: not an active provider */
	wg_stub_init,
	wg_stub_shutdown,
	wg_stub_client_connect,
	wg_stub_client_begin,
	wg_stub_client_userinfo_changed,
	wg_stub_client_disconnect,
	wg_stub_client_command,
	NULL,                               /* usercmd: hot path, unused       */
	NULL,                               /* weapon_fire                     */
	NULL,                               /* damage                          */
	NULL,                               /* console_command                 */
	wg_stub_frame,
	NULL                                /* snapshot_filter (phase 3)       */
};

const wg_interface_t *WG_GetProvider(void)
{
	return &wg_stub_iface;
}
