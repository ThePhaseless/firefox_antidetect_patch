#!/usr/bin/env bash
# The memory ceiling of a build leg: what runs under it can use the machine's RAM less 4 GiB and no swap, so that an out-of-memory kill takes the
# build and not the VM (a VM that stops answering loses the job's logs and its cache save, and the run says nothing about why).
#
#     bash leg_memcap.sh set                 # once, as a step: writes the ceiling of the slice the steps below run in
#     bash leg_memcap.sh run -- CMD [ARG...] # CMD as this user, in a systemd scope of that slice
#
# One slice for the whole leg and not a ceiling per scope: the build, the lavapipe build beside the link, the package and the symbols run in
# scopes of their own (a step is one shell), and it is their sum that must stay below the machine's memory. The slice's ceiling is MemoryMax with
# MemorySwapMax=0 (a leg that swaps is a leg that crawls: measured, and the memory watch of the build judges the machine, not a half of it).
#
# release.yml gives a step this through its `shell:` (leg_shell.sh): the step's script runs under `run`, every process it starts is in the scope, and
# one that outlives the step (scripts/ci/background.py) stays in it. 4 GiB are left to the system: the runner's own processes, the cache's save and
# the kernel's page tables are not in the slice, and still need them.
#
# Environment, for a test: LEG_MEMINFO (default /proc/meminfo), LEG_SYSTEMD_DIR (default /run/systemd/system), LEG_SUDO (default sudo; empty as root).
set -euo pipefail

SLICE=leg-build.slice
RESERVE_MB=4096
MEMINFO="${LEG_MEMINFO:-/proc/meminfo}"
UNIT_DIR="${LEG_SYSTEMD_DIR:-/run/systemd/system}"
DROPIN="$UNIT_DIR/$SLICE.d/50-ceiling.conf"
if [ -n "${LEG_SUDO+x}" ]; then SUDO="$LEG_SUDO"; elif [ "$(id -u)" = 0 ]; then SUDO=""; else SUDO=sudo; fi

die() { echo "leg_memcap: ERROR: $*" >&2; exit 1; }

ceiling_mb() {
  local kb mb
  kb="$(awk '/^MemTotal:/ {print $2}' "$MEMINFO")"
  [ -n "$kb" ] || die "no MemTotal in $MEMINFO"
  mb=$(( kb / 1024 - RESERVE_MB ))
  [ "$mb" -ge 1024 ] || die "this machine has $(( kb / 1024 )) MB: less than the $RESERVE_MB MB left to the system plus 1 GB for the build"
  echo "$mb"
}

case "${1:-}" in
  set)
    MB="$(ceiling_mb)"
    $SUDO install -d "$UNIT_DIR/$SLICE.d"
    printf '[Slice]\nMemoryMax=%sM\nMemorySwapMax=0\n' "$MB" | $SUDO tee "$DROPIN" >/dev/null
    $SUDO systemctl daemon-reload
    echo "leg_memcap: $SLICE holds the build at MemoryMax=${MB}M, no swap (RAM less $RESERVE_MB MB)"
    ;;
  run)
    shift
    [ "${1:-}" = "--" ] && shift
    [ "$#" -ge 1 ] || die "usage: leg_memcap.sh run -- CMD [ARG...]"
    [ -f "$DROPIN" ] || die "the ceiling is not set ($DROPIN is missing): a step before this one runs \`leg_memcap.sh set\`"
    # sudo keeps the environment (-E) but its secure_path replaces PATH, and runuser may reset HOME: both are handed on by name. runuser drops back to this
    # user inside the scope, as a job's own steps expect.
    exec ${SUDO:+"$SUDO" -E} env "PATH=$PATH" "HOME=$HOME" systemd-run --scope --quiet --collect "--slice=$SLICE" -- \
      runuser -u "$(id -un)" -- env "PATH=$PATH" "HOME=$HOME" "$@"
    ;;
  *) die "usage: leg_memcap.sh set | run -- CMD [ARG...]" ;;
esac
