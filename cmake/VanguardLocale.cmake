# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 wahke
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# VanguardLocale.cmake — script mode (cmake -P), run by the mod pk3
# step in ETLBuildMod.cmake after etmain/ is staged.
#
# WHY: cgame and ui read exactly one mod catalogue per language,
# locale/mod/<lang>.po (src/qcommon/i18n.c, I18N_RefreshLanguage). The
# vanguard pk3 shadows etmain's copy of that path, so shipping our own
# file under the same name would throw away every ETLegacy translation.
# Instead the staged file becomes ETLegacy's catalogue followed by
# VanguardMod's entries (assets/locale/<lang>.po, docs/I18N.md). The
# loader takes the later entry when a msgid appears twice, so a
# VanguardMod translation wins over an upstream one for the same text.
#
# Inputs: VG_SRC (source root), VG_STAGE (staged mod dir = pk3 root).

if(NOT VG_SRC OR NOT VG_STAGE)
	message(FATAL_ERROR "VanguardLocale.cmake: VG_SRC and VG_STAGE are required")
endif()

file(GLOB _vg_langs "${VG_SRC}/assets/locale/*.po")
foreach(_vg_po ${_vg_langs})
	get_filename_component(_vg_lang "${_vg_po}" NAME)
	file(READ "${_vg_po}" _vg_ours)

	# Drop our header entry (msgid "" + its msgstr block, up to the
	# first blank line): the upstream file already starts with one,
	# and a second header is noise for every .po tool.
	string(FIND "${_vg_ours}" "\n\n" _vg_cut)
	if(_vg_cut GREATER -1)
		math(EXPR _vg_cut "${_vg_cut} + 2")
		string(SUBSTRING "${_vg_ours}" ${_vg_cut} -1 _vg_ours)
	endif()

	set(_vg_upstream "")
	if(EXISTS "${VG_SRC}/etmain/locale/mod/${_vg_lang}")
		# Always from the SOURCE tree, never the staged copy: running
		# the step twice must not append our entries twice.
		file(READ "${VG_SRC}/etmain/locale/mod/${_vg_lang}" _vg_upstream)
	endif()

	file(MAKE_DIRECTORY "${VG_STAGE}/locale/mod")
	file(WRITE "${VG_STAGE}/locale/mod/${_vg_lang}"
		"${_vg_upstream}\n\n# ---- VanguardMod (assets/locale/${_vg_lang}) ----\n\n${_vg_ours}")
endforeach()
