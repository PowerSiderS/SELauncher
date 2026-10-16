#!/usr/bin/env bash
# ============================================================================
# publish.sh - the gate between your desk and the live update server.
#
# Nothing reaches a player until you tell this script to publish, and when you
# do, it:
#
#   1. looks at what you uploaded (game files and launcher, separately);
#   2. shows you the exact diff against what is live right now;
#   3. asks you to write the release message, with a launcher section (blue in
#      the launcher) and a game section (green) you can fill in;
#   4. shows the finished message back to you and waits for a typed "yes";
#   5. only then copies the files across, rebuilds the manifest with sha256sum
#      and finally rewrites updates.json - so a client can never see a version
#      advertised before its files are in place.
#
# Commands:
#   ./publish.sh doctor     check paths, tools and state
#   ./publish.sh check      show what would be published (changes nothing)
#   ./publish.sh versions   show the versions currently advertised
#   ./publish.sh template   write release.txt you can edit, then
#                           ./publish.sh publish --release release.txt
#   ./publish.sh publish    the interactive gate
#   ./publish.sh rebuild    rebuild updates.json from state/ (asks first)
#   ./publish.sh discard    throw the staged upload away
#   ./publish.sh import     rebuild the script's state from updates.json
#
# Run it with bash (not sh):  bash publish.sh check
# ============================================================================

set -o pipefail

# ---------------------------------------------------------------------------
# Configuration. Override with environment variables if your layout differs.
# ---------------------------------------------------------------------------
SERVE_ROOT="${SE_SERVE_ROOT:-/var/www/html/PowerSiderS}"
WORK_ROOT="${SE_WORK_ROOT:-/var/www/selauncher-publish}"
PUBLIC_BASE="${SE_PUBLIC_BASE:-http://185.158.151.89/PowerSiderS/}"

# The launcher bundle lives under the served root; its files are addressed with
# this base so they can never collide with a game file of the same name.
LAUNCHER_BASE="launcher/"

GAME_INCOMING="$WORK_ROOT/incoming"
LAUNCHER_INCOMING="$WORK_ROOT/incoming-launcher"
STATE_DIR="$WORK_ROOT/state"
ENTRY_DIR="$STATE_DIR/entries"
VERSION_DIR="$STATE_DIR/versions"
RELEASE_FILE="$WORK_ROOT/release.txt"

LAUNCHER_LIVE="$SERVE_ROOT/launcher"
MANIFEST_DIR="$SERVE_ROOT/manifests"
CATALOGUE="$SERVE_ROOT/updates.json"

# Files that never belong in a manifest. These mirror scripts/publish.ps1, which
# is what the desk-side publisher uses, so both tools agree on the file list.
GAME_IGNORE_FILES=(selauncher.exe prelauncher.exe launcher_config.json engine.log updates.json launcher.bat)
# "launcher/" is the payload directory publish.sh itself publishes into, which
# lives inside the served root. The game manifest must never own it: if it did,
# a launcher release would look like a mismatched game file and the game
# updater would try to "repair" it back to the old bytes.
GAME_IGNORE_PREFIXES=(manifests/ selauncher/ launcher/)
LAUNCHER_IGNORE_FILES=(
	launcher_config.json engine.log updates.json launcher.bat
	update_state.json launcher_update_state.json
	selauncher/launcher_config.json selauncher/updates.json
	selauncher/update_state.json selauncher/launcher_update_state.json
	selauncher/engine.log
)
LAUNCHER_IGNORE_PREFIXES=(selauncher/update/)

# ---------------------------------------------------------------------------
# Presentation
# ---------------------------------------------------------------------------
if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
	BOLD=$'\033[1m'; DIM=$'\033[2m'; RESET=$'\033[0m'
	BLUE=$'\033[38;5;39m'    # launcher
	GREEN=$'\033[38;5;149m'  # game
	RED=$'\033[38;5;203m'
	YELLOW=$'\033[38;5;221m'
	CYAN=$'\033[38;5;45m'
else
	BOLD=""; DIM=""; RESET=""; BLUE=""; GREEN=""; RED=""; YELLOW=""; CYAN=""
fi

info()  { printf '%s[publish]%s %s\n' "$CYAN" "$RESET" "$*"; }
ok()    { printf '%s[publish]%s %s\n' "$GREEN" "$RESET" "$*"; }
warn()  { printf '%s[publish]%s %s\n' "$YELLOW" "$RESET" "$*" >&2; }
die()   { printf '%s[publish] error:%s %s\n' "$RED" "$RESET" "$*" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------
json_escape() {
	local s="$1"
	s="${s//\\/\\\\}"
	s="${s//\"/\\\"}"
	s="${s//$'\t'/\\t}"
	printf '%s' "$s"
}

human_size() {
	awk -v b="$1" 'BEGIN {
		split("B KB MB GB TB", u, " ");
		i = 1;
		while (b >= 1024 && i < 5) { b /= 1024; i++ }
		printf (i == 1 ? "%.0f %s" : "%.1f %s"), b, u[i]
	}'
}

bump_patch() {
	local v="$1" major minor patch
	IFS=. read -r major minor patch <<< "$v"
	major="${major:-1}"; minor="${minor:-0}"; patch="${patch:-0}"
	printf '%s.%s.%s' "$major" "$minor" "$((patch + 1))"
}

ensure_dirs() {
	mkdir -p "$GAME_INCOMING" "$LAUNCHER_INCOMING" "$ENTRY_DIR" "$VERSION_DIR" "$MANIFEST_DIR" || \
		die "could not create the working folders under $WORK_ROOT"
}

# is_ignored <kind> <relative path>  -> 0 when the file must stay out of a manifest
is_ignored() {
	local kind="$1" rel="$2" lower entry
	lower="$(printf '%s' "$rel" | tr '[:upper:]' '[:lower:]')"

	if [ "$kind" = "launcher" ]; then
		for entry in "${LAUNCHER_IGNORE_FILES[@]}"; do
			[ "$lower" = "$entry" ] && return 0
		done
		for entry in "${LAUNCHER_IGNORE_PREFIXES[@]}"; do
			case "$lower" in "$entry"*) return 0 ;; esac
		done
	else
		for entry in "${GAME_IGNORE_FILES[@]}"; do
			[ "$lower" = "$entry" ] && return 0
		done
		for entry in "${GAME_IGNORE_PREFIXES[@]}"; do
			case "$lower" in "$entry"*) return 0 ;; esac
		done
	fi

	# Our own scaffolding, and the usual desktop droppings.
	case "$lower" in
		_delete.txt|.git|.git/*|.ds_store|*/__macosx/*|desktop.ini|thumbs.db) return 0 ;;
	esac
	return 1
}

live_root_for() { [ "$1" = "launcher" ] && printf '%s' "$LAUNCHER_LIVE" || printf '%s' "$SERVE_ROOT"; }
incoming_for()  { [ "$1" = "launcher" ] && printf '%s' "$LAUNCHER_INCOMING" || printf '%s' "$GAME_INCOMING"; }
base_for()      { [ "$1" = "launcher" ] && printf '%s' "$LAUNCHER_BASE" || printf ''; }
label_for()     { [ "$1" = "launcher" ] && printf 'Launcher' || printf 'Game files'; }
colour_for()    { [ "$1" = "launcher" ] && printf '%s' "$BLUE" || printf '%s' "$GREEN"; }

# ---------------------------------------------------------------------------
# The diff. Emits TAB separated "A|M|D <relative path> <bytes>" lines.
# ---------------------------------------------------------------------------
diff_kind() {
	local kind="$1"
	local incoming live
	incoming="$(incoming_for "$kind")"
	live="$(live_root_for "$kind")"

	[ -d "$incoming" ] || return 0

	local file rel lsize isize lhash ihash
	while IFS= read -r -d '' file; do
		rel="${file#"$incoming"/}"
		is_ignored "$kind" "$rel" && continue

		isize="$(stat -c '%s' -- "$file" 2>/dev/null)" || continue
		if [ ! -f "$live/$rel" ]; then
			printf 'A\t%s\t%s\n' "$rel" "$isize"
			continue
		fi
		lsize="$(stat -c '%s' -- "$live/$rel" 2>/dev/null)"
		if [ "$lsize" != "$isize" ]; then
			printf 'M\t%s\t%s\n' "$rel" "$isize"
			continue
		fi
		lhash="$(sha256sum -- "$live/$rel")"; lhash="${lhash%% *}"
		ihash="$(sha256sum -- "$file")"; ihash="${ihash%% *}"
		[ "$lhash" != "$ihash" ] && printf 'M\t%s\t%s\n' "$rel" "$isize"
	done < <(find "$incoming" -type f ! -name '_delete.txt' -print0 | sort -z)

	# Deletions are requested by listing paths in _delete.txt.
	if [ -f "$incoming/_delete.txt" ]; then
		while IFS= read -r rel || [ -n "$rel" ]; do
			rel="${rel%$'\r'}"
			rel="${rel#"${rel%%[![:space:]]*}"}"
			rel="${rel%"${rel##*[![:space:]]}"}"
			[ -z "$rel" ] && continue
			case "$rel" in '#'*) continue ;; esac
			rel="${rel#/}"
			is_ignored "$kind" "$rel" && continue
			[ -e "$live/$rel" ] && printf 'D\t%s\t%s\n' "$rel" 0
		done < "$incoming/_delete.txt"
	fi
}

# Prints a human summary of a diff file. Sets the counters DIFF_A/M/D/BYTES.
render_diff() {
	local kind="$1" difffile="$2"
	local colour; colour="$(colour_for "$kind")"
	local line code rel size mark total=0 a=0 m=0 d=0

	while IFS=$'\t' read -r code rel size; do
		[ -z "$code" ] && continue
		case "$code" in
			A) mark="${GREEN}+${RESET}"; a=$((a + 1)) ;;
			M) mark="${YELLOW}~${RESET}"; m=$((m + 1)) ;;
			D) mark="${RED}-${RESET}"; d=$((d + 1)) ;;
		esac
		total=$((total + size))
		printf '    %s %-58s %s\n' "$mark" "$rel" "$(human_size "$size")"
	done < "$difffile"

	DIFF_A=$a; DIFF_M=$m; DIFF_D=$d; DIFF_BYTES=$total
	[ $((a + m + d)) -eq 0 ] && return 0
	printf '    %s%s: %d added, %d changed, %d deleted - %s to upload%s\n' \
		"$colour" "$(label_for "$kind")" "$a" "$m" "$d" "$(human_size "$total")" "$RESET"
	return 1
}

# ---------------------------------------------------------------------------
# Manifest + catalogue writers
# ---------------------------------------------------------------------------
# write_manifest <kind> <version> <tree> <outfile>
write_manifest() {
	local kind="$1" version="$2" tree="$3" out="$4"
	local base; base="$(base_for "$kind")"
	local count=0 total=0 first=1 file rel size hash

	{
		printf '{\n'
		printf '  "version": "%s",\n' "$(json_escape "$version")"
		printf '  "base": "%s",\n' "$(json_escape "$base")"
		printf '  "files": [\n'
	} > "$out"

	while IFS= read -r -d '' file; do
		rel="${file#"$tree"/}"
		is_ignored "$kind" "$rel" && continue
		size="$(stat -c '%s' -- "$file" 2>/dev/null)" || continue
		hash="$(sha256sum -- "$file")" || die "hashing $rel failed"
		hash="${hash%% *}"
		[ "$first" -eq 0 ] && printf ',\n' >> "$out"
		printf '    { "path": "%s", "size": %s, "sha256": "%s" }' \
			"$(json_escape "$rel")" "$size" "$hash" >> "$out"
		first=0
		count=$((count + 1))
		total=$((total + size))
	done < <(find "$tree" -type f -print0 | sort -z)

	{
		printf '\n  ]\n}\n'
	} >> "$out"

	MANIFEST_FILES=$count
	MANIFEST_BYTES=$total
}

# entry_json <version> <date> <kind> <size_kb> <manifest> <change>...
entry_json() {
	local version="$1" date="$2" kind="$3" size_kb="$4" manifest="$5"
	shift 5
	local title; title="$(label_for "$kind") $version"

	printf '    {\n'
	printf '      "version": "%s",\n' "$(json_escape "$version")"
	printf '      "date": "%s",\n' "$(json_escape "$date")"
	printf '      "channel": "stable",\n'
	printf '      "title": "%s",\n' "$(json_escape "$title")"
	printf '      "kind": "%s",\n' "$(json_escape "$kind")"
	printf '      "size_kb": %s,\n' "$size_kb"
	printf '      "manifest": "%s",\n' "$(json_escape "$manifest")"
	if [ "$#" -eq 0 ]; then
		printf '      "changes": []\n'
	else
		printf '      "changes": [\n'
		local first=1 change
		for change in "$@"; do
			[ "$first" -eq 0 ] && printf ',\n'
			printf '        "%s"' "$(json_escape "$change")"
			first=0
		done
		printf '\n      ]\n'
	fi
	printf '    }'
}

fragment_name() {
	local kind="$1" version="$2" date="$3" d m y rank
	IFS=- read -r d m y <<< "$date"
	[ -z "${y:-}" ] && { d="01"; m="01"; y="1970"; }
	rank=1
	[ "$kind" = "launcher" ] && rank=0
	printf '%s%s%s-%s-%s.json' "$y" "$m" "$d" "$rank" "$version"
}

# Rebuilds updates.json from the entry fragments, newest first, and writes it
# last so the live files and manifests are already in place.
rebuild_catalogue() {
	local tmp="$CATALOGUE.tmp" fragment first=1
	{
		printf '{\n  "updates": [\n'
		while IFS= read -r fragment; do
			[ "$first" -eq 0 ] && printf ',\n'
			cat "$fragment"
			first=0
		done < <(find "$ENTRY_DIR" -maxdepth 1 -type f -name '*.json' | LC_ALL=C sort -r)
		printf '\n  ]\n}\n'
	} > "$tmp" || die "could not write $tmp"
	mv "$tmp" "$CATALOGUE" || die "could not replace $CATALOGUE"
}

# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------
cmd_doctor() {
	printf '%sSE update server%s\n\n' "$BOLD" "$RESET"
	printf '  served root     %s\n' "$SERVE_ROOT"
	printf '  public base     %s\n' "$PUBLIC_BASE"
	printf '  workspace       %s\n' "$WORK_ROOT"
	printf '  catalogue       %s\n' "$CATALOGUE"
	printf '  game staging    %s\n' "$GAME_INCOMING"
	printf '  launcher staging %s\n\n' "$LAUNCHER_INCOMING"

	local problems=0
	for tool in find sort sha256sum awk stat tr; do
		if command -v "$tool" >/dev/null 2>&1; then
			printf '  %s✓%s %s\n' "$GREEN" "$RESET" "$tool"
		else
			printf '  %s✗%s %s (missing)\n' "$RED" "$RESET" "$tool"; problems=1
		fi
	done

	if [ ! -d "$SERVE_ROOT" ]; then
		printf '  %s✗%s served root does not exist\n' "$RED" "$RESET"; problems=1
	fi
	if [ ! -f "$CATALOGUE" ]; then
		warn "no $CATALOGUE yet - the first publish will create it"
	elif [ "$(find "$ENTRY_DIR" -maxdepth 1 -type f -name '*.json' | wc -l)" -eq 0 ]; then
		warn "state is empty: run './publish.sh import' once so history is kept"
	fi

	printf '\n'
	[ "$problems" -eq 0 ] && ok "everything looks usable." || die "fix the problems above first."
}

cmd_versions() {
	local kind value
	for kind in launcher game; do
		printf '  %-9s %s%s%s\n' "$(label_for "$kind")" "$(colour_for "$kind")" \
			"$( [ -f "$VERSION_DIR/$kind" ] && cat "$VERSION_DIR/$kind" || echo '(unknown)')" "$RESET"
	done
	printf '\n  catalogue: %s\n' "$CATALOGUE"
	[ -f "$CATALOGUE" ] && printf '  entries:   %s\n' "$(grep -c '"version"' "$CATALOGUE")"
}

cmd_check() {
	ensure_dirs
	local kind difffile any=0
	printf '%sStaged changes%s\n\n' "$BOLD" "$RESET"
	for kind in game launcher; do
		difffile="$(mktemp)"
		diff_kind "$kind" > "$difffile"
		if render_diff "$kind" "$difffile"; then
			:
		else
			any=1
		fi
		rm -f "$difffile"
	done
	printf '\n'
	if [ "$any" -eq 0 ]; then
		info "nothing staged. Upload files into the staging folders, then run this again."
		info "  game      -> $GAME_INCOMING"
		info "  launcher  -> $LAUNCHER_INCOMING"
	else
		info "run './publish.sh publish' to write the release message and go live."
	fi
}

cmd_discard() {
	ensure_dirs
	local kind incoming count
	for kind in game launcher; do
		incoming="$(incoming_for "$kind")"
		count="$(find "$incoming" -type f | wc -l)"
		if [ "$count" -gt 0 ]; then
			printf '  clearing %s (%s files)\n' "$incoming" "$count"
			find "$incoming" -mindepth 1 -delete
		fi
	done
	ok "staging is empty."
}

cmd_template() {
	ensure_dirs
	local launcher_next game_next
	launcher_next="$( [ -f "$VERSION_DIR/launcher" ] && bump_patch "$(cat "$VERSION_DIR/launcher")" || echo "1.0.1" )"
	game_next="$( [ -f "$VERSION_DIR/game" ] && bump_patch "$(cat "$VERSION_DIR/game")" || echo "1.0.1" )"

	cat > "$RELEASE_FILE" <<-EOF
	# Release message for the SE update server.
	#
	# A section header is [launcher <version>] or [game <version>]. The
	# launcher section is drawn in blue in the launcher, the game section in
	# green, and one release may carry both. Put one change per line.
	# Lines starting with # are ignored.
	#
	# Delete a section you are not publishing. Then run:
	#     ./publish.sh publish --release release.txt

	[launcher $launcher_next]
	# one change per line

	[game $game_next]
	# one change per line
	EOF
	ok "wrote $RELEASE_FILE - edit it, then: ./publish.sh publish --release release.txt"
}

# parse_release_file <file> : fills RELEASE_KINDS and RELEASE_VERSION_<kind> /
# RELEASE_CHANGES_<kind>.
declare -A RELEASE_VERSION=()
declare -A RELEASE_CHANGES=()
RELEASE_KINDS=()

parse_release_file() {
	local file="$1" kind="" version="" line
	[ -f "$file" ] || die "no such release file: $file"

	RELEASE_KINDS=()
	RELEASE_VERSION=()
	RELEASE_CHANGES=()

	while IFS= read -r line || [ -n "$line" ]; do
		line="${line%$'\r'}"
		case "$line" in
			'#'*|'') continue ;;
		esac
		if [[ "$line" =~ ^\[([a-zA-Z]+)[[:space:]]+([^]]+)\]$ ]]; then
			kind="${BASH_REMATCH[1]}"
			version="${BASH_REMATCH[2]}"
			kind="$(printf '%s' "$kind" | tr '[:upper:]' '[:lower:]')"
			case "$kind" in
				launcher|game) ;;
				*) die "unknown section [$kind] in $file" ;;
			esac
			RELEASE_KINDS+=("$kind")
			RELEASE_VERSION[$kind]="$version"
			RELEASE_CHANGES[$kind]=""
			continue
		fi
		[ -z "$kind" ] && die "change outside a section in $file: $line"
		if [ -z "${RELEASE_CHANGES[$kind]}" ]; then
			RELEASE_CHANGES[$kind]="$line"
		else
			RELEASE_CHANGES[$kind]+=$'\n'"$line"
		fi
	done < "$file"

	[ "${#RELEASE_KINDS[@]}" -eq 0 ] && die "no [launcher ...] or [game ...] section found in $file"
}

# Splits a newline-joined string into the global array DRAFT.
split_changes() {
	DRAFT=()
	local text="$1" line
	[ -z "$text" ] && return 0
	while IFS= read -r line; do
		line="${line%$'\r'}"
		[ -z "$line" ] && continue
		DRAFT+=("$line")
	done <<< "$text"
}

read_changes() {
	local kind="$1" version="$2"
	local colour; colour="$(colour_for "$kind")"
	local line

	printf '\n%s┌─ %s %s %s%s────────────────────────────────%s\n' \
		"$colour" "$(label_for "$kind")" "$version" "$BOLD" "$colour" "$RESET"
	printf '%s│%s one change per line - press Enter on an empty line when you are done\n' "$colour" "$RESET"
	printf '%s└────────────────────────────────────────────────────────────%s\n' "$colour" "$RESET"

	DRAFT=()
	while IFS= read -r line; do
		[ -z "$line" ] && break
		DRAFT+=("$line")
	done
	if [ "${#DRAFT[@]}" -eq 0 ]; then
		warn "no changes written for $(label_for "$kind") $version"
	fi
}

apply_kind() {
	local kind="$1" version="$2" date="$3"
	local incoming live base
	incoming="$(incoming_for "$kind")"
	live="$(live_root_for "$kind")"
	base="$(base_for "$kind")"

	local rel code size
	# 1. copy the staged files across
	while IFS=$'\t' read -r code rel size; do
		case "$code" in
			A|M)
				mkdir -p "$live/$(dirname "$rel")" || die "mkdir failed for $rel"
				cp -f -- "$incoming/$rel" "$live/$rel" || die "copy failed for $rel"
				;;
		esac
	done < "$CURRENT_DIFF"

	# 2. apply the requested deletions
	while IFS=$'\t' read -r code rel size; do
		[ "$code" = "D" ] && rm -f -- "$live/$rel"
	done < "$CURRENT_DIFF"

	# 3. rebuild this kind's manifest from what is now live
	local manifest_name manifest_path
	manifest_name="$([ "$kind" = "launcher" ] && echo "launcher-$version.json" || echo "$version.json")"
	manifest_path="$MANIFEST_DIR/$manifest_name"
	write_manifest "$kind" "$version" "$live" "$manifest_path"
	ok "manifest  $manifest_name (${MANIFEST_FILES} files, $(human_size "$MANIFEST_BYTES"))"

	# 4. remember the release as its own fragment
	local size_kb
	size_kb=$(( (MANIFEST_BYTES + 512) / 1024 ))
	local fragment="$ENTRY_DIR/$(fragment_name "$kind" "$version" "$date")"
	split_changes "${RELEASE_CHANGES[$kind]:-}"
	entry_json "$version" "$date" "$kind" "$size_kb" "manifests/$manifest_name" ${DRAFT[@]+"${DRAFT[@]}"} > "$fragment" \
		|| die "could not write $fragment"

	printf '%s' "$version" > "$VERSION_DIR/$kind"
}

cmd_publish() {
	local release=""
	local assume_yes=0
	while [ "$#" -gt 0 ]; do
		case "$1" in
			--release) release="${2:-}"; [ -z "$release" ] && die "--release needs a file"; shift 2 ;;
			--yes|-y) assume_yes=1; shift ;;
			*) die "unknown option for publish: $1" ;;
		esac
	done

	[ -d "$SERVE_ROOT" ] || die "served root not found: $SERVE_ROOT (set SE_SERVE_ROOT)"
	ensure_dirs

	local kind difffile
	declare -A KINDS=()
	local order=()

	printf '%sStaged changes%s\n\n' "$BOLD" "$RESET"
	for kind in game launcher; do
		difffile="$(mktemp)"
		diff_kind "$kind" > "$difffile"
		if render_diff "$kind" "$difffile"; then
			rm -f "$difffile"
		else
			KINDS[$kind]="$difffile"
			order+=("$kind")
		fi
	done

	if [ "${#order[@]}" -eq 0 ]; then
		info "nothing staged - nothing to publish."
		return 0
	fi

	local date; date="$(date +%d-%m-%Y)"

	if [ -n "$release" ]; then
		parse_release_file "$release"
		# Keep only the staged kinds the release file actually covers.
		local filtered=() other
		for other in "${order[@]}"; do
			if [ -n "${RELEASE_VERSION[$other]:-}" ]; then
				filtered+=("$other")
			else
				warn "changes are staged for $(label_for "$other") but $release has no [$other ...] section - it will NOT be published"
			fi
		done
		order=("${filtered[@]}")
		if [ "${#order[@]}" -eq 0 ]; then
			die "nothing to publish: the release file does not cover anything that is staged"
		fi
	else
		printf '\n'
		info "write the release message now. Enter on an empty line finishes a section."
		local next
		for kind in "${order[@]}"; do
			next="$( [ -f "$VERSION_DIR/$kind" ] && bump_patch "$(cat "$VERSION_DIR/$kind")" || echo "1.0.1" )"
			printf '\n%s%s version%s [%s]: ' "$BOLD" "$(label_for "$kind")" "$RESET" "$next"
			local version
			IFS= read -r version
			[ -z "$version" ] && version="$next"
			RELEASE_VERSION[$kind]="$version"
			read_changes "$kind" "$version"
			RELEASE_CHANGES[$kind]="$(
				[ "${#DRAFT[@]}" -eq 0 ] && echo "" || printf '%s\n' "${DRAFT[@]}"
			)"
		done

		# Keep a copy of what was typed so it can be replayed or edited later.
		{
			printf '# Written by publish.sh on %s. Re-run with: ./publish.sh publish --release release.txt\n\n' "$date"
			for kind in "${order[@]}"; do
				printf '[%s %s]\n' "$kind" "${RELEASE_VERSION[$kind]}"
				split_changes "${RELEASE_CHANGES[$kind]}"
				[ "${#DRAFT[@]}" -eq 0 ] && printf '# (no changes written)\n'
				[ "${#DRAFT[@]}" -gt 0 ] && printf '%s\n' "${DRAFT[@]}"
				printf '\n'
			done
		} > "$RELEASE_FILE"
	fi

	# ---- preview ---------------------------------------------------------
	printf '\n%sYou are about to publish%s\n\n' "$BOLD" "$RESET"
	for kind in "${order[@]}"; do
		[ -z "${RELEASE_VERSION[$kind]:-}" ] && die "no version given for $(label_for "$kind")"
		local colour; colour="$(colour_for "$kind")"
		printf '  %s┌─ %s %s %s─────────────────────────────%s\n' \
			"$colour" "$(label_for "$kind")" "${RELEASE_VERSION[$kind]}" "$BOLD" "$RESET"
		split_changes "${RELEASE_CHANGES[$kind]:-}"
		if [ "${#DRAFT[@]}" -eq 0 ]; then
			printf '  %s│%s (no changes listed)\n' "$colour" "$RESET"
		else
			local change
			for change in "${DRAFT[@]}"; do
				printf '  %s│%s %s\n' "$colour" "$RESET" "$change"
			done
		fi
		printf '  %s└────────────────────────────────────────────────%s\n' "$colour" "$RESET"
		printf '    date %s\n\n' "$date"
	done

	if [ "$assume_yes" -eq 0 ]; then
		printf 'Type %syes%s to publish, anything else to abort: ' "$BOLD" "$RESET"
		local answer
		IFS= read -r answer
		if [ "$answer" != "yes" ]; then
			info "aborted - nothing was changed."
			for kind in "${order[@]}"; do rm -f "${KINDS[$kind]}"; done
			return 1
		fi
	fi

	# ---- apply -----------------------------------------------------------
	local k
	for k in "${order[@]}"; do
		CURRENT_DIFF="${KINDS[$k]}"
		apply_kind "$k" "${RELEASE_VERSION[$k]}" "$date"
	done

	# update ... and only now does the new version become visible.
	rebuild_catalogue
	ok "wrote $CATALOGUE"

	for k in "${order[@]}"; do rm -f "${KINDS[$k]}"; done
	# Staged files are now live; clear the staging trees so the next check is clean.
	for k in "${order[@]}"; do find "$(incoming_for "$k")" -mindepth 1 -delete; done

	printf '\n'
	ok "published. Clients will pick this up on their next launch."
	printf '    %supdates.json%s  %s\n' "$DIM" "$RESET" "$PUBLIC_BASE"
	printf '    %scheck it%s     curl -s %supdates.json | head -40\n' "$DIM" "$RESET" "$PUBLIC_BASE"
	return 0
}

cmd_import() {
	ensure_dirs
	[ -f "$CATALOGUE" ] || die "there is no $CATALOGUE to import"
	command -v python3 >/dev/null 2>&1 || command -v python >/dev/null 2>&1 || \
		die "import needs python3 (or python) on the server"

	local py; py="$(command -v python3 || command -v python)"

	"$py" - "$CATALOGUE" "$ENTRY_DIR" "$VERSION_DIR" <<-'PY'
		import json, os, sys, datetime

		catalogue, entry_dir, version_dir = sys.argv[1], sys.argv[2], sys.argv[3]
		os.makedirs(entry_dir, exist_ok=True)
		os.makedirs(version_dir, exist_ok=True)

		for name in os.listdir(entry_dir):
			if name.endswith('.json'):
				os.remove(os.path.join(entry_dir, name))

		with open(catalogue, encoding='utf-8') as handle:
		    data = json.load(handle)

		def quote(value):
		    return json.dumps(str(value), ensure_ascii=False)

		newest = {}
		for entry in data.get('updates', []):
		    kind = entry.get('kind') or 'game'
		    version = str(entry.get('version', ''))
		    date = str(entry.get('date', ''))
		    parts = date.split('-')
		    dd, mm, yy = (parts + ['01', '01', '1970'])[:3] if len(parts) == 3 else ('01', '01', '1970')
		    rank = 0 if kind == 'launcher' else 1
		    name = '%s%s%s-%s-%s.json' % (yy, mm, dd, rank, version)
		    changes = entry.get('changes') or []

		    lines = ['    {']
		    lines.append('      "version": %s,' % quote(version))
		    lines.append('      "date": %s,' % quote(date))
		    lines.append('      "channel": %s,' % quote(entry.get('channel', 'stable')))
		    lines.append('      "title": %s,' % quote(entry.get('title', '')))
		    lines.append('      "kind": %s,' % quote(kind))
		    lines.append('      "size_kb": %d,' % int(entry.get('size_kb') or 0))
		    lines.append('      "manifest": %s,' % quote(entry.get('manifest', '')))
		    if changes:
		        lines.append('      "changes": [')
		        rendered = ['        %s' % quote(c) for c in changes]
		        lines.append(',\n'.join(rendered))
		        lines.append('      ]')
		    else:
		        lines.append('      "changes": []')
		    lines.append('    }')

		    with open(os.path.join(entry_dir, name), 'w', encoding='utf-8') as out:
		        out.write('\n'.join(lines))

		    if version and (kind not in newest or version > newest[kind]):
		        newest[kind] = version

		for kind, version in newest.items():
		    with open(os.path.join(version_dir, kind), 'w', encoding='utf-8') as out:
		        out.write(version)

		print('imported %d entries' % len(data.get('updates', [])))
	PY

	ok "state rebuilt from $CATALOGUE"
	cmd_versions
}

cmd_rebuild() {
	[ -d "$SERVE_ROOT" ] || die "served root not found: $SERVE_ROOT (set SE_SERVE_ROOT)"
	ensure_dirs
	[ "$(find "$ENTRY_DIR" -maxdepth 1 -type f -name '*.json' | wc -l)" -gt 0 ] || \
		die "release state is empty: $ENTRY_DIR"

	printf 'This replaces %s with a catalogue built from %s.\n' "$CATALOGUE" "$ENTRY_DIR"
	printf 'Referenced manifests and payload files must already exist in the served tree.\n'
	printf 'Type yes to continue: '
	local answer
	IFS= read -r answer
	[ "$answer" = "yes" ] || { info "aborted - the public catalogue was not changed."; return 1; }

	rebuild_catalogue
	ok "wrote $CATALOGUE from release state"
	printf '    %scheck it%s     curl -s %supdates.json | head -40\n' "$DIM" "$RESET" "$PUBLIC_BASE"
}

usage() {
	sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
}

# ---------------------------------------------------------------------------
# Dispatch
# ---------------------------------------------------------------------------
case "${1:-help}" in
	doctor)   cmd_doctor ;;
	check)    cmd_check ;;
	versions) cmd_versions ;;
	template) cmd_template ;;
	publish)  shift; cmd_publish "$@" ;;
	rebuild)  cmd_rebuild ;;
	discard)  cmd_discard ;;
	import)   cmd_import ;;
	help|-h|--help) usage ;;
	*) printf 'unknown command: %s\n\n' "$1" >&2; usage; exit 1 ;;
esac
