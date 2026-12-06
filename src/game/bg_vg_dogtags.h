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
 * bg_vg_dogtags.h — SDK-free rules of the dog tag STATS (v0.15.0):
 * how the per-map tally of the fun feature vg_fun_dogtags reaches the
 * scoreboard, the weapon-stats window, the end-of-match award and the
 * games.log. The pickup rules themselves live in g_vg_fun_d_core.c.
 *
 * Why a shared bg_ file: qagame builds the wire data and the log line,
 * cgame parses the same wire data. One implementation, compiled into
 * both modules (cmake/ETLSources.cmake globs src/game/bg_*.c for
 * cgame) and pinned by tests/fun_d (C90, -pedantic, no SDK headers, no
 * snprintf - the tests build with -std=c90 where glibc hides it).
 *
 * Wire format (all ASCII integers, space separated):
 *
 *   Server command, sent to a client right after its sc0/sc1 scoreboard
 *   commands, ONLY while vg_fun_dogtags is effectively on:
 *       vgdt <k> { <clientNum> <collected> <denied> } * k
 *   It carries the complete state: a client that is not listed has 0.
 *   An older cgame without the handler prints "Unknown client game
 *   command" for it - harmless, and in practice impossible because the
 *   cgame always comes from the server's mod pk3 (sv_pure).
 *
 *   Tail of the "ws"/"wws"/"gstats" weapon-stats commands, ONLY while
 *   the feature is on:  ... vgdt <collected> <denied>
 *   The stock parser (CG_parseWeaponStats_cmd) reads a fixed sequence
 *   of arguments and ignores anything after its last one, so the tail
 *   is invisible to a cgame that does not look for it.
 *
 *   End-of-match award: one extra "<clientNum> <value> <team>" triple
 *   appended to CS_ENDGAME_STATS (g_stats.c), again only while the
 *   feature is on. The stock parser reads a fixed number of triples.
 *
 * games.log block (docs/VG_FUN_MODE.md "Dog tags in the stats"), once
 * at the start of the intermission, one line per player on a team,
 * then a trailer:
 *   VG_DogTag: stats client=<n> team=<axis|allies> collected=<n> denied=<n> guid=<hash|bot|-> mode=<fun|cup> name=<netname>
 *   VG_DogTag: stats end players=<n>
 */

#ifndef BG_VG_DOGTAGS_H
#define BG_VG_DOGTAGS_H

/** Upper bound of a count on the wire and in the log. A per-map tally
 *  never gets near it; the clamp only keeps the line widths bounded
 *  (the vgdt command must stay below the engine's 1022-byte limit for
 *  64 clients: 64 * strlen(" 63 9999 9999") = 832 + header). */
#define VG_DTS_MAX_COUNT 9999

/** Command name of the scoreboard companion command and the marker of
 *  the weapon-stats tail (same word on purpose: one thing to grep). */
#define VG_DTS_CMD "vgdt"

/** Largest client table the parser accepts (MAX_CLIENTS is 64). */
#define VG_DTS_MAX_SLOTS 256

/**
 * @brief Clamp a count to 0..VG_DTS_MAX_COUNT.
 */
int vg_DTS_Clamp(int n);

/**
 * @brief Pick the "Soul Collector" of the match.
 *
 * Rule: most collected tags; a tie goes to more denied tags (saving
 * your own team's tags is the other half of the game); a remaining tie
 * to the lower index (= client number, stable and predictable). Only
 * eligible entries (eligible[i] != 0: connected and on a team) with at
 * least one collected tag can win.
 *
 * @return the winning index, or -1 when nobody collected a tag
 */
int vg_DTS_Winner(const int *collected, const int *denied, const int *eligible, int n);

/**
 * @brief Build the "vgdt" scoreboard command for all eligible entries
 *        (index = client number).
 * @return the number of entries written, or -1 when out is too small
 *         (out is then an empty string, so nothing half-built is sent)
 */
int vg_DTS_BuildScoreCmd(char *out, int size, const int *eligible, const int *collected, const int *denied, int n);

/** Argument accessor for the parser: cgame passes CG_Argv. */
typedef const char *(*vg_dts_argfn)(int idx);

/**
 * @brief Parse a "vgdt" command (argument 0 is the command name).
 *
 * Both arrays (maxClients entries) are reset to 0 first, because the
 * command carries the complete state. A malformed command (count out of
 * range, client number out of range or duplicated, missing values)
 * leaves the arrays all 0 and returns -1: better no column values than
 * wrong ones.
 *
 * @return the number of entries read, or -1 on malformed input
 */
int vg_DTS_ParseScoreCmd(vg_dts_argfn argv, int *collected, int *denied, int maxClients);

/**
 * @brief Read the optional weapon-stats tail at argument index idx.
 * @return 1 and the two (clamped) counts when argument idx is the
 *         VG_DTS_CMD marker, 0 otherwise (counts set to 0)
 */
int vg_DTS_ParseWsTail(vg_dts_argfn argv, int idx, int *collected, int *denied);

/**
 * @brief Build the weapon-stats tail " vgdt <collected> <denied>"
 *        (leading space included, counts clamped).
 */
void vg_DTS_BuildWsTail(char *out, int size, int collected, int denied);

/**
 * @brief Format one games.log stats line (without the trailing newline
 *        and without the "VG_DogTag: " prefix's time stamp, which
 *        G_LogPrintf adds).
 * @param team "axis" or "allies"
 * @param guid guid_sha256 hex, "bot" or "-"
 * @param mode "fun" or "cup" (vg_Fun_ModeString)
 * @param name the player's netname (written as is, rest of the line)
 */
void vg_DTS_FormatStatsLine(char *out, int size, int clientNum, const char *team, int collected, int denied,
                            const char *guid, const char *mode, const char *name);

#endif /* BG_VG_DOGTAGS_H */
