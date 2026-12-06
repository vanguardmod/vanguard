# VanguardPk3Name.cmake - file name of the mod pk3 (v0.15.1 and later).
#
# vg_pk3_token(<out-var> <version>)
#   "v0.15.1" -> "v000.015.001", "v0.16.0-rc1" -> "v000.016.000-rc1",
#   "v0.15.0_dirty" -> "v000.015.000_dirty". Every number of the leading
#   "v<n>.<n>..." part is zero-padded to three digits, the rest is kept.
#   Anything else (e.g. the non-git fallback "2.83-dirty") is returned
#   unchanged.
#
# WHY: ETLegacy loads the pk3s of a mod folder in byte order of their
# names (src/qcommon/files.c, FS_AddGameDirectory -> paksort/FS_PathCmp)
# and the one loaded last is searched first. Players keep every pk3 they
# ever auto-downloaded, so outside sv_pure (main menu, sv_pure 0 servers)
# the pk3 whose NAME sorts last provides cgame/ui/menus. With plain
# numbers "vanguard_v0.8.0.pk3" sorts after "vanguard_v0.15.0.pk3" and an
# old download shadowed every newer release ("v0.8.0" in the main menu).
# Padded numbers make name order = version order, and every padded name
# sorts after every old unpadded one ("vanguard_v00..." > "vanguard_v0.":
# '0' > '.'). The in-game version string is not affected.
#
# scripts/ci/pk3-name.sh is the shell twin used by CI and the release
# tooling; tests/pk3name/run_tests.sh checks that both give the same
# names (run this file with -DVG_PK3_TEST_VERSION=<v> to print a token).

function(vg_pk3_token out version)
	if(NOT version MATCHES "^v([0-9]+(\\.[0-9]+)*)(.*)$")
		set(${out} "${version}" PARENT_SCOPE)
		return()
	endif()
	set(_suffix "${CMAKE_MATCH_3}")
	string(REPLACE "." ";" _parts "${CMAKE_MATCH_1}")
	set(_token "")
	foreach(_p IN LISTS _parts)
		# Normalise first ("010" -> "10"), then pad to three digits.
		math(EXPR _n "${_p} + 0")
		if(_n GREATER 999)
			# A fourth digit would break the byte order the padding exists
			# for; fail the configure instead of shipping a mis-sorting pk3.
			message(FATAL_ERROR "VanguardPk3Name: version number ${_n} in '${version}' has more than 3 digits")
		endif()
		string(LENGTH "${_n}" _len)
		while(_len LESS 3)
			set(_n "0${_n}")
			string(LENGTH "${_n}" _len)
		endwhile()
		if(_token STREQUAL "")
			set(_token "${_n}")
		else()
			string(APPEND _token ".${_n}")
		endif()
	endforeach()
	set(${out} "v${_token}${_suffix}" PARENT_SCOPE)
endfunction()

# Script mode for the unit test: cmake -DVG_PK3_TEST_VERSION=v0.15.1 -P <this file>
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED VG_PK3_TEST_VERSION)
	vg_pk3_token(_t "${VG_PK3_TEST_VERSION}")
	message("${_t}")
endif()
