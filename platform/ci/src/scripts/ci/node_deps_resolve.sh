#!/usr/bin/env bash
# Resolve the node's apt packages against the node's OWN image, on the GitHub runner, with nothing installed:
#
#     bash scripts/ci/node_deps_resolve.sh DPKG_STATUS OUT_DIR
#
# DPKG_STATUS is the node's /var/lib/dpkg/status as `latitude_node.py up` read it at the node's start; OUT_DIR gets every .deb apt would
# have to install on that image for node_bootstrap.sh's PACKAGES, an index apt reads from disk (Packages) and a MANIFEST. release.yml's node
# job keeps OUT_DIR in the cache under a key made of the same status, the same list and this script, and `latitude_node.py prepare` sends
# it to the node, which installs from it and from nothing else.
#
# Why: a closure resolved once, as if nothing were installed, holds the versions of its day: libpam-systemd asks for systemd (= 8.18)
# exactly, the provider's newer image has systemd 8.19 installed, and apt could not install the chain libgtk-3-0t64 -> libgtk-3-common ->
# dconf-gsettings-backend -> dconf-service -> dbus-user-session -> libpam-systemd. Resolved against the image's own database, every exact-version
# edge (that one, python3.12-venv on python3.12, perl on perl-base, lib32gcc-s1 on gcc-14-base, libc6-dev and libc6-i386 on libc6) meets the
# versions the image has or the ones that upgrade them, from one archive at one moment.
#
# apt runs as whoever runs this, on private directories: its own sources, its own lists and cache, the node's status file as the installed state,
# no lock. Nothing in /etc or /var is written, so no root.
#
# The archive is the one the hosted runner itself reads its packages from, so the run depends on GitHub's mirror and on no archive of its own
# choosing. The script reads the runner's apt configuration, /etc/apt/sources.list.d/*.sources (deb822, `URIs:` and `Suites:`) and
# /etc/apt/sources.list and sources.list.d/*.list (`deb [options] URI suite components`), and takes, for each of the pockets noble,
# noble-updates and noble-security, the URI of the first enabled `deb` entry that names it (the image may point the security pocket at another URI
# than the others; each pocket keeps its own). The URI is used as declared, `mirror+file:/etc/apt/apt-mirrors.txt` included: apt's mirror method
# tries the image's mirrors in the order of that file, as the runner's own `apt-get update` does. Every component is taken, the keyring is Ubuntu's.
# If no file can be read, or a pocket is named by no entry, the script stops and says which files it looked for and which pocket is missing.
#
# The list is read from node_bootstrap.sh: one place for every package. Environment, for a test or another mirror:
#   NODE_DEPS_ARCHIVE         one archive for all three pockets, instead of the runner's configuration (a file: URL works)
#   NODE_DEPS_SOURCES         the files, or folders of files, with the apt configuration to read, blank separated
#                             (default /etc/apt/sources.list /etc/apt/sources.list.d)
#   NODE_DEPS_SOURCE_OPTIONS  the options of each source line (default signed-by=<Ubuntu's keyring>)
#   NODE_DEPS_BOOT            the file with the PACKAGES=( ... ) array (default node_bootstrap.sh next to this script)
#   NODE_DEPS_TRIES           tries of `apt-get update` (default 5, a pause of 20 s between them)
#   NODE_DEPS_DEADLINE_S      seconds for the indexes and the download together (default 780, inside the step's 15 minutes): when they
#                             are not done by then the script stops and names the archive
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BOOT="${NODE_DEPS_BOOT:-$HERE/node_bootstrap.sh}"
SOURCE_OPTIONS="${NODE_DEPS_SOURCE_OPTIONS:-signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg}"
TRIES="${NODE_DEPS_TRIES:-5}"
DEADLINE_S="${NODE_DEPS_DEADLINE_S:-780}"
POCKETS=(noble noble-updates noble-security)
BEGAN="$(date +%s)"

die() { echo "node_deps_resolve: ERROR: $*" >&2; exit 1; }
[ "$#" = 2 ] || die "usage: node_deps_resolve.sh DPKG_STATUS OUT_DIR"
STATUS="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
OUT="$2"
[ -s "$STATUS" ] || die "no package state of the node in $1"
[ -f "$BOOT" ] || die "no $BOOT"
case "$SOURCE_OPTIONS" in
  signed-by=*) [ -f "${SOURCE_OPTIONS#signed-by=}" ] || die "no keyring ${SOURCE_OPTIONS#signed-by=}: Ubuntu's archive cannot be checked" ;;
esac

# The enabled `deb` entries of apt configuration files, as "pocket URI" per line, for the pockets this script resolves: deb822 stanzas (Types, URIs,
# Suites, Enabled) and one-line entries (`deb [options] URI suite components`) alike, the first URI of a stanza, a file's order kept.
pockets_of() {
  awk -v want="${POCKETS[*]}" '
    function flush(   i, n, u, s) {
      if (val["uris"] != "" && val["suites"] != "" && (" " tolower(val["types"]) " ") ~ / deb / && tolower(val["enabled"]) != "no") {
        split(val["uris"], u, " "); n = split(val["suites"], s, " ")
        for (i = 1; i <= n; i++) if (index(" " want " ", " " s[i] " ")) print s[i], u[1]
      }
      split("", val); field = ""
    }
    FNR == 1 { flush() }
    { gsub(/\r/, "") }
    /^[ \t]*#/ { next }
    /^[ \t]*$/ { flush(); next }
    /^deb[ \t]/ { line = $0; gsub(/\[[^]]*\]/, "", line); n = split(line, w, /[ \t]+/); if (n >= 3 && index(" " want " ", " " w[3] " ")) print w[3], w[2]; next }
    /^[ \t]/ { if (field != "") val[field] = val[field] " " $0; next }
    /^[A-Za-z0-9-]+:/ { k = tolower($0); sub(/:.*/, "", k); v = $0; sub(/^[^:]*:[ \t]*/, "", v); val[k] = v; field = k; next }
    END { flush() }' "$@"
}

# One archive per pocket: the one the hosted runner itself reads, from its own apt configuration; never a default of ours.
declare -A URI_OF
if [ -n "${NODE_DEPS_ARCHIVE:-}" ]; then
  for pocket in "${POCKETS[@]}"; do URI_OF[$pocket]="$NODE_DEPS_ARCHIVE"; done
else
  read -r -a LOOKED <<< "${NODE_DEPS_SOURCES:-/etc/apt/sources.list /etc/apt/sources.list.d}"
  CONFIG=()
  for path in "${LOOKED[@]}"; do
    if [ -d "$path" ]; then
      for file in "$path"/*.sources "$path"/*.list; do
        if [ -f "$file" ] && [ -r "$file" ]; then CONFIG+=("$file"); fi
      done
    elif [ -f "$path" ] && [ -r "$path" ]; then
      CONFIG+=("$path")
    fi
  done
  [ "${#CONFIG[@]}" -gt 0 ] || die "no apt configuration to take the archive from: looked for a readable file or *.sources / *.list files in ${LOOKED[*]} (this is not a hosted runner; NODE_DEPS_ARCHIVE names an archive outright)"
  while read -r pocket uri; do
    [ -n "${URI_OF[$pocket]:-}" ] || URI_OF[$pocket]="${uri%/}"
  done < <(pockets_of "${CONFIG[@]}")
  MISSING=()
  for pocket in "${POCKETS[@]}"; do
    [ -n "${URI_OF[$pocket]:-}" ] || MISSING+=("$pocket")
  done
  [ "${#MISSING[@]}" = 0 ] || die "no enabled deb entry for the pocket(s) ${MISSING[*]} in ${CONFIG[*]}: the archive cannot be taken from the runner's configuration"
fi
ARCHIVE=""
for pocket in "${POCKETS[@]}"; do
  case " $ARCHIVE " in *" ${URI_OF[$pocket]} "*) ;; *) ARCHIVE="${ARCHIVE:+$ARCHIVE }${URI_OF[$pocket]}" ;; esac
done

# The PACKAGES=( ... ) array, comments dropped.
mapfile -t PACKAGES < <(sed -n '/^PACKAGES=(/,/^)/p' "$BOOT" | sed '1d;$d' | sed 's/#.*//' | tr -s ' \t' '\n' | sed '/^$/d')
[ "${#PACKAGES[@]}" -gt 0 ] || die "could not read the package list from $BOOT"
echo "== ${#PACKAGES[@]} packages from $ARCHIVE, against the node's $(grep -c '^Package: ' "$STATUS") installed packages"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
# Absolute: apt reads a relative cache folder against its own Dir::Cache.
mkdir -p "$OUT"
DEBS="$(cd "$OUT" && pwd)"
mkdir -p "$DEBS/partial" "$WORK/lists" "$WORK/cache" "$WORK/sources.list.d" "$WORK/preferences.d"
: > "$WORK/preferences"
for pocket in "${POCKETS[@]}"; do
  echo "deb [$SOURCE_OPTIONS] ${URI_OF[$pocket]} $pocket main restricted universe multiverse"
done > "$WORK/sources.list"

export LANG=C.UTF-8
# IPv4 only: the hosted runner has no IPv6 route, and apt tries the archive's IPv6 address first, so every request paid a connect failure
# ("Network is unreachable") before it fell back to IPv4. The retries, the pause between the tries and the deadline below stay; this takes out the failures
# that were certain. The only apt of this path that fetches from an archive is this one (the node's bootstrap installs from a file: repository).
APT=(apt-get -q
  -o Debug::NoLocking=1
  -o Dir::State::status="$STATUS" -o Dir::State::lists="$WORK/lists" -o Dir::State::extended_states="$WORK/extended_states"
  -o Dir::Cache="$WORK/cache" -o Dir::Cache::archives="$DEBS" -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache=
  -o Dir::Etc::sourcelist="$WORK/sources.list" -o Dir::Etc::sourceparts="$WORK/sources.list.d"
  -o Dir::Etc::preferences="$WORK/preferences" -o Dir::Etc::preferencesparts="$WORK/preferences.d"
  -o APT::Sandbox::User=root -o Acquire::Languages=none -o Acquire::Retries=5
  -o Acquire::http::Timeout=60 -o Acquire::https::Timeout=60
  -o Acquire::ForceIPv4=true)

# apt's own call held to what is left of the deadline. It never exits: a caller redirects apt's output into a log, and an exit from in here would
# land inside that redirection, so the reason would be written to the log and the step would end with nothing on the console. It returns apt's status,
# or 124 when the deadline is spent (before the call, or by timeout's TERM or, after its 10 s grace, KILL); the caller reads it outside the redirection.
bounded() {
  local left=$(( DEADLINE_S - ($(date +%s) - BEGAN) )) rc=0
  [ "$left" -gt 0 ] || return 124
  timeout -k 10 "$left" "$@" || rc=$?
  if [ "$rc" = 137 ] && [ "$(( $(date +%s) - BEGAN ))" -ge "$DEADLINE_S" ]; then rc=124; fi
  return "$rc"
}

# What a failed apt call leaves for whoever reads the step: the tail of its log, the packages it had started to fetch ("Get:" lines: apt -q prints one per
# item when its transfer starts, so the last ones are the packages in flight) and the .debs that are only partly there (apt writes them to partial/ until
# they are whole). On stderr, outside the redirection of the call, before the die line.
show_log() {
  echo "-- the last lines apt wrote ($1):" >&2
  tail -n 150 "$1" >&2 || true
}
show_progress() {
  local started
  started="$(grep -c '^Get:' "$1" || true)"
  echo "-- $started \"Get:\" lines in the log; the last ones, the packages apt had started to fetch:" >&2
  { grep '^Get:' "$1" || true; } | tail -n 5 >&2
  echo "-- .debs finished: $(find "$DEBS" -maxdepth 1 -name '*.deb' | wc -l); partly downloaded (in $DEBS/partial):" >&2
  { ls -l "$DEBS/partial" 2>/dev/null || true; } | sed '/^total /d' >&2
}
stopped() {
  show_log "$1"; show_progress "$1"
  die "$ARCHIVE did not answer in time: $2 not done in ${DEADLINE_S} s (the step stops here, with this log, instead of at the step's time limit). Fix: look at the last Get: line and the partial .deb above for the package or index that stalled, or raise NODE_DEPS_DEADLINE_S if the archive is only slow"
}

# -q (one level, not -qq): no progress bars in a file, but the "Get:" line of each package stays, which is what names the package a stall stopped on.
# Acquire::http::Timeout and Acquire::https::Timeout (in APT above): a connection that gives no byte for 60 s fails, and Acquire::Retries tries again, so a
# dead connection costs a retry and not the whole deadline; a connection that trickles is not covered by apt's timeouts, the deadline is what stops it.
for try in $(seq "$TRIES"); do
  rc=0
  bounded "${APT[@]}" -o APT::Update::Error-Mode=any update > "$WORK/update.log" 2>&1 || rc=$?
  if [ "$rc" = 0 ]; then cat "$WORK/update.log"; break; fi
  [ "$rc" != 124 ] || stopped "$WORK/update.log" "the indexes"
  show_log "$WORK/update.log"
  [ "$try" != "$TRIES" ] || die "the indexes of $ARCHIVE did not download in $TRIES tries"
  echo "   the indexes of $ARCHIVE failed (try $try), again in 20 s"; sleep 20
done

echo "== every .deb the list needs on the node's image"
START="$(date +%s)"
# apt's account of a refusal (the packages with unmet dependencies) is on its stdout: the log is shown when it fails, with the packages it was fetching.
rc=0
bounded "${APT[@]}" install -y --download-only --no-install-recommends "${PACKAGES[@]}" > "$WORK/install.log" 2>&1 || rc=$?
if [ "$rc" = 124 ]; then stopped "$WORK/install.log" "the packages"; fi
if [ "$rc" != 0 ]; then
  echo "-- apt's log, whole (its account of a refusal names every package with an unmet dependency):" >&2
  cat "$WORK/install.log" >&2
  show_progress "$WORK/install.log"
  die "apt could not resolve the list against the node's image ($ARCHIVE): apt-get exited $rc, its log is above"
fi
rm -rf "$DEBS/partial" "$DEBS/lock"
shopt -s nullglob
FILES=("$DEBS"/*.deb)
echo "   ${#FILES[@]} files, $(du -sm "$DEBS" | cut -f1) MB, downloaded in $(( $(date +%s) - START )) s"

echo "== the index apt reads from disk"
if [ "${#FILES[@]}" = 0 ]; then
  : > "$DEBS/Packages"
elif command -v dpkg-scanpackages >/dev/null; then
  (cd "$DEBS" && dpkg-scanpackages --multiversion . /dev/null > Packages)
elif command -v apt-ftparchive >/dev/null; then
  (cd "$DEBS" && apt-ftparchive packages . > Packages)
else
  die "neither dpkg-scanpackages nor apt-ftparchive is here to index the .debs"
fi
[ "${#FILES[@]}" = 0 ] || [ -s "$DEBS/Packages" ] || die "the index of the .debs came out empty"
echo "   entries: $(grep -c '^Package: ' "$DEBS/Packages" || true)"

{ echo "resolved $(date -u +%FT%TZ)"; echo "archive $ARCHIVE"; echo "status $(sha256sum "$STATUS" | cut -d' ' -f1)"
  echo "packages ${PACKAGES[*]}"; echo "debs:"
  sed -n 's/^Package: //p; s/^Version: //p' "$DEBS/Packages" | paste -d' ' - - ; } > "$DEBS/MANIFEST"
echo "node_deps_resolve: $DEBS, ${#FILES[@]} files"
