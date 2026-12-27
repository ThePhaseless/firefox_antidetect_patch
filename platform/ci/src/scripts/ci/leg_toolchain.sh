#!/usr/bin/env bash
# The toolchains a build leg runs on, by version and sha256, on the managed runner's Ubuntu 24.04, as the user that runs the job (sudo only where a
# folder of root's is made):
#
#     bash leg_toolchain.sh install            # CPython 3.11 and 3.12 in the tool cache, Node.js, rustup
#     bash leg_toolchain.sh check [TOOL...]    # everything the job counts on is there, by name, before an hour of build is spent
#
# What a job on a GitHub-hosted ubuntu-24.04 finds already installed and the build uses, this installs, each checked by sha256, so that no leg
# depends on what a runner image carries today. The apt packages are not here (leg_apt_closure.sh), nor glslang (Ubuntu's own glslang-tools, in that list
# at the exact version of the release pocket: 14.0.0-2, updates has 15.1.0; lavapipe's shaders need 12.2 or later). The retail's Rust is installed
# by the job itself with the rustup this puts in place (scripts/upstream_toolchain.py names the release).
set -euo pipefail

# Every version in one place.
# GitHub's release files come through the API first, and the direct address second: on 2026-11-08 the direct one answered 504 for hours, and the API
# now and then. The API's address of a file is never written here: it is derived at run time from the release's tag and the file's name
# (asset_api_url below), since an asset id is a number GitHub gives, not one to keep.
GLSLANG_VERSION=14.0.0
NODE_VERSION=22.23.4
NODE_SHA256=1805bcd35e6815559bd2eb97db438d3fdb0eb3a5e6a977b7c1badca76337e9ce
RUSTUP_VERSION=1.29.3
RUSTUP_SHA256=b1c8cb14e30889e7e2999e6b69e62d9e9b9ffc0f4df8180564d306d9680e6c55
# CPython, the two the build job's steps ask of actions/setup-python (release.yml: "Python for the series tool" and "Set up Python"): the very tarball
# actions/python-versions publishes for Ubuntu 24.04 and setup-python downloads on a hosted runner, by exact version, release and sha256, here, so that
# setup-python finds them in the tool cache and downloads nothing (ci-03: no download of ours that a hash of ours does not decide, and no `pip install
# pip` after it). Each is `version release-id sha256`; the release's tag is <version>-<release-id> and the file python-<version>-linux-24.04-x64.tar.gz,
# addressed like the other release files (the API first, the direct address second, the sha256 decides). release.yml asks for these exact versions
# (scripts/ci/test_release_builder.py holds the two to each other).
CPYTHON=(
  "3.11.18 40260280589 099ef30fc27f0d7067a67be5a5fb7fd66154cfa1e4186c88f71c3a3070c81abc"
  "3.12.16 40260402378 dec61ed20cd3e71143f1642ef9966945dea8ae4f3e96b306205a710da4f2191a"
)
NODE_DIR="${LEG_NODE_DIR:-/opt/node}"
TOOL_CACHE="${RUNNER_TOOL_CACHE:?RUNNER_TOOL_CACHE is not set: this runs in a step of a job}"
CARGO_DIR="${CARGO_HOME:-$HOME/.cargo}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

die() { echo "leg_toolchain: ERROR: $*" >&2; exit 1; }

# The API's address of one file of a release, from the release's tag and the file's name: one unauthenticated call (the leg holds no token for it), asked again by curl
# on a timeout or a 5xx. Nothing when the API does not answer or the release has no such file: fetch() then goes on with its second address.
asset_api_url() { # owner/repo release-tag file-name
  curl -fsSL --retry 5 --retry-delay 5 --connect-timeout 30 --max-time 120 -H "Accept: application/vnd.github+json" \
       "https://api.github.com/repos/$1/releases/tags/$2" 2>/dev/null \
    | python3 -c 'import json, sys
for asset in json.load(sys.stdin).get("assets", []):
    if asset.get("name") == sys.argv[1] and asset.get("url", "").startswith("https://api.github.com/repos/"):
        print(asset["url"])
        break' "$3" 2>/dev/null || true
}

fetch() { # url sha256 file [second-url]; an empty url is skipped (the API gave none)
  [ -f "$3" ] && echo "$2  $3" | sha256sum -c --quiet - 2>/dev/null && return 0
  # Both of GitHub's addresses gave 504 for minutes on 2026-11-08, never both for
  # long: three rounds over the API's address, then the direct one. The API answers a
  # release asset with its bytes only when asked for them. The sha256 decides.
  local round url
  for round in 1 2 3; do
    for url in ${1:+"$1"} ${4:+"$4"}; do
      if curl -fsSL --retry 5 --retry-delay 5 --connect-timeout 30 --max-time 900 \
           -H "Accept: application/octet-stream" -o "$3" "$url" \
         && echo "$2  $3" | sha256sum -c --quiet -; then
        return 0
      fi
      echo "leg_toolchain: $url failed or did not match its sha256 (round $round)" >&2
    done
    sleep "${FETCH_PAUSE:-30}"
  done
  die "${1:-$4} does not match its sha256, from any address, in 3 rounds"
}

# A folder the job's user can write, made with sudo when its parent is root's.
own_dir() { # path
  mkdir -p "$1" 2>/dev/null || sudo install -d -o "$(id -u)" -g "$(id -g)" "$1"
  [ -w "$1" ] || sudo chown -R "$(id -u):$(id -g)" "$1"
}

# A step's PATH for the steps after it (GITHUB_PATH) and for the checks below.
add_path() { # dir
  case ":$PATH:" in *":$1:"*) ;; *) PATH="$1:$PATH"; export PATH ;; esac
  [ -z "${GITHUB_PATH:-}" ] || echo "$1" >> "$GITHUB_PATH"
}

install_node() {
  echo "== Node.js $NODE_VERSION"
  if [ "$("$NODE_DIR/bin/node" --version 2>/dev/null)" != "v$NODE_VERSION" ]; then
    fetch "https://nodejs.org/dist/v$NODE_VERSION/node-v$NODE_VERSION-linux-x64.tar.xz" "$NODE_SHA256" "$WORK/node.tar.xz"
    sudo rm -rf "$NODE_DIR"
    own_dir "$NODE_DIR"
    tar -xJf "$WORK/node.tar.xz" --strip-components=1 -C "$NODE_DIR"
  fi
  add_path "$NODE_DIR/bin"
}

install_rustup() {
  echo "== rustup $RUSTUP_VERSION (the job installs the retail's Rust with it)"
  add_path "$CARGO_DIR/bin"
  if [ "$(rustup --version 2>/dev/null | awk 'NR==1{print $2}')" != "$RUSTUP_VERSION" ]; then
    fetch "https://static.rust-lang.org/rustup/archive/$RUSTUP_VERSION/x86_64-unknown-linux-gnu/rustup-init" "$RUSTUP_SHA256" "$WORK/rustup-init"
    chmod 755 "$WORK/rustup-init"
    CARGO_HOME="$CARGO_DIR" "$WORK/rustup-init" -y --no-modify-path --default-toolchain none --profile minimal >/dev/null
  fi
}

# What the tarball's own setup.sh does to put it in the tool cache (the folder Python/<version>/x64 and, beside it, the file x64.complete that
# actions/setup-python looks for), without its last step, `pip install --upgrade pip` from the index. The pip in the tarball is the one that stays.
install_cpython() { # version release-id sha256
  local version="$1" release="$1-$2" file="python-$1-linux-24.04-x64.tar.gz" root="$TOOL_CACHE/Python/$1" minor
  minor="${1%.*}"
  if [ -f "$root/x64.complete" ] && [ "$("$root/x64/bin/python" --version 2>/dev/null)" = "Python $version" ]; then
    return 0
  fi
  fetch "$(asset_api_url actions/python-versions "$release" "$file")" "$3" "$WORK/cpython.tar.gz" \
    "https://github.com/actions/python-versions/releases/download/$release/$file"
  rm -rf "$root"
  own_dir "$root/x64"
  tar -xzf "$WORK/cpython.tar.gz" -C "$root/x64"
  rm -f "$WORK/cpython.tar.gz"
  sh -ec 'cd "$1"; rm -f setup.sh; ln -s "./bin/python$2" python; cd bin; ln -s "python$2" "python${2%%.*}${2#*.}"; [ -e python ] || ln -s "python$2" python
          chmod +x ../python "python$2"' sh "$root/x64" "$minor"
  touch "$root/x64.complete"
}

install_all() {
  install_node
  install_rustup
  echo "== CPython, in the tool cache (${CPYTHON[*]%% *})"
  for entry in "${CPYTHON[@]}"; do
    # shellcheck disable=SC2086 # three words
    install_cpython $entry
  done
  echo "leg_toolchain: installed (node $NODE_VERSION, CPython ${CPYTHON[*]%% *}, rustup $RUSTUP_VERSION, glslang $GLSLANG_VERSION from the closure)"
}

# Everything the job counts on, as the user that runs it: a missing tool stops here, by name, not an hour into a build.
check_all() { # extra tools
  local missing=() tool version cache entry
  add_path "$NODE_DIR/bin"; add_path "$CARGO_DIR/bin"
  for tool in git curl python3 gcc g++ make strip tar xz zstd zip unzip cmake ninja glslangValidator bison flex patchelf node rustup "$@"; do
    command -v "$tool" >/dev/null || missing+=("$tool")
  done
  [ "$(node --version 2>/dev/null)" = "v$NODE_VERSION" ] || missing+=("Node.js $NODE_VERSION")
  for entry in "${CPYTHON[@]}"; do
    version="${entry%% *}"
    cache="$TOOL_CACHE/Python/$version"
    if [ -f "$cache/x64.complete" ] && [ "$("$cache/x64/bin/python" --version 2>&1)" = "Python $version" ] \
       && "$cache/x64/bin/python" -c 'import ssl, zlib, venv, ensurepip' 2>/dev/null; then :; else missing+=("CPython $version in the tool cache"); fi
  done
  # Read whole first: `| grep -q` under pipefail kills the writer with SIGPIPE, at random, and a toolchain that is there reads as missing.
  version="$(/usr/bin/glslangValidator --version 2>/dev/null || true)"
  grep -q ":$GLSLANG_VERSION\$" <<<"$version" || missing+=("glslang $GLSLANG_VERSION")
  [ "${#missing[@]}" = 0 ] || die "missing: ${missing[*]}"
  echo "leg_toolchain: ready"
}

case "${1:-}" in
  install) install_all ;;
  check) shift; check_all "$@" ;;
  *) die "usage: leg_toolchain.sh install | check [TOOL...]" ;;
esac
