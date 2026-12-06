#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# fastdl.sh — keep the FastDL web space in sync (over SFTP or plain SSH).
#
# Usage:
#   scripts/ci/fastdl.sh mod  <pk3-dir> <keep-tag>...
#       Upload every vanguard_<tag>.pk3 / zzz_vanguard_modules_<tag>.pk3
#       (<tag> zero-padded since v0.15.1: vanguard_v000.015.001.pk3) in
#       <pk3-dir> to <FASTDL_PATH>/vanguard/, then delete the mod pk3s
#       there whose tag is not in <keep-tag>... (the newest N published
#       releases plus the uploaded tag, computed by .github/workflows/fastdl.yml).
#   scripts/ci/fastdl.sh maps
#       Rewrite <FASTDL_PATH>/etmain/maps.txt (sha256sum format) from the
#       map pk3s in <FASTDL_PATH>/etmain/.
#
# Environment (GitHub Actions secrets, see docs/FASTDL.md):
#   FASTDL_HOST, FASTDL_PORT (default 22), FASTDL_USER, FASTDL_SSH_KEY
#   (private key, OpenSSH format), FASTDL_PATH (web space root, absolute or
#   relative to the login directory), FASTDL_KNOWN_HOSTS (known_hosts
#   line(s) of the server; host key pinning, there is no trust-on-first-use).
#   FASTDL_TRANSPORT  auto (default) | sftp | shell, see "Transports" below
#                     (repository variable, not a secret)
#   DRY_RUN=1   connect and list (read-only), print the changes, change nothing
#   REHASH=1    maps: ignore the checksum cache and hash every map again
#
# Exit codes: 0 = done or skipped (secrets missing: a notice, not a failure,
# so forks and fresh clones stay green); 1 = error.
#
# Transports:
#   sftp   OpenSSH sftp in batch mode. Needs no shell on the server, so it
#          also works for SFTP-only accounts.
#   shell  plain `ssh host 'command'` with nothing but bash builtins and
#          cat, ls, mkdir, mv, rm on the server. WHY it exists: Plesk's
#          "/bin/bash (chrooted)" users get a minimal chroot whose copy of
#          sftp-server can be stale (built against an older OpenSSL than
#          the host has: "OpenSSL version mismatch"); the SFTP subsystem
#          then dies right after login, and modern scp (which speaks the
#          SFTP protocol) fails the same way. The chroot still has bash and
#          coreutils' basics, which is all this transport uses (no find,
#          stat, sha256sum, sed, awk, cut or wc on the server: hashing and
#          parsing happen on the runner).
#   auto   try an sftp "pwd" first; if that fails but a plain ssh command
#          works, use shell and say so with a ::notice::. A connection
#          failure (host key, user, key) fails in both probes and stops.
#
# WHY no rsync and no marketplace action:
#   * rsync needs an rsync binary on the server, which a Plesk chroot or an
#     SFTP-only account does not have;
#   * no third-party action handles our key or host; the runner's own
#     OpenSSH client is the only thing that sees the secrets.
#
# WHY these safety rules:
#   * only files matching our own naming patterns are ever deleted
#     (vanguard_v*.pk3, zzz_vanguard_modules_v*.pk3 and our temp files), so
#     a wrong FASTDL_PATH can at worst fail, never wipe someone's site;
#   * uploads go to a temp name and are renamed into place (sftp: the
#     atomic posix-rename extension; shell: `mv -f` inside one folder,
#     which is rename(2) and atomic), so a client never downloads a
#     half-uploaded pk3 and a game server never reads half a manifest;
#   * the shell transport builds remote command lines, so every remote
#     path is checked against a plain character set and single-quoted
#     (rq); names read from the server are only used after they passed our
#     name patterns. Nothing unchecked is ever pasted into a command;
#   * old mod versions are kept for N releases: a game server that has not
#     been updated yet still points its clients at its (older) pk3.

set -euo pipefail

# vg_pk3_tag: pk3 names carry the zero-padded version since v0.15.1
# (vanguard_v000.015.001.pk3, see pk3-name.sh for why). The keep list
# holds release TAGS (v0.15.1), so every name is mapped back to its tag
# before the keep check - otherwise the new pk3 would be pruned as "not
# among the kept releases" right after its upload.
# shellcheck source=scripts/ci/pk3-name.sh
. "$(dirname "${BASH_SOURCE[0]}")/pk3-name.sh"

log()  { printf 'fastdl: %s\n' "$*"; }
warn() { printf '::warning::fastdl: %s\n' "$*"; }
die()  { printf '::error::fastdl: %s\n' "$*" >&2; exit 1; }

# Name rules, shared with the egg's start script (vanguardmod/pterodactyl,
# egg/vanguard-start.sh) so the manifest never lists a name the game
# servers would refuse: plain characters, lowercase .pk3, no leading dot.
MAP_RE='^[A-Za-z0-9_+-][A-Za-z0-9_.+-]{0,63}[.]pk3$'
# Mod pk3s: our release naming (scripts/ci/backfill-macos.sh).
MOD_RE='^(vanguard_|zzz_vanguard_modules_)(v[0-9A-Za-z.+-]+)[.]pk3$'
TAG_RE='^v[0-9A-Za-z.+-]+$'
# Temp leftovers of an interrupted upload of ours. Plain characters only:
# a leftover with any other name is left alone instead of being put on a
# remote command line (shell transport).
TMP_RE='^[.](vanguard_|zzz_vanguard_modules_)[A-Za-z0-9._+-]*[.]pk3[.]tmp$'
# Every remote path the script touches must match this: FASTDL_PATH's own
# rule plus "+" (allowed in map and tag names). No quote, space, "$", ";"
# or backslash can reach a remote command line.
RPATH_RE='^[A-Za-z0-9._/~+-]+$'

# is_stock_or_mod NAME: true for names that are not custom maps.
is_stock_or_mod() {
	case "$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')" in
		pak[0-9]*.pk3|mp_bin*.pk3|vanguard*|zzz_vanguard*) return 0 ;;
	esac
	return 1
}

# --- secrets + ssh setup ---------------------------------------------------
check_secrets() {
	local missing=() v
	for v in FASTDL_HOST FASTDL_USER FASTDL_SSH_KEY FASTDL_PATH FASTDL_KNOWN_HOSTS; do
		[ -n "${!v:-}" ] || missing+=("$v")
	done
	if [ "${#missing[@]}" -gt 0 ]; then
		# ::notice:: and exit 0: the workflow must not fail on forks or
		# before the owner has created the secrets.
		printf '::notice::fastdl: skipped, secrets not set: %s (see docs/FASTDL.md)\n' "${missing[*]}"
		exit 0
	fi
	FASTDL_PORT="${FASTDL_PORT:-22}"
	[[ "${FASTDL_PORT}" =~ ^[0-9]{1,5}$ ]] || die "FASTDL_PORT must be a number"
	# Everything below ends up in an sftp batch file between double quotes,
	# in a remote shell command between single quotes, or on the ssh
	# command line: allow plain characters only, so neither a typo nor a
	# crafted secret can inject a command.
	[[ "${FASTDL_PATH}" =~ ^[A-Za-z0-9._/~-]+$ ]] || die "FASTDL_PATH may only contain letters, digits and . _ / ~ -"
	[[ "${FASTDL_HOST}" =~ ^[A-Za-z0-9.:-]+$ ]] || die "FASTDL_HOST is not a plain host name or IP address"
	[[ "${FASTDL_USER}" =~ ^[A-Za-z0-9._-]+$ ]] || die "FASTDL_USER may only contain letters, digits and . _ -"
	REMOTE="${FASTDL_PATH%/}"
	# "/" alone would mean the server's root: never a web space.
	[ -n "${REMOTE}" ] || die "FASTDL_PATH must not be /"
	# "~/x" means x in the login folder. Neither transport expands "~"
	# reliably (sftp batch lines and single-quoted shell words keep it
	# literal), but both start in the login folder, so the relative path
	# "x" means the same folder in both. The literal "~/" sits in a
	# variable so it is stripped, never expanded on the runner.
	# shellcheck disable=SC2088
	local tilde='~/'
	if [ "${REMOTE}" = "~" ]; then
		REMOTE=.
	elif [ "${REMOTE#"${tilde}"}" != "${REMOTE}" ]; then
		REMOTE="${REMOTE#"${tilde}"}"
		[ -n "${REMOTE}" ] || REMOTE=.
	fi
	# Checked before connecting, so a typo in the repository variable fails
	# fast instead of after a probe.
	FASTDL_TRANSPORT="${FASTDL_TRANSPORT:-auto}"
	case "${FASTDL_TRANSPORT}" in
		auto|sftp|shell) ;;
		*) die "FASTDL_TRANSPORT must be auto, sftp or shell (got '${FASTDL_TRANSPORT}')" ;;
	esac
}

setup_ssh() {
	WORK="$(mktemp -d "${RUNNER_TEMP:-/tmp}/fastdl.XXXXXX")"
	trap 'rm -rf -- "${WORK:?}"' EXIT
	local key="${WORK}/id" kh="${WORK}/known_hosts"
	# umask 077: the key file must not be readable by others, or ssh refuses it.
	(
		umask 077
		# Secrets pasted from Windows may carry CRs; ssh rejects such keys.
		printf '%s\n' "${FASTDL_SSH_KEY}" | tr -d '\r' > "${key}"
		printf '%s\n' "${FASTDL_KNOWN_HOSTS}" | tr -d '\r' > "${kh}"
	)
	# BatchMode: never prompt (a passphrase-protected key fails instead of
	# hanging). StrictHostKeyChecking=yes + our own known_hosts file only:
	# a server whose host key is not pinned in FASTDL_KNOWN_HOSTS is refused.
	# No -q: it would also hide ssh's diagnostics such as "Host key
	# verification failed", the most useful line when the setup is wrong.
	# Shared by both transports, so sftp and shell pin and authenticate
	# exactly the same way.
	local opts=(-o BatchMode=yes
		-o StrictHostKeyChecking=yes
		-o UserKnownHostsFile="${kh}"
		-o GlobalKnownHostsFile=/dev/null
		-o IdentitiesOnly=yes
		-o IdentityFile="${key}"
		-o ConnectTimeout=20
		-o ServerAliveInterval=15
		-o ServerAliveCountMax=4)
	# sftp takes the port as -P, ssh as -p.
	SFTP=(sftp -P "${FASTDL_PORT}" "${opts[@]}")
	# -T: no terminal. A pty would turn the binary pk3 stream into text
	# (CR/LF translation) and mix in a login banner.
	SSH=(ssh -p "${FASTDL_PORT}" -T "${opts[@]}")
	# Kept apart from the options: sftp wants every option (also -b)
	# before the destination.
	DEST="${FASTDL_USER}@${FASTDL_HOST}"
}

# --- transport: sftp -------------------------------------------------------
# sftp_batch FILE: run an sftp batch (abort on the first failing command
# unless it starts with "-"). Output without sftp's echoed "sftp>" lines.
sftp_batch() {
	local rc=0
	# Output to a file first: in a pipe, grep's exit status would hide a
	# failed connection.
	"${SFTP[@]}" -b "$1" "${DEST}" > "${WORK}/sftp.out" 2>&1 || rc=$?
	grep -v '^sftp>' "${WORK}/sftp.out" || true
	return "${rc}"
}

# --- transport: shell ------------------------------------------------------
# rq PATH: PATH as ONE word for the remote shell, in single quotes. Refuses
# (return 1, prints nothing) a path outside RPATH_RE; since that set has
# no "'", wrapping in single quotes cannot be broken out of. (A leading
# "~/" never gets here: check_secrets turns it into a relative path.)
# Callers use `q="$(rq "$p")" || die ...`: a die inside $(...) would only
# end the subshell.
rq() {
	[[ "$1" =~ ${RPATH_RE} ]] || return 1
	printf "'%s'" "$1"
}

# ssh_cmd CMD: run CMD in the remote shell. Our stdin goes to CMD (callers
# give /dev/null or the file to upload), CMD's stdout to our stdout.
# Returns CMD's exit status. ssh's own failure (exit 255: connection, host
# key, authentication) prints ssh's message and ends the script, so callers
# must not run this inside $(...); they redirect to a file instead.
ssh_cmd() {
	local rc=0
	"${SSH[@]}" "${DEST}" "$1" 2> "${WORK}/ssh.err" || rc=$?
	if [ "${rc}" -eq 255 ]; then
		cat "${WORK}/ssh.err" >&2
		die "SSH connection failed (host, port, user, key or FASTDL_KNOWN_HOSTS wrong?)"
	fi
	# A failing remote command: show what it said (e.g. "Permission
	# denied", "No space left on device"); the caller decides what it means.
	[ "${rc}" -eq 0 ] || cat "${WORK}/ssh.err" >&2
	return "${rc}"
}

# --- transport selection ---------------------------------------------------
# probe_sftp: true if an sftp session opens and answers "pwd".
probe_sftp() {
	printf 'pwd\n' > "${WORK}/probe.batch"
	sftp_batch "${WORK}/probe.batch" > "${WORK}/probe-sftp.out" 2>&1
}

# probe_shell: true if a plain remote command runs and prints exactly what
# it should. The exact match matters: a login script that prints a banner
# on stdout would corrupt every file `cat` downloads, so such a server is
# refused here rather than producing broken checksums later.
probe_shell() {
	local rc=0
	"${SSH[@]}" "${DEST}" 'echo fastdl-shell-ok' \
		< /dev/null > "${WORK}/probe-shell.out" 2> "${WORK}/probe-shell.err" || rc=$?
	[ "${rc}" -eq 0 ] && [ "$(cat "${WORK}/probe-shell.out")" = fastdl-shell-ok ]
}

# choose_transport: set TRANSPORT to sftp or shell (FASTDL_TRANSPORT).
choose_transport() {
	case "${FASTDL_TRANSPORT}" in
		sftp)
			# No probe: the first listing shows sftp's own error.
			TRANSPORT=sftp ;;
		shell)
			if ! probe_shell; then
				cat "${WORK}/probe-shell.err" "${WORK}/probe-shell.out" >&2
				die "remote command over SSH failed or printed unexpected output (FASTDL_TRANSPORT=shell needs a shell login; see docs/FASTDL.md)"
			fi
			TRANSPORT=shell ;;
		auto)
			if probe_sftp; then
				TRANSPORT=sftp
			elif probe_shell; then
				# Notice, not warning: on a Plesk chroot with a stale
				# sftp-server this is the normal, working path. The repo
				# variable FASTDL_TRANSPORT=shell skips the probe.
				printf '::notice::fastdl: SFTP subsystem not usable on the server (%s); using the shell transport (plain ssh commands). Set the repository variable FASTDL_TRANSPORT=shell to skip this probe.\n' \
					"$(grep -v '^[[:space:]]*$' "${WORK}/probe-sftp.out" | tail -n 1)"
				TRANSPORT=shell
			else
				# Both failed: a connection problem, not a transport one.
				# sftp's output carries ssh's diagnostics (e.g. "Host key
				# verification failed"); it never contains the key.
				cat "${WORK}/probe-sftp.out" >&2
				die "SSH/SFTP connection failed (host, port, user, key or FASTDL_KNOWN_HOSTS wrong?)"
			fi ;;
	esac
	log "transport: ${TRANSPORT}"
}

# --- remote operations (both transports) -----------------------------------
# remote_ls DIR: "size mon-day-time name" per regular file in DIR (empty if
# DIR does not exist). Parsed from "ls -ln": perms links uid gid size mon
# day time name. Names with spaces are skipped by the callers' name checks.
remote_ls() {
	local raw="${WORK}/ls.raw" q
	if [ "${TRANSPORT}" = sftp ]; then
		printf -- '-ls -lna "%s"\n' "$1" > "${WORK}/ls.batch"
		# On failure show sftp's own message (it names the cause, e.g.
		# "Host key verification failed"; it never contains the key).
		sftp_batch "${WORK}/ls.batch" > "${raw}" || { cat "${raw}" >&2
			die "SFTP connection failed (host, port, user, key or FASTDL_KNOWN_HOSTS wrong? With FASTDL_TRANSPORT=sftp a broken SFTP subsystem also ends here; try auto or shell)"; }
	else
		q="$(rq "$1")" || die "unsafe remote path: $1"
		# A missing folder is an empty listing (like sftp's "-ls"), any
		# other ls failure is an error: an empty listing by mistake would
		# empty maps.txt. Trailing "/": list the folder even if it is a
		# symlink (Plesk docroots can be). LC_ALL=C: English month names,
		# the same columns sftp prints, so the maps cache stays valid
		# when the transport changes.
		ssh_cmd "if [ -d ${q} ]; then LC_ALL=C ls -lna -- ${q}/; fi" < /dev/null > "${raw}" \
			|| die "listing $1 failed"
	fi
	# The name is everything after the 8th field (so "Bad Name.pk3" stays
	# whole and is refused by the name checks, instead of turning into
	# "Name.pk3"); a directory prefix, if the server sends one, is cut off.
	awk 'NF >= 9 && substr($1, 1, 1) == "-" {
		n = $0
		for (i = 0; i < 8; i++) sub(/^[ \t]*[^ \t]+[ \t]+/, "", n)
		sub(".*/", "", n)
		print $5, $6 "-" $7 "-" $8, n }' "${raw}"
}

# fetch LIST: download files. LIST has one "optional<TAB>remote<TAB>local"
# line per file; optional=1 means a missing remote file is fine (then the
# local file does not exist afterwards), optional=0 means it is an error.
fetch() {
	local opt rpath lpath q rc
	[ -s "$1" ] || return 0
	if [ "${TRANSPORT}" = sftp ]; then
		# One session for all files; "-get" ignores a missing file.
		while IFS=$'\t' read -r opt rpath lpath; do
			if [ "${opt}" = 1 ]; then printf -- '-'; fi
			printf 'get "%s" "%s"\n' "${rpath}" "${lpath}"
		done < "$1" > "${WORK}/fetch.batch"
		sftp_batch "${WORK}/fetch.batch" > /dev/null || die "SFTP download failed"
		return 0
	fi
	while IFS=$'\t' read -r opt rpath lpath; do
		q="$(rq "${rpath}")" || die "unsafe remote path: ${rpath}"
		rc=0
		# Exit 3 = "not there", told apart from a failing cat. </dev/null
		# for ssh, not for the loop: ssh would otherwise eat the LIST.
		ssh_cmd "[ -f ${q} ] || exit 3; cat -- ${q}" < /dev/null > "${lpath}" || rc=$?
		if [ "${rc}" -eq 3 ] && [ "${opt}" = 1 ]; then
			rm -f -- "${lpath}"
		elif [ "${rc}" -ne 0 ]; then
			die "download of ${rpath} failed"
		fi
	done < "$1"
}

# Change staging. Every run collects its changes first and then applies
# them in this order: mkdir, all uploads (to temp names), all renames into
# place, all deletions. Renames come after every upload, so a failed
# upload leaves the live files untouched. Records are transport-neutral
# (tab-separated); commit_changes turns them into sftp batch lines or
# remote shell commands.
stage_init() {
	: > "${WORK}/st.mkdir"; : > "${WORK}/st.put"; : > "${WORK}/st.rm"
}
# stage_mkdir DIR / stage_rm PATH: an error is ignored (sftp) or cannot
# happen (shell: mkdir -p, rm -f): the folder exists already / the file
# is gone already.
stage_mkdir() { printf '%s\n' "$1" >> "${WORK}/st.mkdir"; }
stage_rm()    { printf '%s\n' "$1" >> "${WORK}/st.rm"; }
# stage_put LOCAL REMOTE_DIR NAME: upload as REMOTE_DIR/.NAME.tmp, then
# rename to REMOTE_DIR/NAME.
stage_put() { printf '%s\t%s\t%s\n' "$1" "$2" "$3" >> "${WORK}/st.put"; }

# commit_changes WHAT: apply (or, with DRY_RUN=1, print) the staged changes.
commit_changes() {
	local local_f dir name p
	if ! [ -s "${WORK}/st.put" ] && ! [ -s "${WORK}/st.rm" ]; then
		log "$1: nothing to change"
		return 0
	fi
	if [ "${DRY_RUN:-0}" = 1 ]; then
		# The same plan for both transports, so the dry-run log reads the
		# same whichever one the server needs.
		log "$1: DRY RUN (${TRANSPORT}), would run:"
		{
			while read -r p; do printf 'mkdir  %s\n' "${p}"; done < "${WORK}/st.mkdir"
			while IFS=$'\t' read -r local_f dir name; do
				printf 'upload %s -> %s/.%s.tmp\n' "${local_f}" "${dir}" "${name}"
			done < "${WORK}/st.put"
			while IFS=$'\t' read -r local_f dir name; do
				printf 'rename %s/.%s.tmp -> %s/%s\n' "${dir}" "${name}" "${dir}" "${name}"
			done < "${WORK}/st.put"
			while read -r p; do printf 'delete %s\n' "${p}"; done < "${WORK}/st.rm"
		} | sed 's/^/    /'
		return 0
	fi
	if [ "${TRANSPORT}" = sftp ]; then commit_sftp "$1"; else commit_shell "$1"; fi
	log "$1: done"
}

commit_sftp() {
	local b="${WORK}/commit.batch" fb="${WORK}/fallback.batch" local_f dir name p
	{
		while read -r p; do printf -- '-mkdir "%s"\n' "${p}"; done < "${WORK}/st.mkdir"
		while IFS=$'\t' read -r local_f dir name; do
			printf 'put "%s" "%s/.%s.tmp"\n' "${local_f}" "${dir}" "${name}"
		done < "${WORK}/st.put"
		while IFS=$'\t' read -r local_f dir name; do
			printf 'rename "%s/.%s.tmp" "%s/%s"\n' "${dir}" "${name}" "${dir}" "${name}"
		done < "${WORK}/st.put"
		while read -r p; do printf -- '-rm "%s"\n' "${p}"; done < "${WORK}/st.rm"
	} > "${b}"
	sftp_batch "${b}" > /dev/null && return 0
	# OpenSSH's sftp renames with the posix-rename extension, which
	# replaces an existing file atomically. A server without it refuses to
	# rename onto an existing file; then delete the old file first (a
	# moment without the file instead of no update at all). The uploads
	# are not repeated: they finished before the first rename was tried.
	warn "$1: rename onto existing files refused (server without posix-rename?); retrying with delete + rename"
	{
		while IFS=$'\t' read -r local_f dir name; do
			printf -- '-rm "%s/%s"\nrename "%s/.%s.tmp" "%s/%s"\n' \
				"${dir}" "${name}" "${dir}" "${name}" "${dir}" "${name}"
		done < "${WORK}/st.put"
		while read -r p; do printf -- '-rm "%s"\n' "${p}"; done < "${WORK}/st.rm"
	} > "${fb}"
	sftp_batch "${fb}" > /dev/null || die "$1: SFTP commands failed (see the log above)"
}

commit_shell() {
	local local_f dir name p q qt qd size rsize cmd=""
	# 1. Folders, in one connection.
	while read -r p; do
		q="$(rq "${p}")" || die "unsafe remote path: ${p}"
		cmd+=" ${q}"
	done < "${WORK}/st.mkdir"
	if [ -n "${cmd}" ]; then
		ssh_cmd "mkdir -p --${cmd}" < /dev/null || die "$1: mkdir failed"
	fi
	# 2. Uploads, one connection per file: the file is the ssh stdin and
	# `cat` writes it to the temp name. `ls -ln` of the result comes back
	# in the same connection; the size check runs here (the server has no
	# wc or stat). umask 022: the web server, another user, must be able
	# to read the file. The loop reads its list on fd 3 because ssh's
	# stdin is the pk3.
	while IFS=$'\t' read -r local_f dir name <&3; do
		qt="$(rq "${dir}/.${name}.tmp")" || die "unsafe remote path: ${dir}/.${name}.tmp"
		ssh_cmd "umask 022 && cat > ${qt} && LC_ALL=C ls -ln -- ${qt}" \
			< "${local_f}" > "${WORK}/put.ls" || die "$1: upload of ${dir}/${name} failed"
		size="$(wc -c < "${local_f}" | tr -d ' ')"
		rsize="$(awk 'NF >= 9 { print $5; exit }' "${WORK}/put.ls")"
		[ "${rsize}" = "${size}" ] \
			|| die "$1: ${dir}/.${name}.tmp has ${rsize:-no} bytes on the server, ${size} expected (upload truncated? disk quota?); nothing renamed"
	done 3< "${WORK}/st.put"
	# 3. Renames and deletions in one connection, renames first; "&&"
	# stops at the first failure. `mv -f` in the same folder is
	# rename(2): it replaces the old file atomically, so unlike sftp there
	# is no delete + rename fallback.
	cmd=""
	while IFS=$'\t' read -r local_f dir name; do
		qt="$(rq "${dir}/.${name}.tmp")" || die "unsafe remote path: ${dir}/.${name}.tmp"
		qd="$(rq "${dir}/${name}")" || die "unsafe remote path: ${dir}/${name}"
		cmd+="${cmd:+ && }mv -f -- ${qt} ${qd}"
	done < "${WORK}/st.put"
	p=""
	while read -r name; do
		q="$(rq "${name}")" || die "unsafe remote path: ${name}"
		p+=" ${q}"
	done < "${WORK}/st.rm"
	[ -z "${p}" ] || cmd+="${cmd:+ && }rm -f --${p}"
	ssh_cmd "${cmd}" < /dev/null || die "$1: remote rename/delete failed (see the log above)"
}

# --- mod -------------------------------------------------------------------
cmd_mod() {
	local dir="$1"; shift
	local keep=" $* " f name size tag rsize
	[ -d "${dir}" ] || die "no such directory: ${dir}"
	compgen -G "${dir}/*.pk3" >/dev/null || die "no pk3 in ${dir}"
	local dst="${REMOTE}/vanguard"
	declare -A remote_size=()
	# Into a file first: a "die" inside a process substitution would only
	# end the subshell, not the script.
	remote_ls "${dst}" > "${WORK}/vanguard.ls"
	while read -r size _ name; do
		remote_size["${name}"]="${size}"
	done < "${WORK}/vanguard.ls"

	local uploads=0
	stage_init
	stage_mkdir "${REMOTE}"; stage_mkdir "${dst}"
	for f in "${dir}"/*.pk3; do
		[ -f "${f}" ] || continue
		name="$(basename "${f}")"
		[[ "${name}" =~ ${MOD_RE} ]] || die "not a VanguardMod release pk3: ${name}"
		keep+="$(vg_pk3_tag "${BASH_REMATCH[2]}") "
		size="$(wc -c < "${f}" | tr -d ' ')"
		rsize="${remote_size[${name}]:-}"
		if [ "${rsize}" = "${size}" ]; then
			log "vanguard/${name}: already on the web space (${size} bytes)"
			continue
		fi
		# Release pk3s are immutable (a backfill adds a NEW pk3 instead of
		# changing the main one), so a size difference means a broken
		# earlier upload: replace it.
		[ -z "${rsize}" ] || warn "vanguard/${name}: ${rsize} bytes on the web space, ${size} in the release; replacing"
		stage_put "${f}" "${dst}" "${name}"
		log "vanguard/${name}: upload (${size} bytes)"
		uploads=$((uploads + 1))
	done
	log "${uploads} pk3(s) to upload"

	# Prune: only our own release pk3s and leftovers of our temp names.
	if [ "$#" -eq 0 ]; then
		warn "no keep list given; old versions are NOT deleted"
	else
		for name in "${!remote_size[@]}"; do
			if [[ "${name}" =~ ${TMP_RE} ]]; then
				stage_rm "${dst}/${name}"
				continue
			fi
			[[ "${name}" =~ ${MOD_RE} ]] || continue
			tag="$(vg_pk3_tag "${BASH_REMATCH[2]}")"
			case "${keep}" in *" ${tag} "*) continue ;; esac
			stage_rm "${dst}/${name}"
			log "vanguard/${name}: delete (not among the kept releases:${keep% })"
		done
	fi
	commit_changes "mod pk3s"
}

# --- maps ------------------------------------------------------------------
# Cache: <FASTDL_PATH>/etmain/.maps-cache, one "sha256 size mon-day-time
# name" line per map, so a run only downloads maps that are new or whose
# size or modification time changed. Without it every hourly run would
# download every map just to hash it. Maps are downloaded over the same
# transport (not over HTTPS): the checksum is then that of the file on the
# web space itself, not of a copy a CDN or proxy may still be caching, and
# no public URL has to be configured.
cmd_maps() {
	local dst="${REMOTE}/etmain" size stamp name sha line
	declare -A cache=()
	local listing="${WORK}/etmain.ls"
	remote_ls "${dst}" > "${listing}"
	if ! [ -s "${listing}" ]; then
		log "etmain/ is empty or missing on the web space; nothing to list"
	fi

	# Old manifest and cache (absent on the first run: optional).
	printf '1\t%s/maps.txt\t%s/maps.old\n1\t%s/.maps-cache\t%s/cache.old\n' \
		"${dst}" "${WORK}" "${dst}" "${WORK}" > "${WORK}/get.list"
	fetch "${WORK}/get.list"
	if [ -f "${WORK}/cache.old" ] && [ "${REHASH:-0}" != 1 ]; then
		while read -r sha size stamp name; do
			[ -n "${name:-}" ] && cache["${name}"]="${sha} ${size} ${stamp}"
		done < "${WORK}/cache.old"
	fi

	# Pass 1: decide which maps need hashing.
	local need="${WORK}/need.list" dl="${WORK}/dl"
	mkdir -p "${dl}"
	: > "${need}"
	while read -r size stamp name; do
		[[ "${name}" == *.pk3 || "${name}" == *.PK3 ]] || continue
		if ! [[ "${name}" =~ ${MAP_RE} ]]; then
			warn "etmain/${name}: name not allowed (letters, digits, _ . + -, lowercase .pk3); not listed in maps.txt"
			continue
		fi
		if is_stock_or_mod "${name}"; then
			warn "etmain/${name}: stock or mod pk3, not a custom map; not listed in maps.txt"
			continue
		fi
		line="${cache[${name}]:-}"
		if [ -n "${line}" ] && [ "${line#* }" = "${size} ${stamp}" ]; then
			continue
		fi
		printf '0\t%s/%s\t%s/%s\n' "${dst}" "${name}" "${dl}" "${name}" >> "${need}"
	done < "${listing}"
	if [ -s "${need}" ]; then
		log "downloading $(wc -l < "${need}" | tr -d ' ') new or changed map(s) to hash them"
		fetch "${need}"
	fi

	# Pass 2: write the new manifest and cache, sorted by name.
	local new="${WORK}/maps.txt" newcache="${WORK}/maps-cache" count=0
	: > "${new}"; : > "${newcache}"
	while read -r size stamp name; do
		[[ "${name}" =~ ${MAP_RE} ]] || continue
		is_stock_or_mod "${name}" && continue
		if [ -f "${dl}/${name}" ]; then
			sha="$(sha256sum "${dl}/${name}" | cut -d' ' -f1)"
			log "etmain/${name}: hashed (${sha})"
		else
			sha="${cache[${name}]%% *}"
		fi
		printf '%s  %s\n' "${sha}" "${name}" >> "${new}"
		printf '%s %s %s %s\n' "${sha}" "${size}" "${stamp}" "${name}" >> "${newcache}"
		count=$((count + 1))
	done < <(LC_ALL=C sort -k3 "${listing}")

	stage_init
	stage_mkdir "${REMOTE}"; stage_mkdir "${dst}"
	if ! cmp -s "${new}" "${WORK}/maps.old" 2>/dev/null; then
		log "maps.txt: ${count} map(s), changed"
		stage_put "${new}" "${dst}" maps.txt
		if [ "${DRY_RUN:-0}" = 1 ]; then sed 's/^/    maps.txt: /' "${new}"; fi
	else
		log "maps.txt: ${count} map(s), unchanged"
	fi
	if ! cmp -s "${newcache}" "${WORK}/cache.old" 2>/dev/null; then
		stage_put "${newcache}" "${dst}" .maps-cache
	fi
	commit_changes "maps manifest"
}

# --- main ------------------------------------------------------------------
[ "$#" -ge 1 ] || die "usage: $0 mod <pk3-dir> <keep-tag>... | maps"
mode="$1"; shift
case "${mode}" in
	mod)
		[ "$#" -ge 1 ] || die "usage: $0 mod <pk3-dir> <keep-tag>..."
		for t in "${@:2}"; do
			[[ "${t}" =~ ${TAG_RE} ]] || die "invalid keep tag: ${t}"
		done
		check_secrets; setup_ssh; choose_transport; cmd_mod "$@" ;;
	maps)
		check_secrets; setup_ssh; choose_transport; cmd_maps ;;
	*) die "unknown mode: ${mode}" ;;
esac
