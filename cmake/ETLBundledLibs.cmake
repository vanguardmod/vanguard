# Modifications for VanguardMod:
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Vanguard-specific addition: fall back to cmake/VanguardBundledLibs.cmake
# (vendored SQLite + Lua) for mod-only builds when libs/ is absent.

#-----------------------------------------------------------------
# Bundled Libs
#-----------------------------------------------------------------

# Check if the libs submodule exists and add the directory
# or error out the build
if(EXISTS "${CMAKE_SOURCE_DIR}/libs/CMakeLists.txt")
	message(STATUS "Using bundled libraries located at ${CMAKE_SOURCE_DIR}/libs")
    include(libs/CMakeLists.txt)
# VANGUARDMOD (v0.15.0): no libs/ submodule in this repo. The mod build
# gets SQLite and Lua from vendor/ instead (the only bundled libraries
# qagame/tvgame need); everything else still requires libs/ and fails
# with a clear message inside VanguardBundledLibs.cmake.
elseif(BUILD_MOD AND NOT BUILD_CLIENT AND NOT BUILD_SERVER)
	include(cmake/VanguardBundledLibs.cmake)
# END VANGUARDMOD
else()
	message(STATUS "======================================================")
	message(STATUS "Bundled libraries were not found on your system!")
	message(STATUS "======================================================")
	message(STATUS "You need the *multilib* package to crosscompile ET:L on a 64bit system.")
	message(STATUS "Alternatively clone etlegacy repository and then run")
	message(STATUS "        'git submodule init && git submodule update'")
	message(STATUS "and enable BUNDLED_* in CMake configuration.")
	message(FATAL_ERROR "Build stopped because of missing libraries.")
endif()
