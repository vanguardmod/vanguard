/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 *
 * This file is part of VanguardMod.
 */

/*
 * g_vg_funmap_core.h — the SDK-free part of the fun-mode map settings
 * ("for mappers"): the whitelist of keys a map may set, value checks,
 * the per-map settings table and the parser of the sidecar file
 * maps/<mapname>.vgfun.
 *
 * What map settings are
 * ---------------------
 * A map can suggest fun-mode settings, e.g. a weapon-war map that is
 * always "sniper" or a moon map with low gravity. It does so either
 * with worldspawn keys in the .bsp ("vg_fun_weaponwar" "sniper") or,
 * for maps that cannot be recompiled, with a small text file
 * maps/<mapname>.vgfun shipped in the map's pk3. The game glue
 * (g_vg_funmap.c) collects both into one table per map. The values are
 * temporary overrides that the vg_Fun_Get* helpers return instead of
 * the cvar; the operator's cvars are never written, so nothing has to
 * be restored on a map change (the table is simply rebuilt).
 *
 * Why split from the glue: the whitelist and the parser decide what a
 * map author is allowed to change on somebody else's server, so they
 * are pinned by unit tests (tests/funmap/test_vg_funmap.c, C90,
 * -pedantic -Werror) the same way tests/vg_link/ pins its core. This
 * file must therefore not include any SDK header.
 *
 * Security rules (enforced here, not in the glue):
 *   - only keys on the fixed whitelist below, i.e. vg_fun_* gameplay
 *     sub-settings. Never the master switch vg_fun, never
 *     vg_fun_mapsettings (the operator's own switch), never any
 *     non-fun cvar (rcon, passwords, g_*, sv_*, ...).
 *   - values are short (< VG_FUNMAP_VALUE_MAX) and consist only of
 *     [A-Za-z0-9.+-]. That keeps them harmless in info strings
 *     (CS_VG_FUN, no backslash or quote) and in log lines (no colour
 *     codes, newlines or semicolons). The numeric ranges are still
 *     clamped where each feature reads its value, exactly as for a
 *     value an operator typed.
 */

#ifndef G_VG_FUNMAP_CORE_H
#define G_VG_FUNMAP_CORE_H

/* Longest whitelisted key is 29 chars (vg_fun_dynamite_chain_unarmed);
 * 48 leaves room without waste. */
#define VG_FUNMAP_KEY_MAX     48
/* Values are numbers or one weapon-war word; 32 is plenty. */
#define VG_FUNMAP_VALUE_MAX   32
/* One entry per whitelisted key at most (same key replaces), so the
 * table can never be fuller than the whitelist. Was 64 until v0.12:
 * the v0.11 whitelist already had 48 keys and the v0.13 fun features
 * add many more, so a map setting the new keys would have hit the cap
 * and lost entries. 512 matches VG_FUN_REGISTRY_MAX (g_vanguard.c);
 * the one static table in g_vg_funmap.c then takes ~43 KiB. */
#define VG_FUNMAP_MAX_ENTRIES 512
/* Sidecar files are a handful of lines; anything bigger is refused
 * by the glue before it reaches the parser. */
#define VG_FUNMAP_FILE_MAX    8192

/* Where an entry came from. Higher wins when both set the same key:
 * the sidecar overrides the .bsp so a fixed-up sidecar can correct a
 * shipped map without recompiling it. */
#define VG_FUNMAP_SRC_WORLDSPAWN 1
#define VG_FUNMAP_SRC_SIDECAR    2

/* Result codes of vg_FunMapCore_Set / reject reasons of the parser. */
#define VG_FUNMAP_OK         0
#define VG_FUNMAP_REPLACED   1   /* same key set again, new value kept */
#define VG_FUNMAP_BAD_KEY    2   /* not on the whitelist                */
#define VG_FUNMAP_BAD_VALUE  3   /* empty, too long or bad characters   */
#define VG_FUNMAP_FULL       4   /* table full (cannot happen in practice) */
#define VG_FUNMAP_BAD_LINE   5   /* parser: no value / garbage after it */

typedef struct
{
	char key[VG_FUNMAP_KEY_MAX];       /* canonical (whitelist) spelling */
	char value[VG_FUNMAP_VALUE_MAX];
	int  source;                       /* VG_FUNMAP_SRC_*                */
} vg_funmap_entry_t;

typedef struct
{
	vg_funmap_entry_t entry[VG_FUNMAP_MAX_ENTRIES];
	int               count;
} vg_funmap_table_t;

/**
 * @brief Called by the parser for every line it does not accept, so the
 *        glue can log it with the line number. key may be "" when the
 *        line had none. result is one of the VG_FUNMAP_BAD_* codes.
 */
typedef void (*vg_funmap_reject_fn)(void *ctx, int line, const char *key, int result);

/**
 * @brief The canonical whitelist spelling of key (cvar names are
 *        case-insensitive in ET, so "VG_FUN_Gravity" is accepted), or
 *        NULL if the key may not be set by a map.
 */
const char *vg_FunMapCore_CanonicalKey(const char *key);

/** @brief Number of whitelisted keys (for the glue's registry check). */
int vg_FunMapCore_WhitelistCount(void);

/** @brief Whitelisted key number i (0-based), NULL when out of range. */
const char *vg_FunMapCore_WhitelistName(int i);

/** @brief 1 if value is an acceptable map-setting value, 0 otherwise. */
int vg_FunMapCore_ValueOk(const char *value);

/** @brief Empty the table (start of every map). */
void vg_FunMapCore_Clear(vg_funmap_table_t *t);

/**
 * @brief Add or replace key=value. Checks key and value first; on any
 *        error the table is left unchanged. A key set twice keeps the
 *        last value and source (so the sidecar, parsed after the
 *        worldspawn, wins).
 * @return VG_FUNMAP_OK, _REPLACED, _BAD_KEY, _BAD_VALUE or _FULL.
 */
int vg_FunMapCore_Set(vg_funmap_table_t *t, const char *key, const char *value, int source);

/** @brief The entry for key (any case), or NULL. */
const vg_funmap_entry_t *vg_FunMapCore_Find(const vg_funmap_table_t *t, const char *key);

/**
 * @brief Parse the text of a sidecar file into t.
 *
 *        Format, one setting per line:
 *            key value
 *            key "value"
 *        Blank lines and lines starting with '#' or '//' are ignored,
 *        so are trailing '#' / '//' comments after the value. Key and
 *        value are separated by spaces or tabs; CR LF line ends work.
 *        Anything else (no value, a second word after the value, a key
 *        not on the whitelist, a bad value) rejects that one line via
 *        reject (may be NULL) and parsing continues.
 *
 * @return number of accepted lines.
 */
int vg_FunMapCore_ParseText(vg_funmap_table_t *t, const char *text, int source,
                            vg_funmap_reject_fn reject, void *ctx);

/** @brief Short English name of a result code, for log lines. */
const char *vg_FunMapCore_ResultName(int result);

#endif /* G_VG_FUNMAP_CORE_H */
