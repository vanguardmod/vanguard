#-------------------------------------------------------------------------
# Toolchain Cross ARMv7 hard-float Linux
# (depends on the gcc-arm-linux-gnueabihf / g++-arm-linux-gnueabihf packages)
#
# VanguardMod addition (not part of upstream ET: Legacy). Used by
# .github/workflows/{ci,release}.yml to cross-build the 32-bit ARM mod
# modules (cgame/ui/qagame/tvgame .mp.arm.so) for self-compiled ET: Legacy
# engines on 32-bit ARM boards (e.g. Raspberry Pi OS armhf). ET: Legacy
# itself does not publish armv7 engine binaries, so this target is
# "best effort": it is compiled and verified in CI so it keeps building,
# but it has never been play-tested on real hardware.
#
# Why a toolchain file instead of CROSS_COMPILE32: CROSS_COMPILE32 only
# flips -m64 -> -m32 on the host compiler, which works for x86 -> i386
# but not for a different instruction set. cmake/ETLPlatform.cmake even
# refuses "CROSS_COMPILE32 AND ETL_ARM". The upstream notice in
# cmake/ETLCrossCompile32.cmake recommends exactly this approach
# ("just use the CMAKE_TOOLCHAIN_FILE option").
#
# Mirrors cmake/Toolchain-cross-aarch64-linux.cmake (upstream) so the
# two ARM toolchains read the same.
#-------------------------------------------------------------------------

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_VERSION 1)
# "armv7l" is what `uname -m` reports on a Raspberry Pi running a 32-bit
# OS. cmake/ETLCommon.cmake matches "(arm)|(aarch64)" to set ETL_ARM,
# and CMAKE_SIZEOF_VOID_P below makes it ETL_32BITS; cmake/ETLPlatform.cmake
# then maps ETL_ARM + ETL_32BITS to ARCH "arm" (the engine's ARCH_STRING).
set(CMAKE_SYSTEM_PROCESSOR armv7l)
set(CMAKE_SIZEOF_VOID_P 4)

set(COMPILER_PREFIX arm-linux-gnueabihf)
set(CMAKE_C_COMPILER ${COMPILER_PREFIX}-gcc CACHE STRING "Set the cross-compiler tool gcc" FORCE)
set(CMAKE_CXX_COMPILER ${COMPILER_PREFIX}-g++ CACHE STRING "Set the cross-compiler tool g++" FORCE)
set(CMAKE_AR ${COMPILER_PREFIX}-ar CACHE STRING "Set the cross-compiler tool AR" FORCE)
set(CMAKE_RANLIB ${COMPILER_PREFIX}-ranlib CACHE STRING "Set the cross-compiler tool RANLIB" FORCE)
set(CMAKE_STRIP ${COMPILER_PREFIX}-strip CACHE STRING "Set the cross-compiler tool STRIP" FORCE)
set(CMAKE_NM ${COMPILER_PREFIX}-nm CACHE STRING "Set the cross-compiler tool NM" FORCE)
set(CMAKE_OBJCOPY ${COMPILER_PREFIX}-objcopy CACHE STRING "Set the cross-compiler tool OBJCOPY" FORCE)
set(CMAKE_OBJDUMP ${COMPILER_PREFIX}-objdump CACHE STRING "Set the cross-compiler tool OBJDUMP" FORCE)

# Search headers/libraries only in the target sysroot, programs only on
# the host (standard cross-compile setup, same as the aarch64 file).
set(CMAKE_FIND_ROOT_PATH /usr/${COMPILER_PREFIX})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# No extra -march/-mfpu flags on purpose: the Debian/Ubuntu armhf
# compiler defaults (ARMv7-A, VFPv3-D16, Thumb-2, hard-float ABI) are
# the armhf ABI baseline every Raspberry Pi OS 32-bit userland uses.
# Forcing NEON here would break boards without it. Override with
# -DLEGACY_ARM_ARCH=... if a specific CPU is wanted.
if(LEGACY_ARM_ARCH)
	set(CMAKE_C_FLAGS "-march=${LEGACY_ARM_ARCH}" CACHE STRING "c flags")
	set(CMAKE_CXX_FLAGS "-march=${LEGACY_ARM_ARCH}" CACHE STRING "c++ flags")
endif()

set(CMAKE_LIBRARY_ARCHITECTURE arm-linux-gnueabihf)
