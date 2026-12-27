#!/usr/bin/env bash
# The apt packages of a build leg, from a closure resolved against the leg's OWN image, kept in actions/cache and installed from disk:
#
#     bash leg_apt_closure.sh key     [EXTRA...]      # prints key=<sha256> (the image's state, the list and this script): the cache key
#     bash leg_apt_closure.sh resolve OUT_DIR [EXTRA...]   # every .deb apt would have to install on this machine for the list, plus an index
#     bash leg_apt_closure.sh install DIR [EXTRA...]       # installs the list from DIR and from nothing else (no mirror is read)
#
# EXTRA is the leg's own packages (scripts/ci/legs.py extra_pkgs), added to the list every leg installs. release.yml's build job runs
# `key`, restores OUT_DIR from the cache under it, runs `resolve` and saves it when the cache had none, then runs `install`.
#
# Why a closure, and why against this machine's database: one fixed once, as if nothing were installed, holds the versions of its day:
# libpam-systemd asks for systemd (= 8.18) exactly, a newer image has systemd 8.19 installed, and apt could not install the chain
# libgtk-3-0t64 -> libgtk-3-common -> dconf-gsettings-backend -> dconf-service -> dbus-user-session -> libpam-systemd. Resolved against the image's
# own database, every exact-version edge (that one, python3.12-venv on python3.12, perl on perl-base, lib32gcc-s1 on gcc-14-base, libc6-dev and
# libc6-i386 on libc6) meets the versions the image has or the ones that upgrade them, from one archive at one moment. The key is made of that
# database (package, architecture, version and status of each stanza), the list and this script: the same image and the same list resolve to the same
# files whenever they are asked, and any of the three changing is another closure.
#
# `resolve` runs apt as whoever runs this, on private directories: its own sources, its own lists and cache, this machine's status file as the
# installed state, no lock. Nothing in /etc or /var is written, so no root. `install` needs root (sudo) and reads only the closure.
#
# The archive is the one the runner's own image reads its packages from. The script reads the apt configuration, /etc/apt/sources.list.d/*.sources
# (deb822, `URIs:` and `Suites:`) and /etc/apt/sources.list and sources.list.d/*.list (`deb [options] URI suite components`), and takes, for each of
# the pockets noble, noble-updates and noble-security, the URI of the first enabled `deb` entry that names it (the image may point the security pocket
# at another URI than the others; each pocket keeps its own). The URI is used as declared: apt's mirror method tries the image's mirrors in the order
# of its file, as the machine's own `apt-get update` does. Every component is taken, the keyring is Ubuntu's. If no file can be read, or a pocket is
# named by no entry, the script stops and says which files it looked for and which pocket is missing.
#
# Environment, for a test or another mirror:
#   LEG_APT_STATUS            the dpkg database to resolve against (default /var/lib/dpkg/status)
#   LEG_APT_ARCHIVE           one archive for all three pockets, instead of the machine's configuration (a file: URL works)
#   LEG_APT_SOURCES           the files, or folders of files, with the apt configuration to read, blank separated
#                             (default /etc/apt/sources.list /etc/apt/sources.list.d)
#   LEG_APT_SOURCE_OPTIONS    the options of each source line (default signed-by=<Ubuntu's keyring>)
#   LEG_APT_TRIES             tries of `apt-get update` (default 5, a pause of 20 s between them)
#   LEG_APT_DEADLINE_S        seconds for the indexes and the download together (default 780, inside the step's 15 minutes): when they
#                             are not done by then the script stops and names the archive
#   LEG_SUDO                  what `install` puts before apt-get (default sudo; empty when the caller is root already)
#   LEG_APT_PACKAGES          the list to resolve, instead of the leg's (blank separated; a test's)
set -euo pipefail

# What every leg installs. A leg's own packages come on the command line (legs.py extra_pkgs).
PACKAGES=(
  # the job's steps
  git curl ca-certificates python3 python3-venv
  build-essential binutils util-linux make m4 pkg-config patch file
  tar gzip bzip2 xz-utils zstd zip unzip rsync procps psmisc
  # lavapipe (scripts/ci/lavapipe_build.py); glslang-tools is Ubuntu's noble release pocket's 14.0.0-2, pinned (updates has 15.1.0)
  cmake ninja-build bison flex patchelf glslang-tools=14.0.0-2
  # what `mach package` starts: xpcshell loads a libxul linked against these
  libgtk-3-0t64 libasound2t64 libdbus-glib-1-2 libx11-xcb1 libxt6t64 libxtst6 libpci3
)

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_OPTIONS="${LEG_APT_SOURCE_OPTIONS:-signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg}"
TRIES="${LEG_APT_TRIES:-5}"
DEADLINE_S="${LEG_APT_DEADLINE_S:-780}"
STATUS_FILE="${LEG_APT_STATUS:-/var/lib/dpkg/status}"
POCKETS=(noble noble-updates noble-security)
BEGAN="$(date +%s)"
if [ -n "${LEG_SUDO+x}" ]; then SUDO="$LEG_SUDO"; elif [ "$(id -u)" = 0 ]; then SUDO=""; else SUDO=sudo; fi

die() { echo "leg_apt_closure: ERROR: $*" >&2; exit 1; }

# The leg's own packages join the list, one word each, a `package=version` entry kept whole.
[ "$#" -ge 1 ] || die "usage: leg_apt_closure.sh key|resolve|install [DIR] [EXTRA...]"
CMD="$1"; shift
case "$CMD" in
  key) DIR="" ;;
  resolve|install) [ "$#" -ge 1 ] || die "usage: leg_apt_closure.sh $CMD DIR [EXTRA...]"; DIR="$1"; shift ;;
  *) die "usage: leg_apt_closure.sh key|resolve|install [DIR] [EXTRA...]" ;;
esac
# A test names its own list, whole, instead of the leg's (LEG_APT_PACKAGES, blank separated).
if [ -n "${LEG_APT_PACKAGES+x}" ]; then read -r -a PACKAGES <<< "$LEG_APT_PACKAGES"; fi
for extra in "$@"; do
  # shellcheck disable=SC2206 # blank-separated words, as legs.py writes extra_pkgs
  PACKAGES+=($extra)
done

# What the machine has installed, as the closure sees it: package, architecture, version and status of every stanza, one line each, sorted. Nothing
# else of the file (descriptions, sizes, the order of the stanzas) changes the closure.
installed_state() {
  awk 'BEGIN { RS = ""; FS = "\n" }
       { pkg = arch = ver = st = ""
         for (i = 1; i <= NF; i++) {
           if ($i ~ /^Package:/) { pkg = $i; sub(/^Package:[ \t]*/, "", pkg) }
           else if ($i ~ /^Architecture:/) { arch = $i; sub(/^Architecture:[ \t]*/, "", arch) }
           else if ($i ~ /^Version:/) { ver = $i; sub(/^Version:[ \t]*/, "", ver) }
           else if ($i ~ /^Status:/) { st = $i; sub(/^Status:[ \t]*/, "", st) }
         }
         if (pkg != "") print pkg "|" arch "|" ver "|" st }' "$STATUS_FILE" | LC_ALL=C sort
}

closure_key() {
  [ -s "$STATUS_FILE" ] || die "no package state of this machine in $STATUS_FILE"
  {
    echo installed; installed_state
    echo packages; printf '%s\n' "${PACKAGES[@]}" | LC_ALL=C sort -u
    echo resolver; sha256sum "${BASH_SOURCE[0]}" | cut -d' ' -f1
  } | sha256sum | cut -d' ' -f1
}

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

# apt from the closure, silent while it works and whole when it does not. Its last line alone ("E: Unable to correct problems, you have
# held broken packages", runs 44137637832 and 44139666991) names no package and no version. On a failure: apt's whole answer, the
# solver's own account of the same request, and for every package apt named the version installed on the machine against the one the
# closure holds; then what apt did on this machine before this script, and apt's exit code, with its E: lines last.
apt_install() {
  local log rc=0 names
  log="$(mktemp)"
  $SUDO apt-get "${INSTALL_OPTS[@]}" install -y -q --no-download --no-install-recommends "$@" > "$log" 2>&1 || rc=$?
  if [ "$rc" = 0 ]; then
    rm -f "$log"
    return 0
  fi
  set +e +o pipefail
  {
    echo "leg_apt_closure: apt-get install exited $rc; its whole answer:"
    cat "$log"
    echo "leg_apt_closure: the solver on the same request (apt-get -s, Debug::pkgProblemResolver):"
    apt-get "${INSTALL_OPTS[@]}" install -s -q --no-download --no-install-recommends -o Debug::pkgProblemResolver=yes "$@" 2>&1 | tail -n 200
    names="$( { grep -oE '^ +[a-z0-9][a-z0-9.+:-]* :' "$log" | sed -E 's/^ +//; s/ :$//'
                grep -oE '(Pre-?Depends|Depends|Breaks|Conflicts): [a-z0-9][a-z0-9.+:-]*' "$log" | sed -E 's/^[^:]+: //'; } | sort -u | tr '\n' ' ')"
    echo "leg_apt_closure: the packages apt named, installed on this machine (dpkg) and in the closure (apt-cache policy): ${names:-none}"
    if [ -n "$names" ]; then
      # shellcheck disable=SC2086 # one word per package
      dpkg-query -W -f='${binary:Package} ${Version} ${db:Status-Abbrev}\n' $names 2>&1
      # shellcheck disable=SC2086
      apt-cache policy $names 2>&1
    fi
    echo "leg_apt_closure: held: $(apt-mark showhold 2>&1 | tr '\n' ' ')"
    echo "leg_apt_closure: the image: ${PRETTY_NAME:-?}, kernel $(uname -r), $(cat /etc/cloud/build.info 2>/dev/null | tr '\n' ' ')"
    echo "leg_apt_closure: apt on this machine before this script (unattended-upgrades $(systemctl is-active unattended-upgrades.service 2>&1)," \
         "apt-daily-upgrade $(systemctl is-active apt-daily-upgrade.service 2>&1)), the end of /var/log/apt/history.log:"
    tail -n 40 /var/log/apt/history.log 2>&1
    echo "leg_apt_closure: ERROR: apt-get install exited $rc:"
    grep -E '^(E|W): ' "$log"
  } >&2
  exit "$rc"
}


resolve() {
OUT="$1"
STATUS="$(cd "$(dirname "$STATUS_FILE")" && pwd)/$(basename "$STATUS_FILE")"
[ -s "$STATUS" ] || die "no package state of this machine in $STATUS_FILE"
case "$SOURCE_OPTIONS" in
  signed-by=*) [ -f "${SOURCE_OPTIONS#signed-by=}" ] || die "no keyring ${SOURCE_OPTIONS#signed-by=}: Ubuntu's archive cannot be checked" ;;
esac

# One archive per pocket: the one the runner's own image reads, from its apt configuration; never a default of ours.
declare -A URI_OF
if [ -n "${LEG_APT_ARCHIVE:-}" ]; then
  for pocket in "${POCKETS[@]}"; do URI_OF[$pocket]="$LEG_APT_ARCHIVE"; done
else
  read -r -a LOOKED <<< "${LEG_APT_SOURCES:-/etc/apt/sources.list /etc/apt/sources.list.d}"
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
  [ "${#CONFIG[@]}" -gt 0 ] || die "no apt configuration to take the archive from: looked for a readable file or *.sources / *.list files in ${LOOKED[*]} (this is not a runner image; LEG_APT_ARCHIVE names an archive outright)"
  while read -r pocket uri; do
    [ -n "${URI_OF[$pocket]:-}" ] || URI_OF[$pocket]="${uri%/}"
  done < <(pockets_of "${CONFIG[@]}")
  MISSING=()
  for pocket in "${POCKETS[@]}"; do
    [ -n "${URI_OF[$pocket]:-}" ] || MISSING+=("$pocket")
  done
  [ "${#MISSING[@]}" = 0 ] || die "no enabled deb entry for the pocket(s) ${MISSING[*]} in ${CONFIG[*]}: the archive cannot be taken from the machine's configuration"
fi
ARCHIVE=""
for pocket in "${POCKETS[@]}"; do
  case " $ARCHIVE " in *" ${URI_OF[$pocket]} "*) ;; *) ARCHIVE="${ARCHIVE:+$ARCHIVE }${URI_OF[$pocket]}" ;; esac
done

echo "== ${#PACKAGES[@]} packages from $ARCHIVE, against this machine's $(grep -c '^Package: ' "$STATUS") installed packages"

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
# IPv4 only: a runner may have no IPv6 route, and apt tries the archive's IPv6 address first, so every request paid a connect failure
# ("Network is unreachable") before it fell back to IPv4. The retries, the pause between the tries and the deadline below stay; this takes out the failures
# that were certain. The only apt of this path that fetches from an archive is this one (the install below reads a file: repository).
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
  die "$ARCHIVE did not answer in time: $2 not done in ${DEADLINE_S} s (the step stops here, with this log, instead of at the step's time limit). Fix: look at the last Get: line and the partial .deb above for the package or index that stalled, or raise LEG_APT_DEADLINE_S if the archive is only slow"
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

echo "== every .deb the list needs on this machine's image"
START="$(date +%s)"
# apt's account of a refusal (the packages with unmet dependencies) is on its stdout: the log is shown when it fails, with the packages it was fetching.
rc=0
bounded "${APT[@]}" install -y --download-only --no-install-recommends "${PACKAGES[@]}" > "$WORK/install.log" 2>&1 || rc=$?
if [ "$rc" = 124 ]; then stopped "$WORK/install.log" "the packages"; fi
if [ "$rc" != 0 ]; then
  echo "-- apt's log, whole (its account of a refusal names every package with an unmet dependency):" >&2
  cat "$WORK/install.log" >&2
  show_progress "$WORK/install.log"
  die "apt could not resolve the list against this machine's image ($ARCHIVE): apt-get exited $rc, its log is above"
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
echo "leg_apt_closure: $DEBS, ${#FILES[@]} files"
}

# The closure into the machine, from the files and from nothing else: apt reads only its own sources list (the closure's index) and lists folder, the
# files are copied into apt's archives, and the roots are installed by name with --no-download: a package the closure does not hold is named here and
# red, never fetched. trusted=yes because the closure comes from this job's own resolver.
install_closure() {
  local debs apt_dir
  debs="$(cd "$1" && pwd)"
  [ -f "$debs/Packages" ] || die "no closure of packages in $debs: resolve makes it before install"
  export DEBIAN_FRONTEND=noninteractive NEEDRESTART_MODE=a LANG=C.UTF-8
  apt_dir="$(mktemp -d)"
  mkdir -p "$apt_dir/lists/partial" "$apt_dir/parts"
  echo "deb [trusted=yes] file:$debs ./" > "$apt_dir/sources.list"
  # DPkg::Lock::Timeout: a machine just started may be running its own daily apt, and its lock is waited for.
  INSTALL_OPTS=(-o "Dir::Etc::SourceList=$apt_dir/sources.list" -o "Dir::Etc::SourceParts=$apt_dir/parts" -o "Dir::State::Lists=$apt_dir/lists"
                -o Acquire::Languages=none -o DPkg::Lock::Timeout=600)
  $SUDO apt-get "${INSTALL_OPTS[@]}" -qq -o APT::Update::Error-Mode=any update
  $SUDO cp "$debs"/*.deb /var/cache/apt/archives/
  apt_install "${PACKAGES[@]}"
  echo "leg_apt_closure: installed ${#PACKAGES[@]} packages from $debs"
}

case "$CMD" in
  key) echo "key=$(closure_key)" ;;
  resolve) resolve "$DIR" ;;
  install) install_closure "$DIR" ;;
esac
