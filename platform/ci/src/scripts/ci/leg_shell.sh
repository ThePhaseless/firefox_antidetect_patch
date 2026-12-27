#!/usr/bin/env bash
# The `shell:` of a step that runs under the leg's memory ceiling (release.yml: `shell: bash .series/platform/ci/src/scripts/ci/leg_shell.sh {0}`): the
# step's script file is the one argument, run by bash as GitHub runs a `bash` step (--noprofile --norc -eo pipefail), in a scope of the ceiling's slice
# (scripts/ci/leg_memcap.sh).
set -euo pipefail
[ "$#" = 1 ] || { echo "leg_shell: ERROR: one argument, the step's script" >&2; exit 2; }
exec bash "$(dirname "${BASH_SOURCE[0]}")/leg_memcap.sh" run -- bash --noprofile --norc -eo pipefail "$1"
