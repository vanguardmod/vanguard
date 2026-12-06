/*
 * ET: Legacy
 * Copyright (C) 2012-2024 ET:Legacy team <mail@etlegacy.com>
 *
 * This file is part of ET: Legacy - http://www.etlegacy.com
 *
 * ET: Legacy is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * ET: Legacy is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with ET: Legacy. If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * Modifications for VanguardMod:
 * SPDX-FileCopyrightText: 2026 wahke
 * SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Modified for VanguardMod (https://vanguardmod.com). Modifications
 * licensed under GPL-3.0-or-later (consistent with original).
 */
/**
 * @file g_db.c
 * @brief Database initialization functions
 *
 * VANGUARDMOD v0.15.0 — the mod's OWN database file
 * ==================================================
 * Upstream ETLegacy's G_DB_Init opens the ENGINE's database
 * (fs_homepath/<db_uri>, normally etl.db; db_mode 1 = a shared-cache
 * in-memory DB). VanguardMod opens a separate file instead,
 * fs_homepath/<fs_game>/<vg_progressdb> (default vg_progress.db), and
 * creates its tables itself. Reasons, all found while enabling
 * FEATURE_DBMS for the v0.15.0 release builds:
 *
 *  1. Two SQLite copies, one file. The engine links its own SQLite and
 *     keeps etl.db open for the whole server run; the module links a
 *     second, static copy (cmake/VanguardBundledLibs.cmake). Two SQLite
 *     libraries opening the same file in one process is the case
 *     sqlite.org lists under "How To Corrupt An SQLite Database File",
 *     section 2.2.1: POSIX advisory locks are per process, so when one
 *     copy closes its descriptor the other copy silently loses its
 *     locks. A separate file cannot be hit by that.
 *  2. db_mode 1 cannot work across copies: the module's
 *     "file::memory:?cache=shared" is a different, empty database from
 *     the engine's in-memory one.
 *  3. The engine owns etl.db's schema and VanguardMod supports several
 *     engine versions. ETLegacy 2.83.2 creates schema #2; 2.86.x
 *     creates #4, whose step 3 is "DROP TABLE IF EXISTS prestige_users"
 *     (the official Pterodactyl egg installs the newest ETLegacy and
 *     logs "SQLite3 ETL: database init #4"). With etl.db, g_prestige
 *     would fail its table check on every current engine.
 *
 * So the mod creates the five tables it uses with the same definitions
 * as the engine's schema #2 (src/db/db_sqlite3.c), records its own
 * schema version in PRAGMA user_version, and never touches etl.db.
 * The engine's db_mode/db_uri no longer matter to the mod: db_mode 0
 * on the engine does not switch off XP save; an empty vg_progressdb
 * does.
 */

#ifdef FEATURE_DBMS
#include "g_local.h"
#include <sqlite3.h>

/// Schema version of vg_progress.db, stored in PRAGMA user_version.
/// 1 = the five tables below (v0.15.0). Bump it and add a migration
/// step to G_DB_CreateSchema when a table changes.
#define G_DB_SCHEMA_VERSION 1

/// The mod's tables. Definitions copied from the engine's schema #2
/// (src/db/db_sqlite3.c, sql_Version_Statements) so the upstream
/// queries and table checks in g_skillrating.c, g_prestige.c and
/// g_xp_saver.c work unchanged.
static const char *G_DB_SCHEMA_SQL =
	"CREATE TABLE IF NOT EXISTS rating_users (guid TEXT PRIMARY KEY NOT NULL, mu REAL, sigma REAL, created TEXT, updated TEXT, UNIQUE (guid));"
	"CREATE TABLE IF NOT EXISTS rating_match (guid TEXT PRIMARY KEY NOT NULL, mu REAL, sigma REAL, time_axis INT, time_allies INT, UNIQUE (guid));"
	"CREATE TABLE IF NOT EXISTS rating_maps (mapname TEXT PRIMARY KEY NOT NULL, win_axis INT, win_allies INT, UNIQUE (mapname));"
	"CREATE TABLE IF NOT EXISTS prestige_users (guid TEXT PRIMARY KEY NOT NULL, prestige INT, streak INT, skill0 INT, skill1 INT, skill2 INT, skill3 INT, skill4 INT, skill5 INT, skill6 INT, created TEXT, updated TEXT, UNIQUE (guid));"
	"CREATE TABLE IF NOT EXISTS xpsave_users (guid TEXT PRIMARY KEY NOT NULL, skills BLOB NOT NULL, medals BLOB NOT NULL, created TEXT, updated TEXT, UNIQUE (guid));";

/**
 * @brief G_DB_Wanted - is any database feature switched on?
 *
 * VANGUARDMOD: without this check every server would create
 * vg_progress.db, even one that runs with all three features off.
 */
static qboolean G_DB_Wanted(void)
{
	if (g_xpSaver.integer & XPSF_ENABLE)
	{
		return qtrue;
	}
#ifdef FEATURE_RATING
	if (g_skillRating.integer)
	{
		return qtrue;
	}
#endif
#ifdef FEATURE_PRESTIGE
	if (g_prestige.integer)
	{
		return qtrue;
	}
#endif
	return qfalse;
}

/**
 * @brief G_DB_ValidFileName - vg_progressdb must be a plain file name.
 *
 * VANGUARDMOD: letters, digits, '_', '-' and '.', no leading dot, and it
 * must end in ".db" (the engine applies the same extension rule to
 * db_uri). No path separators and no "..", so the cvar can never point
 * the mod at a file outside its own directory (for example the
 * engine's etl.db, see the file header for why that would be wrong).
 */
static qboolean G_DB_ValidFileName(const char *name)
{
	size_t len = strlen(name);
	size_t i;

	if (len < 4 || len >= MAX_QPATH || name[0] == '.')
	{
		return qfalse;
	}

	for (i = 0; i < len; i++)
	{
		char c = name[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
		{
			return qfalse;
		}
	}

	if (strstr(name, ".."))
	{
		return qfalse;
	}

	return Q_stricmp(name + len - 3, ".db") == 0 ? qtrue : qfalse;
}

/**
 * @brief G_DB_CreateSchema - create the mod's tables if they are missing.
 * @param[in] db_path OS path of the database file
 * @return 0 on success, 1 otherwise.
 */
static int G_DB_CreateSchema(const char *db_path)
{
	sqlite3 *db;
	char    *err_msg = NULL;
	int     result;

	result = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
	if (result != SQLITE_OK)
	{
		G_Printf("G_DB_Init: cannot open %s: %s\n", db_path, sqlite3_errstr(result));
		sqlite3_close(db); // sqlite3_open_v2 may return a handle even on failure
		return 1;
	}

	// One transaction: a server killed half-way leaves either no tables
	// or all five, never a partial schema.
	result = sqlite3_exec(db, va("BEGIN;%sPRAGMA user_version = %d;COMMIT;", G_DB_SCHEMA_SQL, G_DB_SCHEMA_VERSION), NULL, NULL, &err_msg);
	if (result != SQLITE_OK)
	{
		G_Printf("G_DB_Init: cannot create the tables in %s: %s\n", db_path, err_msg ? err_msg : sqlite3_errstr(result));
		sqlite3_free(err_msg);
		sqlite3_close(db);
		return 1;
	}

	sqlite3_close(db);
	return 0;
}

/**
 * @brief G_DB_Init
 * @return 0 if database is successfully initialized, 1 otherwise.
 */
int G_DB_Init()
{
	int          result;
	char         homepath[MAX_OSPATH];
	char         gamedir[MAX_QPATH];
	fileHandle_t f;

	if (level.database.initialized)
	{
		G_Printf("G_DB_Init: attempt to initialize already initialized database\n");
		return 1;
	}

	// VANGUARDMOD: the mod's own file instead of the engine's db_uri
	// (file header). Nothing to do when every database feature is off;
	// returning 1 then only clears cvars that are already 0.
	if (!G_DB_Wanted())
	{
		return 1;
	}

	if (!vg_progressdb.string[0])
	{
		G_Printf("^3WARNING: vg_progressdb is empty - XP save, prestige and skill rating are disabled\n");
		return 1;
	}

	if (!G_DB_ValidFileName(vg_progressdb.string))
	{
		G_Printf("^3WARNING: vg_progressdb '%s' must be a plain file name ending in .db (letters, digits, _ - .) - database disabled\n", vg_progressdb.string);
		return 1;
	}

	trap_Cvar_VariableStringBuffer("fs_homepath", homepath, sizeof(homepath));
	trap_Cvar_VariableStringBuffer("fs_game", gamedir, sizeof(gamedir));

	if (!homepath[0] || !gamedir[0])
	{
		G_Printf("^3WARNING: G_DB_Init: fs_homepath or fs_game is empty - database disabled\n");
		return 1;
	}

	// SQLite does not create directories, and fs_homepath/<fs_game>/
	// does not exist yet on a server whose mod files all live in
	// fs_basepath. Opening the file for APPEND through the engine
	// creates the directory and, if needed, an empty file (which SQLite
	// accepts as an empty database) without ever truncating an existing
	// database.
	if (trap_FS_FOpenFile(vg_progressdb.string, &f, FS_APPEND) >= 0 && f)
	{
		trap_FS_FCloseFile(f);
	}

	Q_strncpyz(level.database.path, va("%s/%s/%s", homepath, gamedir, vg_progressdb.string), MAX_OSPATH);

	if (G_DB_CreateSchema(level.database.path))
	{
		return 1;
	}

	// db sanity check (upstream): table and column checks per feature.
	// Always "db_mode 2" (a file) now, see the file header.
#ifdef FEATURE_RATING
	if (G_SkillRatingDBCheck(level.database.path, 2))
	{
		return 1;
	}
#endif

#ifdef FEATURE_PRESTIGE
	if (G_PrestigeDBCheck(level.database.path, 2))
	{
		return 1;
	}
#endif
	if (G_XPSaver_CheckDB(level.database.path, 2))
	{
		return 1;
	}

	// open db (upstream's db_mode 2 path)
	{
		char         *err_msg = NULL;
		sqlite3_stmt *sqlstmt;

		result = sqlite3_open_v2(level.database.path, &level.database.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);

		if (result != SQLITE_OK)
		{
			G_Printf("G_DB_Init: sqlite3_open_v2 failed: %s\n", sqlite3_errstr(result));
			return 1;
		}

		// set pragma sync off (upstream: the game writes in the main loop,
		// at disconnects and at intermission, and an fsync per row there
		// would stall the server; the trade-off is that a power loss or
		// OS crash can lose the last writes - a game crash cannot)
		result = sqlite3_prepare(level.database.db, "PRAGMA synchronous = OFF", -1, &sqlstmt, NULL);

		if (result != SQLITE_OK)
		{
			G_Printf("G_DB_Init: sqlite3_prepare failed: %s\n", sqlite3_errstr(result));
			return 1;
		}

		result = sqlite3_step(sqlstmt);

		if (result == SQLITE_DONE)
		{
			result = sqlite3_exec(level.database.db, "PRAGMA synchronous = OFF", NULL, NULL, &err_msg);

			if (result != SQLITE_OK)
			{
				G_Printf("G_DB_Init: sqlite3_exec:PRAGMA failed: %s\n", err_msg);
				sqlite3_free(err_msg);
				return 1;
			}
		}

		result = sqlite3_finalize(sqlstmt);

		if (result != SQLITE_OK)
		{
			G_Printf("G_DB_Init: sqlite3_finalize failed\n");
			return 1;
		}
	}

	// initialize db - keep it open until deinit
	level.database.initialized = 1;

	// VANGUARDMOD: one line per map so admins see where the data lives
	// and which SQLite the module carries (the engine logs its own,
	// different copy as "SQLite3 libversion ...").
	G_Printf("VanguardMod database: %s (SQLite %s, schema %d)\n", level.database.path, sqlite3_libversion(), G_DB_SCHEMA_VERSION);

	return 0;
}

/**
 * @brief G_DB_GuidUsable - may this GUID be used in an SQL statement?
 *
 * VANGUARDMOD: the upstream skill rating and prestige queries put the
 * client's cl_guid between single quotes with va(). With g_guidCheck 1
 * (the default) the engine-side check in ClientConnect only lets
 * 32 hex digits through, but with g_guidCheck 0 a client could send a
 * GUID containing a quote and break out of the SQL string. Refusing such
 * GUIDs (and empty ones, which would make all GUID-less players share
 * one row) keeps the upstream queries as they are. g_xp_saver.c binds
 * the GUID as a parameter and needs no such check, but uses it for the
 * empty case.
 */
qboolean G_DB_GuidUsable(const char *guid)
{
	return (guid && guid[0] && !strchr(guid, '\'')) ? qtrue : qfalse;
}

/**
 * @brief G_DB_DeInit
 * @return 0 if database is successfully deinitialized, 1 otherwise.
 */
int G_DB_DeInit()
{
	int result;

	if (!level.database.initialized)
	{
		G_Printf("G_DB_DeInit: access to non-initialized database\n");
		return 1;
	}

	// close db
	result = sqlite3_close(level.database.db);
	if (result != SQLITE_OK)
	{
		G_Printf("G_DB_DeInit: sqlite3_close failed: %s\n", sqlite3_errstr(result));
		return 1;
	}

	level.database.db          = NULL;
	level.database.path[0]     = '\0';
	level.database.initialized = 0;

	return 0;
}
#endif
