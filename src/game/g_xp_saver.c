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
 * @file g_xp_saver.c
 * @brief Stores, loads and resets XP
 *
 * VANGUARDMOD v0.15.0: restored from upstream ETLegacy commit 33b3843
 * (the tree VanguardMod was imported from; upstream rewrote XP save
 * later). Until v0.14.x this file was replaced by no-op stubs, because
 * the release builds had no SQLite (FEATURE_DBMS off). Now the modules
 * carry a static SQLite (cmake/VanguardBundledLibs.cmake) and the
 * stubs remain only for builds without FEATURE_DBMS
 * (g_xp_saver_stub.c).
 *
 * Kept from upstream: the xpsave_users table layout (skills and medals
 * as native-endian int blobs), the call sites and the g_xpSaver bits
 * (XPSF_* in g_local.h), the import of old .xp files (bit 32).
 *
 * Changed, each for a reason found while restoring it:
 *  - The GUID is BOUND as an SQL parameter instead of being formatted
 *    into the statement with va(): with g_guidCheck 0 a client chooses
 *    its cl_guid freely, and a quote in it would have changed the SQL.
 *  - The GUID comes from client->pers.cl_guid (validated and fixed at
 *    connect, g_client.c ClientConnect; ClientUserinfoChanged drops a
 *    client that changes it) instead of re-reading the userinfo.
 *    Clients without a GUID are not saved: they would all share the
 *    row of the empty GUID.
 *  - Insert-or-update is one UPSERT statement instead of SELECT, then
 *    INSERT or UPDATE.
 *  - Stored blobs are size-checked before reading (upstream read
 *    SK_NUM_SKILLS ints from whatever the row held).
 *  - g_xpSaverMaxAge: upstream compared mktime() of the local time with
 *    the UTC CURRENT_TIMESTAMP (off by the server's UTC offset) and
 *    wiped on read. VanguardMod lets SQLite do the arithmetic in UTC
 *    and prunes expired rows once per map (G_XPSaver_Prune), and
 *    0 means "keep forever" (upstream: 0 = expire at once, which made
 *    the value useless).
 *  - The .xp import used a strdup()'d GUID freed with Com_Dealloc and
 *    skipped advancing its file pointer after a failed write (so one
 *    bad file was processed again and again); it now uses a fixed
 *    buffer and one loop.
 */

#include "g_local.h"

#ifdef FEATURE_DBMS
#include <sqlite3.h>

/// One player's saved data. VANGUARDMOD: fixed GUID buffer (the .xp
/// import fills it from a file name, see G_XPFile_Parse).
typedef struct xpData_s
{
	char guid[MAX_GUID_LENGTH + 1];
	int skillpoints[SK_NUM_SKILLS];
	int medals[SK_NUM_SKILLS];
} xpData_t;

static int G_XPSaver_Read(xpData_t *xp_data);
static int G_XPSaver_Write(const xpData_t *xp_data);

#define XP_FILE_MAGIC 0x0ACED00D  // Little-endian version of 0D D0 CE 0A
#define NUM_FILES_BUFFER 262144

#define XPCHECK_SQLWRAP_TABLES "SELECT * FROM xpsave_users;"
#define XPCHECK_SQLWRAP_SCHEMA "SELECT guid, skills, medals, created, updated FROM xpsave_users;"
// VANGUARDMOD: ?1 = GUID (bound, never formatted into the SQL)
#define XPUSERS_SQLWRAP_SELECT "SELECT skills, medals FROM xpsave_users WHERE guid = ?1;"
#define XPUSERS_SQLWRAP_UPSERT "INSERT INTO xpsave_users (guid, skills, medals, created, updated) " \
	                           "VALUES (?1, ?2, ?3, CURRENT_TIMESTAMP, CURRENT_TIMESTAMP) " \
	                           "ON CONFLICT(guid) DO UPDATE SET skills = excluded.skills, medals = excluded.medals, updated = CURRENT_TIMESTAMP;"
#define XPUSERS_SQLWRAP_DELETE "DELETE FROM xpsave_users"
// VANGUARDMOD: CURRENT_TIMESTAMP and datetime('now') are both UTC, so
// the age is exact whatever the server's time zone.
#define XPUSERS_SQLWRAP_PRUNE  "DELETE FROM xpsave_users WHERE updated < datetime('now', ?1);"

/**
 * @brief Checks if database exists, if tables exist and if schemas are correct
 * @param[in] db_path
 * @param[in] db_mode
 * @return 0 if database check is successful, 1 otherwise.
 */
int G_XPSaver_CheckDB(char *db_path, int db_mode)
{
	int     result;
	sqlite3 *db;

	if (!db_path || db_path[0] == '\0')
	{
		G_Printf("G_XPSaver_CheckDB: invalid path specified\n");
		return 1;
	}

	// check if database can be opened
	if (db_mode == 1)
	{
		result = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_MEMORY | SQLITE_OPEN_SHAREDCACHE, NULL);
	}
	else // db_mode 2
	{
		result = sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READWRITE, NULL);
	}

	if (result != SQLITE_OK)
	{
		G_Printf("G_XPSaver_CheckDB: sqlite3_open_v2 failed: %s\n", sqlite3_errstr(result));
		sqlite3_close(db);
		return 1;
	}

	// check if tables exist
	result = sqlite3_exec(db, XPCHECK_SQLWRAP_TABLES, NULL, NULL, NULL);

	if (result != SQLITE_OK)
	{
		G_Printf("G_XPSaver_CheckDB: sqlite3_exec XPCHECK_SQLWRAP_TABLES failed: %s\n", sqlite3_errstr(result));
		sqlite3_close(db);
		return 1;
	}

	// check schema
	result = sqlite3_exec(db, XPCHECK_SQLWRAP_SCHEMA, NULL, NULL, NULL);

	if (result != SQLITE_OK)
	{
		G_Printf("G_XPSaver_CheckDB: sqlite3_exec XPCHECK_SQLWRAP_SCHEMA failed: %s\n", sqlite3_errstr(result));
		sqlite3_close(db);
		return 1;
	}

	// all ok
	result = sqlite3_close(db);

	if (result != SQLITE_OK)
	{
		G_Printf("G_XPSaver_CheckDB: sqlite3_close failed: %s\n", sqlite3_errstr(result));
		return 1;
	}

	return 0;
}

/**
 * @brief G_XPSaver_ClientGuid - the GUID to save a client under, or NULL.
 *
 * VANGUARDMOD: bots and clients without a GUID are never saved (see the
 * file header).
 */
static const char *G_XPSaver_ClientGuid(gclient_t *cl)
{
	gentity_t *ent = g_entities + (cl - level.clients);

	if (ent->r.svFlags & SVF_BOT)
	{
		return NULL;
	}

	if (!cl->pers.cl_guid[0])
	{
		return NULL;
	}

	return cl->pers.cl_guid;
}

/**
 * @brief Retrieves xp for a client
 * @param[in] cl
 */
void G_XPSaver_Load(gclient_t *cl)
{
	const char *guid;
	int        i;
	xpData_t   xp_data;

	if (!level.database.initialized)
	{
		G_Printf("G_XPSaver_Load: access to non-initialized database\n");
		return;
	}

	if (!cl)
	{
		return;
	}

	guid = G_XPSaver_ClientGuid(cl);
	if (!guid)
	{
		return;
	}

	Q_strncpyz(xp_data.guid, guid, sizeof(xp_data.guid));

	// retrieve current xp or assign default values
	if (G_XPSaver_Read(&xp_data))
	{
		return;
	}

	// assign user data to session
	cl->sess.startxptotal = 0;
	for (i = 0; i < SK_NUM_SKILLS; i++)
	{
		cl->sess.skillpoints[i]      = xp_data.skillpoints[i];
		cl->sess.startskillpoints[i] = xp_data.skillpoints[i];
		cl->sess.startxptotal       += xp_data.skillpoints[i];
		cl->sess.medals[i]          += xp_data.medals[i];
	}
}

/**
 * @brief Updates xp stats and timestamp for client
 * @param[in] cl
 */
void G_XPSaver_Store(gclient_t *cl)
{
	const char *guid;
	int        i;
	xpData_t   xp_data;

	if (!level.database.initialized)
	{
		G_Printf("G_XPSaver_Store: access to non-initialized database\n");
		return;
	}

	if (!cl)
	{
		return;
	}

	// don't record any data in warmup
	if (level.warmupTime)
	{
		return;
	}

	guid = G_XPSaver_ClientGuid(cl);
	if (!guid)
	{
		return;
	}

	Q_strncpyz(xp_data.guid, guid, sizeof(xp_data.guid));

	for (i = 0; i < SK_NUM_SKILLS; i++)
	{
		xp_data.skillpoints[i] = (int)cl->sess.skillpoints[i];
		xp_data.medals[i]      = (int)cl->sess.medals[i];
	}

	// save or update xp
	(void) G_XPSaver_Write(&xp_data);
}

/**
 * @brief Retrieves XP from the xpsave_users table
 * @param[in,out] xp_data guid in, skills and medals out (0 if not found)
 * @return 0 if successful (found or not found), 1 on a database error.
 */
static int G_XPSaver_Read(xpData_t *xp_data)
{
	int          result;
	sqlite3_stmt *sqlstmt;
	const int    expected = (int)sizeof(int) * SK_NUM_SKILLS;

	Com_Memset(xp_data->skillpoints, 0, sizeof(xp_data->skillpoints));
	Com_Memset(xp_data->medals, 0, sizeof(xp_data->medals));

	result = sqlite3_prepare_v2(level.database.db, XPUSERS_SQLWRAP_SELECT, -1, &sqlstmt, NULL);
	if (result != SQLITE_OK)
	{
		G_Printf("^3G_XPSaver_Read: prepare failed: %s\n", sqlite3_errmsg(level.database.db));
		return 1;
	}

	sqlite3_bind_text(sqlstmt, 1, xp_data->guid, -1, SQLITE_STATIC);

	result = sqlite3_step(sqlstmt);

	if (result == SQLITE_ROW)
	{
		// VANGUARDMOD: only use blobs of exactly the size we write; a
		// row from a build with a different SK_NUM_SKILLS (or a damaged
		// one) is ignored instead of read past its end.
		if (sqlite3_column_bytes(sqlstmt, 0) == expected && sqlite3_column_bytes(sqlstmt, 1) == expected)
		{
			Com_Memcpy(xp_data->skillpoints, sqlite3_column_blob(sqlstmt, 0), expected);
			Com_Memcpy(xp_data->medals, sqlite3_column_blob(sqlstmt, 1), expected);
		}
		else
		{
			G_Printf("^3G_XPSaver_Read: ignoring saved XP of %s (unexpected blob size)\n", xp_data->guid);
		}
	}
	else if (result != SQLITE_DONE) // SQLITE_DONE = no entry, keep the zeros
	{
		G_Printf("^3G_XPSaver_Read: step failed: %s\n", sqlite3_errmsg(level.database.db));
		sqlite3_finalize(sqlstmt);
		return 1;
	}

	sqlite3_finalize(sqlstmt);
	return 0;
}

/**
 * @brief Sets or updates skills and medals
 * @param[in] xp_data
 * @return 0 if successful, 1 otherwise.
 */
static int G_XPSaver_Write(const xpData_t *xp_data)
{
	int          result;
	sqlite3_stmt *sqlstmt;

	if (!level.database.initialized)
	{
		G_Printf("G_XPSaver_Write: access to non-initialized database\n");
		return 1;
	}

	result = sqlite3_prepare_v2(level.database.db, XPUSERS_SQLWRAP_UPSERT, -1, &sqlstmt, NULL);
	if (result != SQLITE_OK)
	{
		G_Printf("^3G_XPSaver_Write: prepare failed: %s\n", sqlite3_errmsg(level.database.db));
		return 1;
	}

	sqlite3_bind_text(sqlstmt, 1, xp_data->guid, -1, SQLITE_STATIC);
	sqlite3_bind_blob(sqlstmt, 2, xp_data->skillpoints, (int)sizeof(xp_data->skillpoints), SQLITE_STATIC);
	sqlite3_bind_blob(sqlstmt, 3, xp_data->medals, (int)sizeof(xp_data->medals), SQLITE_STATIC);

	result = sqlite3_step(sqlstmt);
	if (result != SQLITE_DONE)
	{
		G_Printf("^3G_XPSaver_Write: step failed: %s\n", sqlite3_errmsg(level.database.db));
		sqlite3_finalize(sqlstmt);
		return 1;
	}

	sqlite3_finalize(sqlstmt);
	return 0;
}

/**
 * @brief Clears any xp data from the table
 * @return 0 if successful, 1 otherwise.
 */
int G_XPSaver_Clear()
{
	int  result;
	char *err_msg = NULL;

	if (!level.database.initialized)
	{
		G_Printf("G_XPSaver_Clear: access to non-initialized database\n");
		return 1;
	}

	result = sqlite3_exec(level.database.db, XPUSERS_SQLWRAP_DELETE, 0, 0, &err_msg);

	if (result != SQLITE_OK)
	{
		G_Printf("G_XPSaver_Clear: sqlite3_exec failed: %s\n", err_msg);
		sqlite3_free(err_msg);
		return 1;
	}

	return 0;
}

/**
 * @brief G_XPSaver_Prune - delete saves older than g_xpSaverMaxAge seconds.
 *
 * VANGUARDMOD: called once per map from G_InitGame. 0 (or less) keeps
 * saved XP forever. Rows are deleted, not zeroed, so the table only
 * holds players who came back in time.
 */
void G_XPSaver_Prune(void)
{
	int          result;
	sqlite3_stmt *sqlstmt;

	if (!level.database.initialized || g_xpSaverMaxAge.integer <= 0)
	{
		return;
	}

	result = sqlite3_prepare_v2(level.database.db, XPUSERS_SQLWRAP_PRUNE, -1, &sqlstmt, NULL);
	if (result != SQLITE_OK)
	{
		G_Printf("^3G_XPSaver_Prune: prepare failed: %s\n", sqlite3_errmsg(level.database.db));
		return;
	}

	// datetime('now', '-86400 seconds')
	sqlite3_bind_text(sqlstmt, 1, va("-%d seconds", g_xpSaverMaxAge.integer), -1, SQLITE_TRANSIENT);

	result = sqlite3_step(sqlstmt);
	if (result != SQLITE_DONE)
	{
		G_Printf("^3G_XPSaver_Prune: step failed: %s\n", sqlite3_errmsg(level.database.db));
	}
	else if (sqlite3_changes(level.database.db) > 0)
	{
		G_Printf("XP save: removed %d save(s) older than g_xpSaverMaxAge %d s\n", sqlite3_changes(level.database.db), g_xpSaverMaxAge.integer);
	}

	sqlite3_finalize(sqlstmt);
}

/**
 * @brief Parses the .xp file
 * @return 0 if successful, 1 otherwise.
 */
static int G_XPFile_Parse(const char *filepath, xpData_t *xp_data)
{
	fileHandle_t f;
	int          len;
	int32_t      magic;
	char         name_buffer[40];
	const char   *dot;
	const char   *basename;
	int32_t      dummy;
	float        skill_float;
	int          i;

	// Extract GUID from filename
	basename = strrchr(filepath, '/');
	if (!basename)
	{
		basename = strrchr(filepath, '\\');
	}
	basename = basename ? basename + 1 : filepath;

	dot = strrchr(basename, '.');

	if (!dot || Q_stricmp(dot, ".xp"))
	{
		G_Printf("ParseXPFile: Not an XP file: %s\n", basename);
		return 1;
	}

	if (dot - basename != MAX_GUID_LENGTH)
	{
		G_Printf("ParseXPFile: Invalid GUID length in filename: %s\n", basename);
		return 1;
	}

	Com_Memcpy(xp_data->guid, basename, MAX_GUID_LENGTH);
	xp_data->guid[MAX_GUID_LENGTH] = '\0';

	len = trap_FS_FOpenFile(filepath, &f, FS_READ);
	if (len <= 0 || f == 0)
	{
		G_Printf("ParseXPFile: Could not open file: %s (len: %d)\n", filepath, len);
		if (f)
		{
			trap_FS_FCloseFile(f);
		}
		return 1;
	}

	// Check file size (should be at least 76 bytes)
	if (len < 0x4C)
	{
		G_Printf("ParseXPFile: File too small: %s (size: %d)\n", filepath, len);
		trap_FS_FCloseFile(f);
		return 1;
	}

	// Read and verify magic number
	trap_FS_Read(&magic, sizeof(int32_t), f);

	if (magic != XP_FILE_MAGIC)
	{
		G_Printf("ParseXPFile: Invalid magic number in: %s (got: 0x%08X, expected: 0x%08X)\n", filepath, magic, XP_FILE_MAGIC);
		trap_FS_FCloseFile(f);
		return 1;
	}

	// Skip version/flags (4 bytes) and the player name (40 bytes)
	trap_FS_Read(&dummy, sizeof(int32_t), f);
	trap_FS_Read(name_buffer, sizeof(name_buffer), f);

	// Read skillpoints
	for (i = 0; i < SK_NUM_SKILLS; i++)
	{
		trap_FS_Read(&skill_float, sizeof(float), f);
		xp_data->skillpoints[i] = (int)skill_float;
		xp_data->medals[i]      = 0; // .xp files don't contain medals
	}

	trap_FS_FCloseFile(f);

	G_Printf("ParseXPFile: Successfully parsed %s\n", basename);
	return 0;
}

/**
 * @brief Convert/Import any xp file into the database
 *
 * Reads every xpsave/<GUID>.xp file of the mod directory and stores it.
 * VANGUARDMOD: one loop (upstream listed the files in a first pass just
 * to print them, then imported in a second).
 */
void G_XPSaver_Convert()
{
	const char *xp_dir = "xpsave";
	int        numFiles, i, imported = 0;
	char       *fileList;
	char       *filePtr;
	xpData_t   xp_data;

	if (!level.database.initialized)
	{
		G_Printf("G_XPSaver_Convert: access to non-initialized database\n");
		return;
	}

	G_Printf("=== Starting XP Import from %s ===\n", xp_dir);

	fileList = Com_Allocate(NUM_FILES_BUFFER);
	if (!fileList)
	{
		G_Printf("ERROR: Cannot allocate file list buffer (%d bytes)\n", NUM_FILES_BUFFER);
		return;
	}

	numFiles = trap_FS_GetFileList(xp_dir, ".xp", fileList, NUM_FILES_BUFFER);

	filePtr = fileList;
	for (i = 0; i < numFiles && *filePtr; i++)
	{
		char filepath[MAX_QPATH];
		int  fileLen = strlen(filePtr);

		Com_sprintf(filepath, sizeof(filepath), "%s/%s", xp_dir, filePtr);

		if (G_XPFile_Parse(filepath, &xp_data) == 0)
		{
			if (G_XPSaver_Write(&xp_data) == 0)
			{
				imported++;
			}
		}
		else
		{
			G_Printf("Failed to parse: %s\n", filePtr);
		}

		filePtr += fileLen + 1;
	}

	Com_Dealloc(fileList);
	G_Printf("=== Import Complete: %d of %d file(s) ===\n", imported, numFiles > 0 ? numFiles : 0);
}

#endif // FEATURE_DBMS
