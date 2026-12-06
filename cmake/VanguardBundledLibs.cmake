# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# VanguardBundledLibs.cmake — the two third-party libraries the server
# module needs for XP save, prestige, skill rating and Lua scripts
# (since v0.15.0), built from pinned upstream sources in vendor/.
#
# Why this file exists
# --------------------
# Upstream ETLegacy builds its bundled libraries from the etlegacy-libs
# git submodule (libs/). VanguardMod never imported that submodule
# (scripts/bootstrap.sh copies src/, cmake/, vendor/, ... only), so
# cmake/ETLBundledLibs.cmake used to stop with "Bundled libraries were
# not found" and every build ran with -DBUNDLED_LIBS=OFF
# -DFEATURE_LUA=OFF -DFEATURE_DBMS=OFF: g_xpSaver, g_prestige,
# g_skillRating and lua_modules did nothing in release builds.
#
# Instead of pulling a 300 MB submodule for two libraries, VanguardMod
# vendors exactly these two, byte-identical to their official release
# archives (checksums: scripts/ci/verify-vendored-libs.sh):
#
#   vendor/sqlite3/  SQLite 3.54.1 amalgamation (public domain)
#   vendor/lua/      Lua 5.4.9, library sources only (MIT)
#
# cmake/ETLBundledLibs.cmake includes this file when libs/ is absent.
# It defines the two targets the upstream CMake expects from the
# submodule, with the same names, so ETLSetupFeatures.cmake and
# ETLBuildMod.cmake work unchanged:
#
#   bundled_sqlite3   STATIC library (linked by qagame, ETLBuildMod.cmake)
#   bundled_lua_int   INTERFACE target carrying the static bundled_lua
#                     plus its include path (qagame_libraries and
#                     tvgame_libraries, ETLSetupFeatures.cmake)
#
# Self-contained modules
# ----------------------
# Both libraries are linked STATICALLY into the module, so a server
# owner installs nothing new: no libsqlite3/liblua package, no extra
# .so/.dll next to the module. Their symbols are not exported either:
# cmake/ETLPlatform.cmake compiles everything (these archives included)
# with -fvisibility=hidden on Linux/macOS, and MinGW exports only the
# __declspec(dllexport) entry points. That matters on Linux: the ETL
# engine has its own SQLite copy; with exported symbols the dynamic
# linker could bind the module's sqlite3_* calls to the engine's copy
# (symbol interposition) and mix two library versions.
# scripts/ci/verify-mod-libs.sh checks all of this on every platform
# (no new DLL/.so dependency, no exported sqlite3_/lua_ symbol).
#
# Clean-room note: only the upstream library sources are used here; no
# code from other ET mods.

if(NOT BUILD_MOD)
	message(FATAL_ERROR "VanguardBundledLibs.cmake: the vendored SQLite/Lua are only wired up for the mod build (BUILD_MOD=ON). Engine builds need the upstream libs/ submodule or -DBUNDLED_LIBS=OFF with system libraries.")
endif()

# Every other BUNDLED_* option would need libs/ — fail early with a
# clear message instead of a missing-target error deep in the build.
# (BUNDLED_CJSON is fine: cJSON is vendored and always compiled in,
# see cmake/ETLTargets.cmake; the option itself is never read.)
foreach(_vg_lib SDL ZLIB MINIZIP JPEG PNG CURL OPENSSL WOLFSSL LUAJIT OGG_VORBIS THEORA OPENAL OPENAL_INCLUDE GLEW FREETYPE)
	if(BUNDLED_${_vg_lib})
		message(FATAL_ERROR "BUNDLED_${_vg_lib}=ON needs the upstream etlegacy-libs submodule (libs/), which VanguardMod does not ship. Only SQLite and Lua are vendored (cmake/VanguardBundledLibs.cmake). Turn BUNDLED_${_vg_lib} off.")
	endif()
endforeach()

set(VG_VENDOR_DIR "${CMAKE_SOURCE_DIR}/vendor")

#-----------------------------------------------------------------
# SQLite (qagame only: XP save, prestige, skill rating, LuaSQL)
#-----------------------------------------------------------------
if(BUNDLED_SQLITE3)
	add_library(bundled_sqlite3 STATIC "${VG_VENDOR_DIR}/sqlite3/sqlite3.c")
	target_include_directories(bundled_sqlite3 PUBLIC "${VG_VENDOR_DIR}/sqlite3")
	# Linked into a shared module, so the archive must be PIC on every
	# platform (upstream's sqlite3/CMakeLists.txt adds -fPIC by hand).
	set_target_properties(bundled_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
	target_compile_definitions(bundled_sqlite3 PRIVATE
		# The game calls SQLite from one thread only (the main game
		# loop; the WolfGuard worker threads never touch the DB). Same
		# choice as upstream's bundled build. Also drops the pthread
		# dependency of the mutex layer.
		SQLITE_THREADSAFE=0
		# No run-time loading of SQLite extensions: removes dlopen()/
		# LoadLibrary from SQLite (no libdl, no attack surface through
		# load_extension() in Lua/LuaSQL SQL strings).
		SQLITE_OMIT_LOAD_EXTENSION=1
		# Upstream's build sets this too: the mod compiles with
		# -ffast-math in places, which breaks SQLite's own isnan().
		SQLITE_HAVE_ISNAN=1
		# Recommended by sqlite.org for embedded use; none of these are
		# used by the game code (src/game/g_db.c, g_xp_saver.c,
		# g_prestige.c, g_skillrating.c, vendor/luasql/).
		SQLITE_OMIT_DEPRECATED=1
		SQLITE_DEFAULT_MEMSTATUS=0
	)
	if(WIN32)
		# SQLite's Windows VFS calls GetTickCount64 (Vista+). The game
		# modules get WINVER=0x601 (Windows 7) through shared_libraries
		# (cmake/ETLPlatform.cmake), but this archive does not link that
		# interface target, and MinGW's default _WIN32_WINNT is older -
		# without the same minimum the declaration is missing. Windows 7
		# is what the ETLegacy engine itself requires.
		target_compile_definitions(bundled_sqlite3 PRIVATE WINVER=0x0601 _WIN32_WINNT=0x0601)
	endif()
	if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
		# Third-party code: do not drown the build log in warnings the
		# mod's own -Wall finds in upstream SQLite (and never fix them
		# here, the files stay byte-identical to the release).
		target_compile_options(bundled_sqlite3 PRIVATE -w)
	endif()
	set_target_properties(bundled_sqlite3 PROPERTIES FOLDER "Bundled")
	message(STATUS "Using vendored SQLite 3.54.1 (vendor/sqlite3, static)")
endif()

#-----------------------------------------------------------------
# Lua 5.4 (qagame + tvgame: lua_modules / g_luaModuleList)
#-----------------------------------------------------------------
if(BUNDLED_LUA)
	file(GLOB VG_LUA_SRC "${VG_VENDOR_DIR}/lua/src/*.c")
	# vendor/lua/src holds the library only: the stand-alone lua/luac
	# programs (lua.c, luac.c) were left out when vendoring.
	add_library(bundled_lua STATIC ${VG_LUA_SRC})
	set_target_properties(bundled_lua PROPERTIES POSITION_INDEPENDENT_CODE ON FOLDER "Bundled")
	if(APPLE OR (UNIX AND NOT WIN32))
		# POSIX features (mkstemp for io.tmpfile, popen for io.popen),
		# like upstream's "make posix". Deliberately NOT LUA_USE_LINUX /
		# LUA_USE_MACOSX: those add LUA_USE_DLOPEN (native C modules via
		# dlopen and an extra -ldl). Native Lua modules are switched off
		# on every platform anyway (src/game/g_lua.c, G_LuaStartVM), so
		# Windows behaves the same.
		target_compile_definitions(bundled_lua PRIVATE LUA_USE_POSIX)
	endif()
	if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
		target_compile_options(bundled_lua PRIVATE -w)
	endif()

	add_library(bundled_lua_int INTERFACE)
	target_link_libraries(bundled_lua_int INTERFACE bundled_lua)
	target_include_directories(bundled_lua_int INTERFACE "${VG_VENDOR_DIR}/lua/src")
	# Same define as upstream's libs/CMakeLists.txt (g_lua.h reads it).
	target_compile_definitions(bundled_lua_int INTERFACE BUNDLED_LUA)
	message(STATUS "Using vendored Lua 5.4.9 (vendor/lua, static)")
endif()
