# Modifications for VanguardMod:
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Modified for VanguardMod (https://vanguardmod.com).
# Modifications licensed under GPL-3.0-or-later (consistent with original).
#
# Vanguard-specific additions: BONE_HITTESTS=1 propagation across
# qagame compile units, multi-platform cgame/ui bundling into
# vanguard_v*.pk3 (VANGUARD_EXTRA_MOD_DIRS, see the mod pk3 section).

#-----------------------------------------------------------------
# Build mod pack
#-----------------------------------------------------------------

# find libm where it exists and link game modules against it
include(CheckLibraryExists)
check_library_exists(m pow "" LIBM)
if(LIBM)
    target_link_libraries(cgame_libraries INTERFACE m)
    target_link_libraries(ui_libraries INTERFACE m)
    target_link_libraries(qagame_libraries INTERFACE m)
    target_link_libraries(tvgame_libraries INTERFACE m)
endif()

# Keep stricter undefined-symbol checks scoped to the ET:L VM modules so
# bundled third-party libraries continue to use their own upstream defaults.
function(etl_enforce_linux_mod_no_undefined target_name)
	if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
		target_link_options(${target_name} PRIVATE LINKER:--no-undefined)
	endif()
endfunction()

#
# cgame
#
if(BUILD_CLIENT_MOD)
	add_library(cgame MODULE ${CGAME_SRC})
	target_link_libraries(cgame cgame_libraries mod_libraries)
	etl_enforce_linux_mod_no_undefined(cgame)

	set_target_properties(cgame
		PROPERTIES
		PREFIX ""
		C_STANDARD 90
		OUTPUT_NAME "cgame${LIB_SUFFIX}${ARCH}"
		LIBRARY_OUTPUT_DIRECTORY "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MODNAME}"
	)
	target_compile_definitions(cgame PRIVATE CGAMEDLL=1 MODLIB=1)
endif()

#
# ui
#
if(BUILD_CLIENT_MOD)
	add_library(ui MODULE ${UI_SRC})
	target_link_libraries(ui ui_libraries mod_libraries)
	etl_enforce_linux_mod_no_undefined(ui)

	set_target_properties(ui
		PROPERTIES
		PREFIX ""
		C_STANDARD 90
		OUTPUT_NAME "ui${LIB_SUFFIX}${ARCH}"
		LIBRARY_OUTPUT_DIRECTORY "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MODNAME}"
	)
	target_compile_definitions(ui PRIVATE UIDLL=1 MODLIB=1)
endif()

#
# qagame
#
if(BUILD_SERVER_MOD)
	add_library(qagame MODULE ${QAGAME_SRC})
	target_link_libraries(qagame qagame_libraries mod_libraries)
	etl_enforce_linux_mod_no_undefined(qagame)

	if(FEATURE_LUASQL AND FEATURE_DBMS)
		target_compile_definitions(qagame PRIVATE FEATURE_DBMS FEATURE_LUASQL)

		if(BUNDLED_SQLITE3)
			target_link_libraries(qagame bundled_sqlite3)
		else() # BUNDLED_SQLITE3
			find_package(SQLite3 REQUIRED)
			target_link_libraries(qagame ${SQLITE3_LIBRARY})
			target_include_directories(qagame PUBLIC ${SQLITE3_INCLUDE_DIR})
		endif()

		FILE(GLOB LUASQL_SRC
			"vendor/luasql/luasql.c"
			"vendor/luasql/luasql.h"
			"vendor/luasql/ls_sqlite3.c"
		)
		set(QAGAME_SRC ${QAGAME_SRC} ${LUASQL_SRC})
	endif()

	if(FEATURE_SERVERMDX)
		target_compile_definitions(qagame PRIVATE FEATURE_SERVERMDX)
	endif()

	# VANGUARDMOD: propagate BONE_HITTESTS to all qagame compile units
	# (Phase 6.0). The header-level #define in src/game/g_mdx.h is only
	# visible to files that include that header; shared sources like
	# src/qcommon/q_math.c (which contains the BONE_HITTESTS-gated
	# quat_from_axis helper) need the define at the target level.
	# See docs/PHASE_6_PLAN.md and docs/HITS_FORMAT.md.
	target_compile_definitions(qagame PRIVATE BONE_HITTESTS=1)
	# END VANGUARDMOD

	# VANGUARDMOD v0.6.0: WolfGuard plugin layer.
	# Everything in src/game/wolfguard/ is NOT picked up by
	# ETLSources.cmake's QAGAME_SRC glob (which is `src/game/*.c`,
	# non-recursive), so it is added here. Every build is the same: host
	# side (interface, dispatch, collectors, banner) plus the bridge
	# provider below (the null provider wg_stub.c until v0.8.x). The
	# FEATURE_WOLFGUARD switch to a private provider was removed in
	# v0.8.0 (decision D1: the closed logic is a separate agent
	# process, see the root CMakeLists.txt). The old
	# top-level wolfguard/ scaffold and cmake/WolfGuard.cmake were
	# removed when the hook surface was consolidated on API v2.
	target_sources(qagame PRIVATE
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_interface.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_host.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_host.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_telemetry.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_telemetry.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_checks.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_checks.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_integrity.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_integrity.c"
		# v0.9.0: named cvar rule sets + rate/snaps check (MOD-12) and
		# per-player state / wg_players (MOD-15).
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_cvarrules.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_cvarrules.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_players.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_players.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banner.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banner.c"
	)

	# The provider (v0.9.0): the open bridge to the separate WolfGuard
	# agent process, which replaced the null provider wg_stub.c. Defines
	# WG_GetProvider(); inert while the cvar wg_bridge is empty (the
	# default). It leaves WG_PROVIDER_ACTIVE clear, so the banner still
	# prints "WolfGuard: phase 1 (log-only signal collection)". The
	# bridge_* files are SDK-free C so tests/wolfguard/ can compile them
	# standalone; wg_bridge_io.c is the only one with OS headers.
	# No new library: SHA-256/HMAC are in-tree (wg_sha256.c), and the
	# Windows security calls are resolved from advapi32 at run time.
	target_sources(qagame PRIVATE
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_bridge.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_bridge_proto.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_bridge_proto.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_bridge_io.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_bridge_io.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_sha256.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_sha256.c"
		# v0.9.0 enforcement path (PHASE2 MOD-4..7), also SDK-free:
		# wg_messages = the player-visible texts and their input checks
		# (one place for the wording, D21), shared by the host and the
		# bridge; wg_denycache = the persisted deny cache of the bridge.
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_messages.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_messages.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_denycache.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_denycache.c"
	)

	# Signed global WolfGuard ban list (since v0.10.0): fetched from
	# vanguardmod.com and enforced by the host on every server, with or
	# without an agent. wg_banlist = SDK-free parser/verifier (unit test
	# tests/wg_banlist/), wg_banlist_io = worker thread + minimal HTTP +
	# files (OS headers; Winsock resolved at run time, so no new DLL
	# import), wg_banlist_game = game glue, wg_rootkeys.h = the trusted
	# ROOT public keys.
	target_sources(qagame PRIVATE
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist_io.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist_io.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist_game.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_banlist_game.c"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_rootkeys.h"
		"${CMAKE_SOURCE_DIR}/src/game/wolfguard/wg_ed25519.h"
		# Monocypher 4.0.2 (CC0-1.0 OR BSD-2-Clause, vendor/monocypher/,
		# byte-identical to the upstream release): Ed25519 signature
		# check. qagame only — cgame/ui never verify anything.
		"${CMAKE_SOURCE_DIR}/vendor/monocypher/monocypher.c"
		"${CMAKE_SOURCE_DIR}/vendor/monocypher/optional/monocypher-ed25519.c"
	)
	# The vendored Monocypher is C99 (// comments, declarations in for
	# loops) while qagame is C90. Compile just these two files as C99:
	# the per-file -std comes after the target's -std on the command line
	# and wins (GCC and Clang, the only compilers the mod is built with).
	# The game code never includes the C99 headers; it uses the C89
	# declarations in wg_ed25519.h.
	# (COMPILE_FLAGS rather than COMPILE_OPTIONS: the latter needs CMake
	# 3.11, the project's minimum is 3.10.)
	if(NOT MSVC)
		set_source_files_properties(
			"${CMAKE_SOURCE_DIR}/vendor/monocypher/monocypher.c"
			"${CMAKE_SOURCE_DIR}/vendor/monocypher/optional/monocypher-ed25519.c"
			PROPERTIES COMPILE_FLAGS "-std=gnu99 -Wno-declaration-after-statement")
	endif()
	# (-Wno-declaration-after-statement: ETLPlatform.cmake enables that
	# C90 style warning globally; it is meaningless for C99 code that we
	# keep byte-identical to upstream.)
	# monocypher-ed25519.c includes "monocypher.h" from the parent
	# directory. Only the vendored .c files include Monocypher headers.
	target_include_directories(qagame PRIVATE "${CMAKE_SOURCE_DIR}/vendor/monocypher")
	# The download runs in a worker thread (wg_banlist_io.h). POSIX
	# platforms need the threads library linked into qagame (on older
	# glibc, e.g. the armv7/i386 cross toolchains, pthread_create is not
	# in libc); Windows uses Win32 threads from kernel32 and needs none.
	if(NOT WIN32)
		set(THREADS_PREFER_PTHREAD_FLAG ON)
		find_package(Threads REQUIRED)
		target_link_libraries(qagame Threads::Threads)
	endif()
	if(WG_BANLIST_TEST_ROOT)
		message(WARNING "WG_BANLIST_TEST_ROOT=ON: qagame accepts a TEST root key via "
		                "wg_banlist_testroot. Test builds only - never ship this qagame.")
		target_compile_definitions(qagame PRIVATE WG_BANLIST_TEST_ROOT)
	endif()
	# END VANGUARDMOD v0.6.0

	set_target_properties(qagame
		PROPERTIES
		PREFIX ""
		C_STANDARD 90
		OUTPUT_NAME "qagame${LIB_SUFFIX}${ARCH}"
		LIBRARY_OUTPUT_DIRECTORY "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
	)
	target_compile_definitions(qagame PRIVATE GAMEDLL=1 MODLIB=1)
endif()

#
# tvgame
#
if(BUILD_SERVER_MOD)
	add_library(tvgame MODULE ${TVGAME_SRC})
	target_link_libraries(tvgame tvgame_libraries mod_libraries)
	etl_enforce_linux_mod_no_undefined(tvgame)

	if(FEATURE_LUASQL AND FEATURE_DBMS)
		target_compile_definitions(tvgame PRIVATE FEATURE_DBMS FEATURE_LUASQL)

		if(BUNDLED_SQLITE3)
			target_link_libraries(tvgame bundled_sqlite3)
		else() # BUNDLED_SQLITE3
			find_package(SQLite3 REQUIRED)
			target_link_libraries(tvgame ${SQLITE3_LIBRARY})
			target_include_directories(tvgame PUBLIC ${SQLITE3_INCLUDE_DIR})
		endif()

		FILE(GLOB LUASQL_SRC
			"vendor/luasql/luasql.c"
			"vendor/luasql/luasql.h"
			"vendor/luasql/ls_sqlite3.c"
		)
		set(TVGAME_SRC ${TVGAME_SRC} ${LUASQL_SRC})
	endif()

	set_target_properties(tvgame
		PROPERTIES
		PREFIX ""
		C_STANDARD 90
		OUTPUT_NAME "tvgame${LIB_SUFFIX}${ARCH}"
		LIBRARY_OUTPUT_DIRECTORY "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
		LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MODNAME}"
		RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MODNAME}"
	)
	target_compile_definitions(tvgame PRIVATE GAMEDLL=1 MODLIB=1)
endif()

# Build both architectures on older xcode versions
if(APPLE)

	if (DEFINED CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "")
		message(STATUS "Using the user provided osx architectures: ${CMAKE_OSX_ARCHITECTURES}")
		set(OSX_MOD_ARCH "${CMAKE_OSX_ARCHITECTURES}")
	else()

		execute_process(
			COMMAND uname -m
			OUTPUT_VARIABLE ETL_OSX_NATIVE_ARCHITECTURE
			OUTPUT_STRIP_TRAILING_WHITESPACE
		)

		check_c_compiler_flag("-arch i386" i386Supported)
		check_c_compiler_flag("-arch x86_64" x86_64Supported)
		check_c_compiler_flag("-arch arm64" arm64Supported)

		# Mojave was the last version to support 32 bit binaries and building.
		# Newer SDK's just fail compilation
		# TODO: maybe remove this whole thing after the next release.
		if(XCODE_SDK_VERSION LESS "10.14" AND CMAKE_OSX_DEPLOYMENT_TARGET LESS "10.14" AND i386Supported AND x86_64Supported)
			# Force universal mod on osx up to Mojave
			message(STATUS "Enabling MacOS x86 and x86_64 builds on mods")
			set(OSX_MOD_ARCH "i386;x86_64")
		elseif(XCODE_SDK_VERSION GREATER_EQUAL "11.00" AND x86_64Supported AND arm64Supported)
			message(STATUS "Enabling MacOS x86_64 and Arm builds on mods")
			set(OSX_MOD_ARCH "x86_64;arm64")
		else()
			# Using only the native arch
			message(STATUS "Only doing MacOS ${ETL_OSX_NATIVE_ARCHITECTURE} bit build")
			set(OSX_MOD_ARCH "${ETL_OSX_NATIVE_ARCHITECTURE}")
		endif()

	endif()

	if(BUILD_CLIENT_MOD)
		set_target_properties(cgame PROPERTIES OSX_ARCHITECTURES "${OSX_MOD_ARCH}" )
		set_target_properties(ui PROPERTIES OSX_ARCHITECTURES "${OSX_MOD_ARCH}" )
	endif()
elseif(ANDROID)
	if(BUILD_CLIENT_MOD)
		set_target_properties(cgame PROPERTIES PREFIX "lib")
		set_target_properties(ui PROPERTIES PREFIX "lib")
	endif()
endif()

# install bins of cgame, ui and qgame
if(BUILD_SERVER_MOD)
	install(TARGETS qagame tvgame
		RUNTIME DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
		LIBRARY DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
		ARCHIVE DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
	)
endif()

if(NOT BUILD_MOD_PK3 AND BUILD_CLIENT_MOD)
	install(TARGETS cgame ui
		RUNTIME DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
		LIBRARY DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
		ARCHIVE DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
	)
endif()

#
# mod pk3
#
if(BUILD_MOD_PK3)
	# Vanguard (v0.15.1): the pk3 is named vanguard_<padded version>.pk3,
	# e.g. vanguard_v000.015.001.pk3, so that name order = version order.
	# ETLegacy loads the pk3s of a mod folder sorted by name and the last
	# one wins; with plain numbers an old vanguard_v0.8.0.pk3 in a
	# player's folder shadowed every newer release outside sv_pure. Full
	# reasoning: cmake/VanguardPk3Name.cmake and scripts/ci/pk3-name.sh.
	include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VanguardPk3Name.cmake")
	vg_pk3_token(VANGUARD_PK3_TOKEN "${ETL_CMAKE_VERSION_SHORT}")
	set(VANGUARD_PK3_FILE "${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/${MODNAME}_${VANGUARD_PK3_TOKEN}.pk3")
	message(STATUS "Vanguard: mod pk3 ${MODNAME}_${VANGUARD_PK3_TOKEN}.pk3 (version ${ETL_CMAKE_VERSION_SHORT})")

	# etmain
	file(GLOB_RECURSE	ETMAIN_FILES			CONFIGURE_DEPENDS	"${CMAKE_CURRENT_SOURCE_DIR}/etmain/*")
	file(GLOB			ETMAIN_FILES_SHALLOW	CONFIGURE_DEPENDS	"${CMAKE_CURRENT_SOURCE_DIR}/etmain/*")

	# Vanguard: filter pak0/1/2.pk3 and mp_bin.pk3 — these are genuine Activision
	# Wolfenstein: Enemy Territory paydata that some devs keep in etmain/ for
	# local play. Upstream's source tree never contains them, so upstream's
	# unfiltered GLOB is safe there; for us it would silently bundle 200+ MB of
	# copyrighted content into a redistributable .pk3. Re-add this filter when
	# re-syncing from etlegacy.git master.
	list(FILTER ETMAIN_FILES         EXCLUDE REGEX "/(pak[0-2]|mp_bin)\\.pk3$")
	list(FILTER ETMAIN_FILES_SHALLOW EXCLUDE REGEX "/(pak[0-2]|mp_bin)\\.pk3$")

	set(ETMAIN_FILE_LIST_REL "")
	foreach(FILE ${ETMAIN_FILES_SHALLOW})
		file(RELATIVE_PATH REL "${CMAKE_CURRENT_SOURCE_DIR}/etmain" ${FILE})
		list(APPEND ETMAIN_FILES_SHALLOW_REL ${REL})
	endforeach()
	foreach(FILE ${ETMAIN_FILES})
		file(RELATIVE_PATH REL "${CMAKE_CURRENT_SOURCE_DIR}/etmain" ${FILE})
		list(APPEND ETMAIN_FILE_LIST_REL ${REL})
	endforeach()
	list(SORT ETMAIN_FILE_LIST_REL)

	# Vanguard: collect the client modules (cgame + ui) that were built for
	# OTHER platforms, so the resulting .pk3 carries every architecture a
	# client may run. This Linux build contributes its own cgame/ui via
	# $<TARGET_FILE_NAME:...> in the tar command below; everything else comes
	# from VANGUARD_EXTRA_MOD_DIRS.
	#
	# VANGUARD_EXTRA_MOD_DIRS is a ;-list of directories that hold already
	# built modules. Default = the two MinGW cross build dirs, which is what
	# scripts/bootstrap.sh and docs/RELEASE_PROCESS.md produce locally.
	# CI (.github/workflows/build-all.yml) overrides it with one directory per
	# downloaded artifact (linux i386/aarch64/armv7, windows x64/x86, macos).
	#
	# Only cgame + ui are picked up, matched by the exact name patterns the
	# engine asks for (Sys_GetDLLName in src/qcommon/qcommon.h):
	#   <m>.mp.<arch>.so    Linux     (cgame.mp.aarch64.so, ...)
	#   <m>_mp_<arch>.dll   Windows   (cgame_mp_x64.dll, ...)
	#   <m>_mac             macOS     (one universal Mach-O, no extension)
	# Server modules are deliberately NOT packed — the "pk3 carries ONLY the
	# client modules" comment below explains why.
	#
	# The glob runs at configure time: configure AFTER the other platforms
	# were built / downloaded, otherwise the pk3 silently lacks them. The CI
	# packaging job double-checks the finished pk3 with
	# scripts/ci/verify-release-layout.sh, so a release cannot go out with a
	# missing architecture.
	# Re-add this block when re-syncing ETLBuildMod.cmake from upstream.
	set(VANGUARD_EXTRA_MOD_DIRS
		"${CMAKE_CURRENT_SOURCE_DIR}/build-windows/${MODNAME};${CMAKE_CURRENT_SOURCE_DIR}/build-windows-32/${MODNAME}"
		CACHE STRING "Directories with prebuilt cgame/ui modules of other platforms to bundle into the mod pk3")
	# Names of this build's own client modules. Same expression as the
	# OUTPUT_NAME properties above plus the module suffix (".so" on Linux).
	# A prebuilt file with the same name is skipped: the native build wins,
	# so pointing VANGUARD_EXTRA_MOD_DIRS at a stale copy of the native
	# platform can never overwrite the freshly built module.
	set(_vg_native_names
		"cgame${LIB_SUFFIX}${ARCH}${CMAKE_SHARED_MODULE_SUFFIX}"
		"ui${LIB_SUFFIX}${ARCH}${CMAKE_SHARED_MODULE_SUFFIX}")
	set(VANGUARD_EXTRA_MOD_FILES "")
	set(VANGUARD_EXTRA_MOD_NAMES "")
	foreach(_vg_dir ${VANGUARD_EXTRA_MOD_DIRS})
		if(NOT EXISTS "${_vg_dir}")
			# Missing dir = that platform was not built here. Not an error
			# for local builds (e.g. Linux-only dev pk3); CI enforces the
			# full set on the finished pk3 instead.
			continue()
		endif()
		file(GLOB _vg_libs CONFIGURE_DEPENDS
			"${_vg_dir}/cgame.mp.*.so" "${_vg_dir}/ui.mp.*.so"
			"${_vg_dir}/cgame_mp_*.dll" "${_vg_dir}/ui_mp_*.dll"
			"${_vg_dir}/cgame_mac" "${_vg_dir}/ui_mac")
		foreach(_vg_lib ${_vg_libs})
			get_filename_component(_vg_name "${_vg_lib}" NAME)
			if(_vg_name IN_LIST _vg_native_names)
				message(STATUS "Vanguard: skipping prebuilt ${_vg_lib} (this build produces ${_vg_name} itself)")
				continue()
			endif()
			if(_vg_name IN_LIST VANGUARD_EXTRA_MOD_NAMES)
				# Two dirs offering the same file name = ambiguous which one
				# would end up in the pk3. Refuse rather than guess.
				message(FATAL_ERROR "Vanguard: ${_vg_name} found in more than one of VANGUARD_EXTRA_MOD_DIRS (${VANGUARD_EXTRA_MOD_DIRS})")
			endif()
			list(APPEND VANGUARD_EXTRA_MOD_FILES "${_vg_lib}")
			list(APPEND VANGUARD_EXTRA_MOD_NAMES "${_vg_name}")
		endforeach()
	endforeach()
	if(VANGUARD_EXTRA_MOD_FILES)
		message(STATUS "Vanguard: bundling ${VANGUARD_EXTRA_MOD_NAMES} into mod pk3")
	else()
		message(STATUS "Vanguard: no prebuilt modules of other platforms found, mod pk3 will only carry ${_vg_native_names}")
	endif()

	# Vanguard: the pk3 carries ONLY the client modules (cgame, ui), like
	# upstream. Up to v0.7.x qagame/tvgame were packed as well, on the theory
	# that listen servers could run from the pk3 alone. The engine never does
	# that: only cgame and ui are created with extract=qtrue
	# (src/client/cl_cgame.c VM_Create("cgame", qtrue, ...),
	# src/client/cl_ui.c VM_Create("ui", qtrue, ...)), while
	# src/server/sv_game.c creates qagame/tvgame with extract=qfalse, so
	# Sys_LoadGameDll (src/sys/sys_main.c) never runs FS_CL_ExtractFromPakFile
	# for them and only loads loose files from fs_homepath/fs_basepath.
	# Packing them for 7 platforms would only grow the client download by
	# ~15 MB for nothing. Server modules ship loose in the server ZIP
	# instead (.github/workflows/build-all.yml, package job).

	# Record the full file list so removals can be detected without reacting to edits.
	set(ETMAIN_FILE_LIST_CONTENT "")
	foreach(REL ${ETMAIN_FILE_LIST_REL})
		string(APPEND ETMAIN_FILE_LIST_CONTENT "${REL}\n")
	endforeach()
	set(ETMAIN_FILE_LIST_FILE "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/etl_etmain_file_list.txt")
	file(GENERATE OUTPUT "${ETMAIN_FILE_LIST_FILE}" CONTENT "${ETMAIN_FILE_LIST_CONTENT}")

	# Remove old legacy mod pk3 files from the build directory (useful for the development)
	file(GLOB OLD_LEGACY_PK3_FILES "${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/${MODNAME}_*.pk3")
	list(REMOVE_ITEM OLD_LEGACY_PK3_FILES "${VANGUARD_PK3_FILE}")
	add_custom_target(remove_old_pk3_files
		COMMAND ${CMAKE_COMMAND} -E remove -f "${OLD_LEGACY_PK3_FILES}"
		COMMAND_EXPAND_LISTS
	)

	# CMake's copy_directory won't remove stale files, so clear staged etmain only when it changes.
	set(ETMAIN_PREV_LIST_FILE "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/etl_etmain_prev_list.txt")
	set(ETMAIN_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}")
	set(ETMAIN_CURRENT_LIST_FILE "${ETMAIN_FILE_LIST_FILE}")
	set(ETMAIN_CLEAR_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/etl_clear_etmain.cmake")
	configure_file(
		"${CMAKE_CURRENT_SOURCE_DIR}/cmake/ETLBuildModFileDeletionDetector.cmake.in"
		"${ETMAIN_CLEAR_SCRIPT}"
		@ONLY
	)

	# Only refresh staged etmain when etmain files (or their list) change.
	set(ETMAIN_STAGE_STAMP "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/etl_etmain_stage.stamp")
	add_custom_command(
		OUTPUT "${ETMAIN_STAGE_STAMP}"
		COMMAND ${CMAKE_COMMAND} -P "${ETMAIN_CLEAR_SCRIPT}"
		COMMAND ${CMAKE_COMMAND} -E touch "${ETMAIN_STAGE_STAMP}"
		DEPENDS "${ETMAIN_FILE_LIST_FILE}"
		VERBATIM
	)

	# Vanguard: stage the prebuilt modules of other platforms into the working
	# dir before tar (tar takes names relative to WORKING_DIRECTORY).
	# Held as an injected list of COMMAND clauses so the custom_command stays
	# linear and re-syncable. Empty when nothing was found at configure time.
	set(VANGUARD_EXTRA_MOD_STAGE_CMD "")
	if(VANGUARD_EXTRA_MOD_FILES)
		list(APPEND VANGUARD_EXTRA_MOD_STAGE_CMD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
				${VANGUARD_EXTRA_MOD_FILES}
				"${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/"
		)
	endif()

	# Vanguard i18n: the pk3 is rebuilt when a translation changes.
	file(GLOB VANGUARD_LOCALE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/locale/*.po")

	add_custom_command(
		OUTPUT ${VANGUARD_PK3_FILE}
		COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/etmain ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}
		# Vanguard: copy_directory above also stages the WET paydata a dev may
		# keep in etmain/ (same files the ETMAIN_FILES filter keeps out of the
		# pk3). The staged dir doubles as the server's fs_game dir, so drop them
		# again: otherwise 200+ MB of paks are duplicated and loaded twice.
		COMMAND ${CMAKE_COMMAND} -E remove -f ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/pak0.pk3 ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/pak1.pk3 ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/pak2.pk3 ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/mp_bin.pk3
		# Vanguard i18n: append VanguardMod's own translations
		# (assets/locale/<lang>.po) to the staged ETLegacy catalogue
		# locale/mod/<lang>.po - the one file cgame/ui read per language.
		# See cmake/VanguardLocale.cmake and docs/I18N.md.
		COMMAND ${CMAKE_COMMAND} -DVG_SRC=${CMAKE_CURRENT_SOURCE_DIR} -DVG_STAGE=${CMAKE_CURRENT_BINARY_DIR}/${MODNAME} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/VanguardLocale.cmake
		# Version header is generated in the build tree and staged into ui/ for menu includes.
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_BINARY_DIR}/etmain/ui/version_generated.h ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/ui/version_generated.h
		# Vanguard: stage misc/description.txt to the mod root so FS_GetModList
		# (qcommon/files.c:3413) can read it via FS_SV_FOpenFileRead and surface
		# it in the engine's mod-selection menu (UI feeder, ui/ui_main.c:8077).
		# That code reads a loose file off disk and never opens pk3s, so the
		# brand string has to live next to the .pk3, not inside it. v0.5.2.3.
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/misc/description.txt ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/description.txt
		# Vanguard: stage other platforms' client modules (no-op if
		# VANGUARD_EXTRA_MOD_FILES is empty).
		${VANGUARD_EXTRA_MOD_STAGE_CMD}
		# Vanguard: tar list extended with the other platforms' cgame/ui
		# basenames (no qagame/tvgame, see above).
		COMMAND ${CMAKE_COMMAND} -E tar c ${VANGUARD_PK3_FILE} --format=zip $<TARGET_FILE_NAME:cgame> $<TARGET_FILE_NAME:ui> ${VANGUARD_EXTRA_MOD_NAMES} ${ETMAIN_FILES_SHALLOW_REL} ui/version_generated.h
		DEPENDS cgame ui ${VANGUARD_EXTRA_MOD_FILES} ${ETMAIN_FILES} ${VANGUARD_LOCALE_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/VanguardLocale.cmake ${CMAKE_CURRENT_BINARY_DIR}/etmain/ui/version_generated.h ${CMAKE_CURRENT_SOURCE_DIR}/misc/description.txt remove_old_pk3_files "${ETMAIN_STAGE_STAMP}"
		WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${MODNAME}/
		VERBATIM
	)

	add_custom_target(mod_pk3 ALL DEPENDS ${VANGUARD_PK3_FILE})

	install(FILES ${VANGUARD_PK3_FILE}
		DESTINATION "${INSTALL_DEFAULT_MODDIR}/${MODNAME}"
	)
endif()
