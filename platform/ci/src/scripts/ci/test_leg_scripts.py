#!/usr/bin/env python3
"""The scripts a build leg sets itself up with on its own managed runner: its packages (leg_apt_closure.sh), its toolchains (leg_toolchain.sh) and its memory
ceiling (leg_memcap.sh, leg_shell.sh).

A leg used to be set up by a rented machine's bootstrap; it is now set up by these, in the job's own steps, on a runner that is a fresh Ubuntu 24.04 machine
with sudo. What they promise is what the old bootstrap promised and tests held it to: the packages come from a closure resolved against the machine's own
dpkg database (a closure fixed once failed on an image newer than it) and installed from disk, every download is by version and sha256 (GitHub's files
through the API first), the CPython that setup-python looks for is in the tool cache before it looks, and an out-of-memory kill takes the build and not the VM.

    python3 scripts/ci/test_leg_scripts.py

The static cases read the scripts and run anywhere. The cases that run the scripts need bash, apt and timeout: Linux only (a case that cannot run there is a
failure, not a skip: on Linux the tools are there).
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
APT = HERE / "leg_apt_closure.sh"
TOOLS = HERE / "leg_toolchain.sh"
MEMCAP = HERE / "leg_memcap.sh"
SHELL = HERE / "leg_shell.sh"


def text(path: Path) -> str:
    return path.read_text(encoding="utf-8").replace("\r\n", "\n")


def function(source: str, name: str) -> str:
    """A shell function of a script as written, from `name() {` to its closing brace in column 0."""
    begin = source.index(name + "() {")
    return source[begin:source.index("\n}\n", begin) + 3]


def packages_of(source: str) -> list:
    block = re.search(r"^PACKAGES=\((.*?)^\)", source, re.M | re.S).group(1)
    return [w for line in block.splitlines() for w in line.split("#", 1)[0].split()]


def static_cases() -> list:
    out = []
    apt, tools, memcap, shell = text(APT), text(TOOLS), text(MEMCAP), text(SHELL)
    listed = packages_of(apt)
    glslang = [w for w in listed if w.startswith("glslang")]
    out.append(("leg deps: glslang is in the list as glslang-tools at one exact version (the release pocket's 14.0.0-2: updates has 15.1.0), so it comes through the closure and the "
                "toolchain script checks it (%s)" % glslang,
                glslang == ["glslang-tools=14.0.0-2"] and "GLSLANG_VERSION=14.0.0" in tools
                and 'version="$(/usr/bin/glslangValidator --version 2>/dev/null || true)"' in tools and 'grep -q ":$GLSLANG_VERSION\\$" <<<"$version"' in tools))
    out.append(("leg deps: no release asset of ours is downloaded for glslang: no tar, address, sha256 or asset name of it, no extraction into /usr/local",
                not re.search(r"glslang\S*\.tar|GLSLANG_(?:URL|SHA256|WEB_URL)|^GLSLANG=|/tmp/glslang|glslang-root", tools + apt, re.M)
                and "firefox_antidetect_patch" not in tools + apt))
    out.append(("leg deps: the list holds what the job's own steps run (git, curl, python3, a compiler, cmake and ninja for lavapipe) and what `mach package` starts (the GTK, ALSA and X11 libraries "
                "libxul links), and no package the managed runner has no use for (sudo is its own)",
                all(w in listed for w in ("git", "curl", "ca-certificates", "python3", "build-essential", "cmake", "ninja-build", "patchelf", "libgtk-3-0t64", "libasound2t64", "libpci3"))
                and "sudo" not in listed and len(listed) == len(set(listed))))
    out.append(("leg deps: the Windows leg's cross-build packages are not in the list every leg installs: they come from the leg's own extra_pkgs (legs.py) on the command line",
                not any(w in listed for w in ("msitools", "p7zip-full", "libc6-i386", "lib32gcc-s1"))
                and 'for extra in "$@"; do' in apt and "PACKAGES+=($extra)" in apt))
    fetch = function(tools, "fetch")
    out.append(("leg tools: every GitHub release file comes through the API first, its address derived from the release and the file name, asked for its bytes, and the direct address second, "
                "in rounds (2026-11-08: releases/download answered 504 for hours); the sha256 decides",
                tools.count("releases/download") == 1 and 'fetch "$(asset_api_url actions/python-versions "$release" "$file")" "$3" "$WORK/cpython.tar.gz"' in tools
                and '"https://github.com/actions/python-versions/releases/download/$release/$file"' in tools
                and '-H "Accept: application/octet-stream"' in fetch and 'for url in ${1:+"$1"} ${4:+"$4"}' in fetch
                and "for round in 1 2 3" in fetch and fetch.index("sha256sum -c") < fetch.index("return 0")
                and "Authorization" not in tools and "GITHUB_TOKEN" not in tools and tools.count("api.github.com/repos/") == 2))
    pins = re.findall(r'^  "(\d+\.\d+\.\d+) (\d+) ([0-9a-f]{64})"$', tools, re.M)
    out.append(("leg tools: CPython 3.11 and 3.12 are each one pinned tarball of actions/python-versions (version, release id, sha256), Node.js and rustup one pinned file each, "
                "every sha256 a full 64 hex digits (%s)" % [p[0] for p in pins],
                [p[0] for p in pins] == ["3.11.18", "3.12.16"]
                and all(re.fullmatch(r"[0-9a-f]{64}", re.search(r"^%s=([0-9a-f]+)$" % name, tools, re.M).group(1)) for name in ("NODE_SHA256", "RUSTUP_SHA256"))
                and re.search(r"^NODE_VERSION=22\.\d+\.\d+$", tools, re.M) is not None and re.search(r"^RUSTUP_VERSION=\d+\.\d+\.\d+$", tools, re.M) is not None
                and 'fetch "https://nodejs.org/dist/v$NODE_VERSION/node-v$NODE_VERSION-linux-x64.tar.xz" "$NODE_SHA256"' in tools
                and 'fetch "https://static.rust-lang.org/rustup/archive/$RUSTUP_VERSION/x86_64-unknown-linux-gnu/rustup-init" "$RUSTUP_SHA256"' in tools))
    out.append(("leg tools: the CPython goes to Python/<version>/x64 of the runner's tool cache with the marker x64.complete beside it (where setup-python looks), without the tarball's own "
                "`pip install --upgrade pip`, and a tool cache that is not named stops the script",
                'TOOL_CACHE="${RUNNER_TOOL_CACHE:?' in tools and 'root="$TOOL_CACHE/Python/$1"' in tools and 'touch "$root/x64.complete"' in tools
                and "rm -f setup.sh" in tools and "pip install" not in re.sub(r"#.*", "", tools.replace("`pip install --upgrade pip`", ""))))
    out.append(("leg tools: the final check names a CPython that is not in the tool cache whole (the marker, the version and the modules pip and mach need), and runs before the build",
                '[ -f "$cache/x64.complete" ]' in tools and '"Python $version"' in tools and "import ssl, zlib, venv, ensurepip" in tools
                and 'missing+=("CPython $version in the tool cache")' in tools
                and tools.index('missing+=("CPython $version in the tool cache")') < tools.index('[ "${#missing[@]}" = 0 ]')))
    resolver = apt[apt.index("resolve() {"):apt.index("# The closure into the machine")]
    out.append(("leg deps: the resolver's sources are the three pockets noble, noble-updates and noble-security with every component, each with the archive the image's own configuration gives it, "
                "the archive overridable, and the keyring Ubuntu's",
                "POCKETS=(noble noble-updates noble-security)" in apt and "main restricted universe multiverse" in resolver
                and '${URI_OF[$pocket]} $pocket main restricted universe multiverse' in resolver and "LEG_APT_ARCHIVE" in apt
                and "signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg" in apt))
    out.append(("leg deps: the resolver names no archive of its own: no ubuntu.com address, no default for LEG_APT_ARCHIVE, and it reads the image's /etc/apt/sources.list and sources.list.d",
                "ubuntu.com" not in re.sub(r"#.*", "", apt.replace("signed-by=/usr/share/keyrings/ubuntu-archive-keyring.gpg", "")) and not re.search(r"LEG_APT_ARCHIVE:-[^}]", apt)
                and "/etc/apt/sources.list /etc/apt/sources.list.d" in apt and "LEG_APT_SOURCES" in apt
                and "no enabled deb entry for the pocket(s)" in apt and "no apt configuration to take the archive from" in apt))
    apt_array = re.search(r"^APT=\((.*?)\)\n", resolver, re.M | re.S)
    out.append(("leg deps: the resolver's apt array forces IPv4 beside the bounded tries: Acquire::Retries=5, LEG_APT_TRIES with a pause, the deadline",
                apt_array is not None and "-o Acquire::ForceIPv4=true" in apt_array.group(1) and "-o Acquire::Retries=5" in apt_array.group(1)
                and 'TRIES="${LEG_APT_TRIES:-5}"' in apt and "sleep 20" in apt and "bounded()" in apt))
    out.append(("leg deps: the resolver runs apt on its own directories with the machine's status as the installed state, no lock, no root, and logs the MB and seconds of the download",
                all(o in resolver for o in ("-o Debug::NoLocking=1", '-o Dir::State::status="$STATUS"', '-o Dir::State::lists="$WORK/lists"', '-o Dir::Cache::archives="$DEBS"',
                                            '-o Dir::Etc::sourcelist="$WORK/sources.list"', '-o Dir::Etc::sourceparts="$WORK/sources.list.d"',
                                            "install -y --download-only --no-install-recommends"))
                and "sudo" not in resolver and "$SUDO" not in resolver and "MB, downloaded in" in resolver and "dpkg-scanpackages" in resolver and "MANIFEST" in resolver))
    out.append(("leg deps: the resolver's index and MANIFEST are written after the download, and the download's refusal is shown whole",
                resolver.index("--download-only") < resolver.index("dpkg-scanpackages") < resolver.index('> "$DEBS/MANIFEST"') and 'cat "$WORK/install.log" >&2' in resolver))
    install = function(apt, "install_closure")
    out.append(("leg deps: the install takes what the closure holds and nothing from the network: apt's one source is the closure's index on disk, the packages are installed by name with "
                "--no-download, no --allow-downgrades, no pin, and a closure that is not there stops it by name before apt is touched",
                'echo "deb [trusted=yes] file:$debs ./"' in install and "--no-download" in apt and "--allow-downgrades" not in re.sub(r"#.*", "", apt) and "Preferences" not in install
                and install.index('[ -f "$debs/Packages" ] || die "no closure of packages in $debs') < install.index("apt-get") and "DPkg::Lock::Timeout=600" in install
                and install.index("update") < install.index("apt_install")))
    out.append(("leg deps: the key is made of the machine's dpkg state (package, architecture, version, status), the list and this script, and only of them",
                "installed_state" in function(apt, "closure_key") and "sort -u" in function(apt, "closure_key") and 'sha256sum "${BASH_SOURCE[0]}"' in function(apt, "closure_key")
                and "date" not in function(apt, "closure_key") and "key) echo \"key=$(closure_key)\"" in apt))
    out.append(("leg memory: the ceiling is the machine's RAM less 4 GiB with no swap (MemoryMax and MemorySwapMax=0 of one slice for the whole leg), read from /proc/meminfo, and a machine too small for "
                "it is a red by name",
                "RESERVE_MB=4096" in memcap and "MemoryMax=%sM" in memcap and "MemorySwapMax=0" in memcap and "SLICE=leg-build.slice" in memcap
                and '/^MemTotal:/ {print $2}' in memcap and "this machine has" in memcap))
    out.append(("leg memory: a step runs as the user that runs the job, in a systemd scope of that slice, with the PATH and HOME it had, and a ceiling that was not set is a red by name",
                'runuser -u "$(id -un)"' in memcap and '"--slice=$SLICE"' in memcap and "systemd-run --scope" in memcap and '"PATH=$PATH"' in memcap and '"HOME=$HOME"' in memcap
                and "the ceiling is not set" in memcap))
    out.append(("leg memory: leg_shell.sh is the step's shell: one argument, the step's script, run by bash as GitHub runs a bash step (--noprofile --norc -eo pipefail) under the ceiling",
                'leg_memcap.sh" run -- bash --noprofile --norc -eo pipefail "$1"' in shell and '[ "$#" = 1 ]' in shell))
    sources = "\n".join((tools, apt, memcap, shell))
    out.append(("leg scripts: no set -x, no printing of the environment, and no secret or token read or named in any of them",
                not re.search(r"set -[a-z]*x|set -o xtrace|\benv\s*$|\bprintenv\b|\bexport -p\b", sources, re.M)
                and not re.search(r"secrets\.|GITHUB_TOKEN|GH_TOKEN|DEPLOY_KEY|PRIVATE KEY|Authorization", sources)))
    out.append(("leg scripts: written for Linux alone and without CRLF, and every one starts by stopping at the first error",
                all("\r" not in (p.read_bytes().decode("utf-8")) and "set -euo pipefail" in text(p) for p in (APT, TOOLS, MEMCAP, SHELL))))
    return out


def run_bash(script: str, **kwargs):
    return subprocess.run(["bash", "-c", script], capture_output=True, text=True, **kwargs)


def bash_cases() -> list:
    """The scripts run, with what they call faked or served from this machine. Linux only."""
    out = []
    apt, tools = text(APT), text(TOOLS)
    fetch = function(tools, "fetch")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        # --- the list as bash reads it: a package=version entry is one word -----------------------------------------------------------------
        script = "\n".join(['source <(sed -n "/^PACKAGES=(/,/^)/p" "%s")' % APT.as_posix(), 'printf "[%s]" "${PACKAGES[@]}"'])
        done = run_bash(script)
        words = re.findall(r"\[([^\]]*)\]", done.stdout)
        out.append(("leg deps: bash reads the list as the same words the file shows, comments out, glslang-tools=14.0.0-2 as one word (%d words)" % len(words),
                    done.returncode == 0 and words == packages_of(apt) and "glslang-tools=14.0.0-2" in words and len(words) > 30))
        # --- the apt-get words and the MANIFEST: a package=version entry and the leg's extras reach apt-get one word each -----------------------
        (tmp / "bin").mkdir()
        fake = tmp / "bin" / "apt-get"
        fake.write_text('#!/bin/sh\nfor a in "$@"; do printf "[%s]" "$a"; done >> "$ASKED"; echo >> "$ASKED"\nexit 0\n', newline="\n")
        fake.chmod(0o755)
        (tmp / "status").write_text("Package: base\nStatus: install ok installed\nArchitecture: amd64\nVersion: 1\n\n", encoding="utf-8")
        env = dict(os.environ, PATH="%s:%s" % ((tmp / "bin").as_posix(), os.environ["PATH"]), ASKED=(tmp / "asked").as_posix(), LEG_APT_STATUS=(tmp / "status").as_posix(),
                   LEG_APT_ARCHIVE="file:/srv/archive", LEG_APT_SOURCE_OPTIONS="trusted=yes", LEG_APT_TRIES="1", LANG="C",
                   LEG_APT_PACKAGES="curl glslang-tools=14.0.0-2 cmake")
        done = subprocess.run(["bash", str(APT), "resolve", str(tmp / "out"), "msitools", "p7zip-full"], capture_output=True, text=True, env=env)
        asked = (tmp / "asked").read_text(encoding="utf-8") if (tmp / "asked").is_file() else ""
        manifest = (tmp / "out" / "MANIFEST").read_text(encoding="utf-8") if (tmp / "out" / "MANIFEST").is_file() else ""
        download = next((line for line in asked.splitlines() if "[install]" in line), "")
        ok = (done.returncode == 0 and download.endswith("[curl][glslang-tools=14.0.0-2][cmake][msitools][p7zip-full]")
              and "packages curl glslang-tools=14.0.0-2 cmake msitools p7zip-full" in manifest)
        out.append(("leg deps: a package=version entry and the leg's extras reach apt-get as one word each, in the order of the list, and the MANIFEST names them"
                    + ("" if ok else " (%s)" % (done.stderr.strip()[-200:] or download)), ok))
        # --- the key ----------------------------------------------------------------------------------------------------------------------------
        def key(status_text, *extra, name="k"):
            (tmp / name).write_text(status_text, encoding="utf-8")
            done = subprocess.run(["bash", str(APT), "key", *extra], capture_output=True, text=True, env=dict(os.environ, LEG_APT_STATUS=(tmp / name).as_posix()))
            match = re.fullmatch(r"key=([0-9a-f]{64})\n", done.stdout)
            return match.group(1) if match else None
        base = "Package: a\nStatus: install ok installed\nArchitecture: amd64\nVersion: 1\nDescription: first\n\nPackage: b\nStatus: install ok installed\nArchitecture: amd64\nVersion: 2\n\n"
        same = "Package: b\nVersion: 2\nArchitecture: amd64\nStatus: install ok installed\nInstalled-Size: 9\n\nPackage: a\nDescription: another text\nVersion: 1\nArchitecture: amd64\nStatus: install ok installed\n\n"
        newer = base.replace("Version: 2", "Version: 3")
        first = key(base)
        out.append(("leg deps: the key is a sha256 that names the image: the same state is the same key whatever the order of the stanzas, their descriptions or sizes, a version or a status "
                    "that moved, a package asked for more, or another architecture is another key",
                    first is not None and key(base, name="k2") == first and key(same, name="k3") == first and key(newer, name="k4") not in (None, first)
                    and key(base.replace("install ok installed", "deinstall ok config-files", 1), name="k5") not in (None, first)
                    and key(base, "msitools", name="k6") not in (None, first) and key(base, "msitools", name="k7") == key(base, "msitools", name="k8")
                    and key(base.replace("amd64", "i386", 1), name="k9") not in (None, first)))
        # --- fetch: a file that is not the pinned one, a first address down, no address from the API ---------------------------------------------
        header = ["set -euo pipefail", "FETCH_PAUSE=0", 'die() { echo "leg_toolchain: ERROR: $*" >&2; exit 1; }', fetch]
        bad = tmp / "asset.tar"
        bad.write_bytes(b"not the asset")
        done = run_bash("\n".join(header + ['fetch "file://%s" "%s" "%s/got.tar"' % (bad.as_posix(), "0" * 64, tmp.as_posix())]))
        out.append(("leg tools: a file that is not the pinned one stops the script, by name, after three rounds", done.returncode != 0 and "does not match its sha256" in done.stderr
                    and done.stderr.count("(round ") == 3))
        good = tmp / "good.tar"
        good.write_bytes(b"the asset")
        digest = hashlib.sha256(b"the asset").hexdigest()
        done = run_bash("\n".join(header + ['fetch "file://%s/missing.tar" "%s" "%s/got2.tar" "file://%s"' % (tmp.as_posix(), digest, tmp.as_posix(), good.as_posix()),
                                            'cat "%s/got2.tar"' % tmp.as_posix()]))
        out.append(("leg tools: the first address down, the second serving the file: the script goes on with it, after one failure",
                    done.returncode == 0 and done.stdout == "the asset" and done.stderr.count("(round 1)") == 1))
        done = run_bash("\n".join(header + ['fetch "" "%s" "%s/got3.tar" "file://%s"' % (digest, tmp.as_posix(), good.as_posix()), 'cat "%s/got3.tar"' % tmp.as_posix()]))
        out.append(("leg tools: no address from the API: the direct address alone serves the file in round 1, nothing failed on the way",
                    done.returncode == 0 and done.stdout == "the asset" and "round" not in done.stderr))
        # --- asset_api_url with curl faked -------------------------------------------------------------------------------------------------------
        asset_api_url = function(tools, "asset_api_url")
        release = json.dumps({"name": "v1", "id": 5, "assets": [
            {"id": 11, "name": "x-1.tar.sha256", "url": "https://api.github.com/repos/o/r/releases/assets/11"},
            {"id": 12, "name": "x-1.tar", "url": "https://api.github.com/repos/o/r/releases/assets/12"},
            {"id": 13, "name": "other.tar", "url": "https://elsewhere.example/releases/assets/13"}]})
        (tmp / "release.json").write_text(release)
        asked_file = (tmp / "asked-curl").as_posix()
        show = 'cat "%s/release.json"' % tmp.as_posix()
        derived = {}
        for case, (curl_body, file_name) in {"found": (show, "x-1.tar"), "no such file": (show, "y.tar"), "not the API's address": (show, "other.tar"),
                                             "API down": ("return 22", "x-1.tar"), "not json": ("echo '<html>'", "x-1.tar")}.items():
            derived[case] = run_bash("\n".join(["set -euo pipefail", 'curl() { echo "$*" > "%s"; %s; }' % (asked_file, curl_body), asset_api_url,
                                                'U="$(asset_api_url o/r v1 %s)"' % file_name, 'echo "[$U]"']))
        request = Path(asked_file).read_text()
        out.append(("leg tools: asset_api_url asks the API for the release by its tag and returns the address of the file of that exact name (%s)" % derived["found"].stdout.strip(),
                    derived["found"].returncode == 0 and derived["found"].stdout.strip() == "[https://api.github.com/repos/o/r/releases/assets/12]"
                    and "https://api.github.com/repos/o/r/releases/tags/v1" in request and "Authorization" not in request))
        out.append(("leg tools: asset_api_url says nothing, and the script goes on, when the API is down, answers something else, has no such file or names a foreign address",
                    all(derived[case].returncode == 0 and derived[case].stdout.strip() == "[]" for case in ("no such file", "not the API's address", "API down", "not json"))))
        # --- apt_install with apt, dpkg and the rest faked ----------------------------------------------------------------------------------------
        apt_install = function(apt, "apt_install")
        refusal = ["Reading package lists...", "Some packages could not be installed.", "The following packages have unmet dependencies:",
                   " libpam-systemd : Depends: systemd (= 255.4-1ubuntu8.18) but 255.4-1ubuntu8.19 is to be installed",
                   "E: Unable to correct problems, you have held broken packages."]
        fakes = ["apt-get() {", '  echo "$*" >> "$APT_CALLS"',
                 '  case " $* " in *" -s "*) echo "Investigating (0) libpam-systemd:amd64 < none -> 255.4-1ubuntu8.18 @un puN Ib >"; return 100;; esac',
                 '  if [ "$APT_ANSWER" = 0 ]; then return 0; fi',
                 "  printf '%s\\n' " + " ".join(shlex.quote(line) for line in refusal) + "; return 100", "}",
                 'dpkg-query() { echo "dpkg-query $*"; }', 'apt-cache() { echo "apt-cache $*"; }', "apt-mark() { :; }", "systemctl() { echo inactive; }"]
        said, calls = {}, {}
        for answer in ("100", "0"):
            log = tmp / ("calls-%s" % answer)
            script = "\n".join(["set -euo pipefail", "APT_ANSWER=%s" % answer, "APT_CALLS=%s" % shlex.quote(log.as_posix()), "SUDO=", "INSTALL_OPTS=(-o A=b)"]
                               + fakes + [apt_install, "apt_install git curl", "echo went-on"])
            said[answer] = run_bash(script)
            calls[answer] = log.read_text().splitlines() if log.exists() else []
        refused, fine = said["100"], said["0"]
        out.append(("leg deps: the install never goes down: the closure holds the versions of this image's day, so no --allow-downgrades and no pin (%s)" % calls["0"],
                    len(calls["0"]) == 1 and " install " in " " + calls["0"][0] and "--allow-downgrades" not in calls["0"][0].split() and calls["0"][0].endswith(" git curl")
                    and all("--allow-downgrades" not in c for c in calls["100"])))
        out.append(("leg deps: apt refuses the closure: the script says the unmet dependency, the solver's account, the version of each package apt named installed and in the closure, and exits "
                    "with apt's code, its E: line last (%d: %s)" % (refused.returncode, refused.stderr.strip()[-300:]),
                    refused.returncode == 100 and "went-on" not in refused.stdout
                    and " libpam-systemd : Depends: systemd (= 255.4-1ubuntu8.18) but 255.4-1ubuntu8.19 is to be installed" in refused.stderr
                    and "Investigating (0) libpam-systemd" in refused.stderr
                    and re.search(r"^dpkg-query -W .* libpam-systemd systemd$", refused.stderr, re.M) is not None
                    and re.search(r"^apt-cache policy libpam-systemd systemd$", refused.stderr, re.M) is not None
                    and refused.stderr.rstrip().endswith("E: Unable to correct problems, you have held broken packages.")))
        out.append(("leg deps: an install that works says nothing and the script goes on (%d)" % fine.returncode, fine.returncode == 0 and fine.stdout == "went-on\n" and fine.stderr == ""))
        # --- CPython into the tool cache --------------------------------------------------------------------------------------------------------
        section = function(tools, "install_cpython")
        tool_cache, release_id, name = tmp / "hostedtoolcache", "3.11.18-9", "python-3.11.18-linux-24.04-x64.tar.gz"
        src = tmp / "tarball"
        (src / "bin").mkdir(parents=True)
        (src / "lib").mkdir()
        (src / "bin" / "python3.11").write_text("#!/bin/sh\necho Python 3.11.18\n", newline="\n")
        (src / "bin" / "python3.11").chmod(0o755)
        (src / "setup.sh").write_text("echo the tarball's own installer, which runs pip\n", newline="\n")
        (tmp / "served" / release_id).mkdir(parents=True)
        subprocess.run(["tar", "-czf", str(tmp / "served" / release_id / name), "-C", str(src), "."], check=True)
        pinned = hashlib.sha256((tmp / "served" / release_id / name).read_bytes()).hexdigest()
        body = section.replace('"https://github.com/actions/python-versions/releases/download/$release/$file"', '"file://%s/$release/$file"' % (tmp / "served").as_posix())
        head = "\n".join(["set -euo pipefail", "FETCH_PAUSE=0", "RUNNER_TOOL_CACHE=%s" % tool_cache.as_posix(), 'WORK="%s"' % tmp.as_posix(),
                          'die() { echo "leg_toolchain: ERROR: $*" >&2; exit 1; }', fetch, "asset_api_url() { :; }",
                          'own_dir() { mkdir -p "$1"; }', 'TOOL_CACHE="$RUNNER_TOOL_CACHE"', body])

        def install_cpython(*arguments):
            return run_bash(head + "\n" + "\n".join(arguments))
        root = tool_cache / "Python" / "3.11.18"
        done = install_cpython("install_cpython 3.11.18 9 %s" % pinned)
        x64 = root / "x64"
        out.append(("leg tools: the CPython tarball is fetched by its pin and unpacked into Python/<version>/x64 of the tool cache, the folders and links setup.sh makes are there, the marker "
                    "beside it, and setup.sh (which would run pip) is gone (%s)" % (done.stderr.strip()[-200:] or done.returncode),
                    done.returncode == 0 and (root / "x64.complete").is_file() and (x64 / "bin" / "python3.11").is_file() and not (x64 / "setup.sh").exists()
                    and (x64 / "python").is_symlink() and os.readlink(x64 / "python") == "./bin/python3.11"
                    and (x64 / "bin" / "python").is_symlink() and os.readlink(x64 / "bin" / "python") == "python3.11"
                    and os.readlink(x64 / "bin" / "python311") == "python3.11" and (x64 / "lib").is_dir()))
        subprocess.run(["rm", "-rf", str(tmp / "served")], check=True)
        again = install_cpython("install_cpython 3.11.18 9 %s" % pinned)
        out.append(("leg tools: a version already complete is left as it is, with nothing fetched (the files are gone from the server, and the run is green)",
                    again.returncode == 0 and (root / "x64.complete").is_file() and "failed" not in again.stderr))
        wrong = install_cpython("install_cpython 3.11.19 9 %s" % ("0" * 64))
        out.append(("leg tools: a tarball that does not match its sha256 stops the script by name and leaves no marker for that version",
                    wrong.returncode != 0 and "does not match its sha256" in wrong.stderr and not (tool_cache / "Python" / "3.11.19" / "x64.complete").exists()))
        # --- the memory ceiling, with systemctl, systemd-run and runuser faked -------------------------------------------------------------------
        (tmp / "fakebin").mkdir()
        for tool, body in (("systemctl", 'echo "systemctl $*" >> "$LEG_LOG"\n'),
                           ("systemd-run", 'echo "systemd-run $*" >> "$LEG_LOG"\nwhile [ "$1" != -- ]; do shift; done; shift\nexec "$@"\n'),
                           ("runuser", 'echo "runuser $*" >> "$LEG_LOG"\nwhile [ "$1" != -- ]; do shift; done; shift\nexec "$@"\n')):
            (tmp / "fakebin" / tool).write_text("#!/bin/sh\n" + body, newline="\n")
            (tmp / "fakebin" / tool).chmod(0o755)
        (tmp / "meminfo").write_text("MemTotal:       123456789 kB\nMemFree: 1 kB\n", encoding="utf-8")
        unit_dir = tmp / "units"
        env = dict(os.environ, PATH="%s:%s" % ((tmp / "fakebin").as_posix(), os.environ["PATH"]), LEG_LOG=(tmp / "log").as_posix(), LEG_MEMINFO=(tmp / "meminfo").as_posix(),
                   LEG_SYSTEMD_DIR=unit_dir.as_posix(), LEG_SUDO="")
        done = subprocess.run(["bash", str(MEMCAP), "set"], capture_output=True, text=True, env=env)
        dropin = unit_dir / "leg-build.slice.d" / "50-ceiling.conf"
        ceiling = 123456789 // 1024 - 4096
        out.append(("leg memory: `set` writes the slice's ceiling as the RAM less 4 GiB, in MB, with no swap, reloads systemd, and says it (%s)" % (done.stderr.strip()[-200:] or done.stdout.strip()),
                    done.returncode == 0 and dropin.read_text() == "[Slice]\nMemoryMax=%dM\nMemorySwapMax=0\n" % ceiling
                    and "systemctl daemon-reload" in (tmp / "log").read_text() and "MemoryMax=%dM" % ceiling in done.stdout))
        (tmp / "log").write_text("")
        done = subprocess.run(["bash", str(MEMCAP), "run", "--", "sh", "-c", 'echo "[$MARK] [$HOME] [$PATH]"'], capture_output=True, text=True,
                              env=dict(env, MARK="kept", HOME="/home/someone"))
        logged = (tmp / "log").read_text()
        ok = (done.returncode == 0 and done.stdout.startswith("[kept] [/home/someone] [%s" % (tmp / "fakebin").as_posix())
              and "systemd-run --scope --quiet --collect --slice=leg-build.slice --" in logged and "runuser -u %s --" % subprocess.run(["id", "-un"], capture_output=True, text=True).stdout.strip() in logged)
        out.append(("leg memory: `run` runs the command in a scope of the slice, as the same user, with its environment, HOME and PATH handed on"
                    + ("" if ok else " (%s)" % (done.stderr.strip()[-200:] or done.stdout.strip()[:80])), ok))
        done = subprocess.run(["bash", str(MEMCAP), "run", "--", "sh", "-c", "exit 7"], capture_output=True, text=True, env=env)
        out.append(("leg memory: the command's exit code is the step's", done.returncode == 7))
        done = subprocess.run(["bash", str(MEMCAP), "run", "--", "true"], capture_output=True, text=True, env=dict(env, LEG_SYSTEMD_DIR=(tmp / "none").as_posix()))
        ok = done.returncode != 0 and "the ceiling is not set" in done.stderr
        out.append(("leg memory: a ceiling that was not set stops the step by name and runs nothing"
                    + ("" if ok else " (%s)" % done.stderr.strip()[-120:]), ok))
        (tmp / "small").write_text("MemTotal: 4000000 kB\n", encoding="utf-8")
        done = subprocess.run(["bash", str(MEMCAP), "set"], capture_output=True, text=True, env=dict(env, LEG_MEMINFO=(tmp / "small").as_posix(), LEG_SYSTEMD_DIR=(tmp / "u2").as_posix()))
        out.append(("leg memory: a machine with less than 4 GiB plus 1 GB for the build is a red that says how much it has, and writes no ceiling",
                    done.returncode != 0 and "this machine has" in done.stderr and not (tmp / "u2").exists()))
        # --- leg_shell: the step's script as GitHub's bash runs it, under the ceiling ------------------------------------------------------------
        (tmp / "step-red.sh").write_text("false\necho after-the-error\n", newline="\n")
        (tmp / "step-ok.sh").write_text('echo "ran $0 with $#"\n', newline="\n")
        red = subprocess.run(["bash", str(SHELL), str(tmp / "step-red.sh")], capture_output=True, text=True, env=env)
        ok = subprocess.run(["bash", str(SHELL), str(tmp / "step-ok.sh")], capture_output=True, text=True, env=env)
        none = subprocess.run(["bash", str(SHELL)], capture_output=True, text=True, env=env)
        out.append(("leg memory: the shell runs the step's script under the ceiling, stops at its first error as a bash step does, and wants exactly one script",
                    ok.returncode == 0 and ok.stdout.strip() == "ran %s with 0" % (tmp / "step-ok.sh").as_posix() and red.returncode == 1 and "after-the-error" not in red.stdout
                    and none.returncode == 2))
    return out


def apt_cases() -> list:
    """The resolver run for real, over a small archive served on this machine, against the image of a provider's newer revision; and over fake configuration files. Linux only."""
    out = []
    apt = text(APT)
    deb822 = (
        "# the hosted image\n"
        "Types: deb-src\nURIs: http://src.example/ubuntu/\nSuites: noble noble-updates noble-security\nComponents: main\n\n"
        "Types: deb\nURIs: http://off.example/ubuntu/\nSuites: noble\nEnabled: no\nComponents: main\n\n"
        "Types: deb\nURIs: mirror+file:/etc/apt/apt-mirrors.txt\nSuites: noble noble-updates noble-backports\n"
        "Components: main restricted universe multiverse\nSigned-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg\n\n"
        "Types: deb\nURIs: http://security.example/ubuntu/\nSuites:\n noble-security\nComponents: main\n")
    oneline = (
        "# deb http://commented.example/ubuntu noble main\n"
        "deb-src http://src.example/ubuntu noble main\n"
        "deb [arch=amd64 signed-by=/k.gpg] http://mirror.example/ubuntu/ noble main restricted\n"
        "deb http://mirror.example/ubuntu noble-updates main\n"
        "deb http://security.example/ubuntu noble-security main\n"
        "deb http://mirror.example/ubuntu noble-backports main\n")
    pockets = ("noble", "noble-updates", "noble-security")
    mirror = "mirror+file:/etc/apt/apt-mirrors.txt"

    def run(tmp, name, files, apt_body="exit 0", env_extra=None, sources=None):
        """The resolver with LEG_APT_SOURCES at the given files; returns the process, the sources list apt-get was given ('' if it never ran) and the MANIFEST."""
        tmp = tmp / name
        (tmp / "bin").mkdir(parents=True)
        (tmp / "conf").mkdir()
        fake = tmp / "bin" / "apt-get"
        fake.write_text('#!/bin/sh\necho "$*" >> "$CAP.argv"\nfor a in "$@"; do case "$a" in Dir::Etc::sourcelist=*) cp "${a#*=}" "$CAP";; esac; done\n%s\n' % apt_body, newline="\n")
        fake.chmod(0o755)
        for file_name, body in files.items():
            (tmp / "conf" / file_name).write_text(body, encoding="utf-8", newline="\n")
        (tmp / "status").write_text("Package: base\nStatus: install ok installed\nArchitecture: amd64\nVersion: 1\n\n", encoding="utf-8")
        env = {k: v for k, v in os.environ.items() if k != "LEG_APT_ARCHIVE"}
        env.update(PATH="%s:%s" % ((tmp / "bin").as_posix(), os.environ["PATH"]), CAP=(tmp / "cap").as_posix(), LEG_APT_STATUS=(tmp / "status").as_posix(),
                   LEG_APT_PACKAGES="curl", LEG_APT_SOURCE_OPTIONS="trusted=yes", LEG_APT_TRIES="1", LANG="C",
                   LEG_APT_SOURCES=sources if sources is not None else (tmp / "conf").as_posix())
        env.update(env_extra or {})
        done = subprocess.run(["bash", str(APT), "resolve", (tmp / "out").as_posix()], capture_output=True, text=True, env=env)
        cap = (tmp / "cap").read_text(encoding="utf-8") if (tmp / "cap").is_file() else ""
        manifest = (tmp / "out" / "MANIFEST").read_text(encoding="utf-8") if (tmp / "out" / "MANIFEST").is_file() else ""
        return done, cap, manifest

    def line(uri, pocket):
        return "deb [trusted=yes] %s %s main restricted universe multiverse" % (uri, pocket)

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        done, cap, manifest = run(tmp, "d822", {"ubuntu.sources": deb822})
        want = [line(mirror, "noble"), line(mirror, "noble-updates"), line("http://security.example/ubuntu", "noble-security")]
        out.append(("leg deps, sources: a deb822 configuration (the image's ubuntu.sources) gives each pocket its own URI as declared, the mirror+file one for noble and noble-updates, the security "
                    "stanza's for noble-security, trailing slash dropped, a deb-src, a disabled stanza and backports ignored (%s)" % (done.stderr.strip()[-200:] or cap.splitlines()),
                    done.returncode == 0 and cap.splitlines() == want))
        argv = (tmp / "d822" / "cap.argv").read_text(encoding="utf-8").splitlines() if (tmp / "d822" / "cap.argv").is_file() else []
        out.append(("leg deps, sources: every apt-get call of the resolver (the indexes and the download) carries Acquire::ForceIPv4=true (%d calls)" % len(argv),
                    len(argv) >= 2 and all(" -o Acquire::ForceIPv4=true" in call for call in argv) and any(" update" in call for call in argv) and any(" install " in call for call in argv)))
        out.append(("leg deps, sources: the log and the MANIFEST name the archives used, one each",
                    "from %s http://security.example/ubuntu," % mirror in done.stdout and "archive %s http://security.example/ubuntu\n" % mirror in manifest))
        done, cap, _ = run(tmp, "oneline", {"sources.list": oneline})
        want = [line("http://mirror.example/ubuntu", "noble"), line("http://mirror.example/ubuntu", "noble-updates"), line("http://security.example/ubuntu", "noble-security")]
        out.append(("leg deps, sources: a one-line configuration (sources.list) is read the same way, its [options] dropped, comments, deb-src and backports ignored (%s)"
                    % (done.stderr.strip()[-200:] or cap.splitlines()), done.returncode == 0 and cap.splitlines() == want))
        done, cap, _ = run(tmp, "both", {"a.sources": "Types: deb\nURIs: http://one.example/ubuntu\nSuites: noble\n",
                                         "b.sources": "Types: deb\nURIs: http://two.example/ubuntu\nSuites: noble noble-updates\n",
                                         "c.list": "deb http://three.example/ubuntu noble-security main\n"})
        uris = [entry.split()[2] for entry in cap.splitlines()]
        out.append(("leg deps, sources: a folder is read as files, *.sources then *.list, the first entry for a pocket wins and a pocket another file names is taken from there (%s)"
                    % (done.stderr.strip()[-200:] or uris),
                    done.returncode == 0 and uris == ["http://one.example/ubuntu", "http://two.example/ubuntu", "http://three.example/ubuntu"]))
        gone = (tmp / "absent" / "nowhere.sources").as_posix() + " " + (tmp / "absent" / "nowhere.list").as_posix()
        done, cap, _ = run(tmp, "absent", {}, sources=gone)
        ok = (done.returncode != 0 and "no apt configuration to take the archive from" in done.stderr and "nowhere.sources" in done.stderr and "nowhere.list" in done.stderr
              and cap == "" and "ubuntu.com" not in done.stdout + done.stderr and "packages from" not in done.stdout)
        out.append(("leg deps, sources: configuration that cannot be read is a red naming what was looked for, with no archive taken from anywhere else and apt never run"
                    + ("" if ok else " (%s)" % done.stderr.strip()[-250:]), ok))
        done, cap, _ = run(tmp, "nosecurity", {"ubuntu.sources": deb822.replace("noble-security", "noble-other")})
        ok = done.returncode != 0 and "no enabled deb entry for the pocket(s) noble-security" in done.stderr and "ubuntu.sources" in done.stderr and cap == ""
        out.append(("leg deps, sources: a pocket that no enabled deb entry names is a red naming the pocket and the files, with apt never run"
                    + ("" if ok else " (%s)" % done.stderr.strip()[-250:]), ok))
        done, cap, manifest = run(tmp, "override", {"ubuntu.sources": deb822}, env_extra={"LEG_APT_ARCHIVE": "file:/srv/archive"})
        out.append(("leg deps, sources: LEG_APT_ARCHIVE stays an explicit override, one archive for the three pockets, the configuration not read (%s)" % (done.stderr.strip()[-200:] or cap.splitlines()),
                    done.returncode == 0 and cap.splitlines() == [line("file:/srv/archive", p) for p in pockets] and "archive file:/srv/archive\n" in manifest))
        done, cap, _ = run(tmp, "down", {"ubuntu.sources": deb822}, apt_body="exit 100")
        ok = done.returncode != 0 and "the indexes of %s http://security.example/ubuntu did not download in 1 tries" % mirror in done.stderr
        out.append(("leg deps, sources: indexes that do not download are a red that names the archive it used"
                    + ("" if ok else " (%s)" % done.stderr.strip()[-250:]), ok))
        done, cap, _ = run(tmp, "slow", {"ubuntu.sources": deb822}, apt_body="exec sleep 20", env_extra={"LEG_APT_DEADLINE_S": "2"})
        out.append(("leg deps, sources: an archive that does not answer inside the deadline is a red that names it, from the script and not from the step's time limit (%s)" % done.stderr.strip()[-250:],
                    done.returncode != 0 and "%s http://security.example/ubuntu did not answer in time" % mirror in done.stderr))
        hang = "\n".join(['case " $* " in *" install "*)',
                          '  echo "Get:1 http://pkg.example/ubuntu noble/main libfirst amd64 1.0 [10 kB]"',
                          '  echo "Get:2 http://pkg.example/ubuntu noble/main libsecond amd64 2.0 [20 kB]"',
                          '  for a in "$@"; do case "$a" in Dir::Cache::archives=*) : > "${a#*=}/partial/libsecond_2.0_amd64.deb";; esac; done',
                          '  exec sleep 60;;', 'esac'])
        done, cap, _ = run(tmp, "hang", {"ubuntu.sources": deb822}, apt_body=hang, env_extra={"LEG_APT_DEADLINE_S": "3"})
        err = done.stderr
        out.append(("leg deps, sources: a download that does not finish inside the deadline is a red on the console, not in the log: the tail of apt's log, the Get: lines, the partly downloaded .deb "
                    "and then the line naming the archive and the deadline (%s)" % err.strip()[-300:],
                    done.returncode != 0 and "%s http://security.example/ubuntu did not answer in time" % mirror in err
                    and "Get:2 http://pkg.example/ubuntu noble/main libsecond amd64 2.0" in err and "libsecond_2.0_amd64.deb" in err
                    and err.index("Get:2 http://pkg.example") < err.index("did not answer in time") and "in 3 s" in err))
    return out


def real_apt_cases() -> list:
    """The closure against a real apt: the resolver run for real over a small archive (served over HTTP on this machine), and apt's own simulation of the install on the image's status. Linux
    only, and what it needs (apt-get, dpkg-deb, an indexer) must be there: on Linux a missing tool is a failure, not a skip."""
    import shutil
    out = []
    missing = [tool for tool in ("apt-get", "dpkg-deb", "bash") if shutil.which(tool) is None]
    if shutil.which("dpkg-scanpackages") is None and shutil.which("apt-ftparchive") is None:
        missing.append("dpkg-scanpackages or apt-ftparchive")
    out.append(("leg deps, apt: what the cases need is on this machine (missing: %s)" % (", ".join(missing) or "nothing"), not missing))
    if missing:
        return out
    import functools
    import gzip
    import http.server
    import threading
    import time
    from email.utils import formatdate
    old, new, fixed = "255.4-1ubuntu8.18", "255.4-1ubuntu8.19", "3.24.41-4ubuntu1.3"
    arch = subprocess.run(["dpkg", "--print-architecture"], capture_output=True, text=True, check=True).stdout.strip()
    # (package, version, Depends): the chain libgtk-3-0t64 -> libgtk-3-common -> dconf-gsettings-backend -> dconf-service -> dbus-user-session -> libpam-systemd -> systemd, as Ubuntu's;
    # the systemd family at 8.18 in noble and at 8.19 in noble-updates.
    chain = [("libgtk-3-0t64", fixed, "libgtk-3-common"), ("libgtk-3-common", fixed, "dconf-gsettings-backend"),
             ("dconf-gsettings-backend", "0.40.0-4build2", "dconf-service"), ("dconf-service", "0.40.0-4build2", "dbus-user-session"),
             ("dbus-user-session", "1.14.10-4ubuntu4.1", "libpam-systemd")]
    family = [("libpam-systemd", "systemd (= %s)", "optional"), ("systemd", "libsystemd0 (= %s)", "important"), ("libsystemd-shared", "", "optional"), ("libsystemd0", "", "required")]
    rows = [(p, v, "noble", "Depends: " + d, "optional") for p, v, d in chain]
    for version, pocket in ((old, "noble"), (new, "noble-updates")):
        for package, depends, priority in family:
            line = ("Depends: " + depends % version) if "%s" in depends else ""
            if package == "systemd":
                line = "Pre-Depends: libsystemd-shared (= %s)\n%s" % (version, line)
            rows.append((package, version, pocket, line, priority))
    rows.append(("systemd-sysv", new, "noble-updates", "Depends: systemd (= %s)" % new, "important"))

    def stanza(package, version, depends, priority):
        return ("Package: %s\nVersion: %s\nArchitecture: %s\nPriority: %s\nMaintainer: ci <ci@example.invalid>\n%s%sDescription: fixture\n"
                % (package, version, arch, priority, depends, "\n" if depends else ""))

    def image(version):
        """The image of the provider's newer revision: systemd and its siblings at `version` installed, libpam-systemd not there. As dpkg writes it."""
        return "\n".join("Package: %s\nStatus: install ok installed\nPriority: %s\nArchitecture: %s\nVersion: %s\n%sDescription: fixture\n" % (p, prio, arch, version, extra)
                         for p, prio, extra in (("libsystemd0", "required", ""), ("libsystemd-shared", "optional", ""),
                                                ("systemd", "important", "Pre-Depends: libsystemd-shared (= %s)\nDepends: libsystemd0 (= %s)\n" % (version, version)),
                                                ("systemd-sysv", "important", "Depends: systemd (= %s)\n" % version)))

    def simulate(tmp, name, status, source, packages, *flags):
        """apt-get -s install, on directories of its own, over `source` alone and `status` as the installed state: (update's code, the install's)."""
        work = Path(tmp) / name
        for d in ("lists", "cache", "sources.list.d", "preferences.d"):
            (work / d).mkdir(parents=True)
        (work / "status").write_text(status, encoding="utf-8")
        (work / "preferences").write_text("", encoding="utf-8")
        (work / "sources.list").write_text(source + "\n", encoding="utf-8")
        options = ["-o", "Debug::NoLocking=1", "-o", "Dir::State::status=%s" % (work / "status"), "-o", "Dir::State::lists=%s" % (work / "lists"),
                   "-o", "Dir::State::extended_states=%s" % (work / "extended_states"), "-o", "Dir::Cache=%s" % (work / "cache"),
                   "-o", "Dir::Cache::pkgcache=", "-o", "Dir::Cache::srcpkgcache=", "-o", "Dir::Etc::sourcelist=%s" % (work / "sources.list"),
                   "-o", "Dir::Etc::sourceparts=%s" % (work / "sources.list.d"), "-o", "Dir::Etc::preferences=%s" % (work / "preferences"),
                   "-o", "Dir::Etc::preferencesparts=%s" % (work / "preferences.d"), "-o", "APT::Sandbox::User=root", "-o", "Acquire::Languages=none"]
        env = dict(os.environ, LANG="C", LC_ALL="C")
        update = subprocess.run(["apt-get", "-q", *options, "-o", "APT::Update::Error-Mode=any", "update"], capture_output=True, text=True, env=env)
        done = subprocess.run(["apt-get", "-q", *options, "-s", "install", "-y", "--no-install-recommends", "--no-remove", *flags, *packages],
                              capture_output=True, text=True, env=env)
        return update, done

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        site = tmp / "archive"
        pool = site / "pool"
        pool.mkdir(parents=True)
        built = {}
        for package, version, pocket, depends, priority in rows:
            staging = tmp / "stage" / ("%s_%s" % (package, version))
            (staging / "DEBIAN").mkdir(parents=True)
            (staging / "DEBIAN" / "control").write_text(stanza(package, version, depends, priority), encoding="utf-8", newline="\n")
            deb = pool / ("%s_%s_%s.deb" % (package, version, arch))
            subprocess.run(["dpkg-deb", "-Zgzip", "--build", "--root-owner-group", str(staging), str(deb)], check=True, capture_output=True)
            data = deb.read_bytes()
            built[(package, version)] = stanza(package, version, depends, priority) + "Filename: %s\nSize: %d\nSHA256: %s\n" % ("%s", len(data), hashlib.sha256(data).hexdigest()), deb.name
        # Ubuntu's layout, unsigned, one index per pocket and component, for the resolver's own source lines (trusted=yes stands for the keyring).
        date = formatdate(time.time() - 3600, usegmt=True)
        for pocket in ("noble", "noble-updates", "noble-security"):
            hashes = []
            for component in ("main", "restricted", "universe", "multiverse"):
                directory = site / "dists" / pocket / component / ("binary-%s" % arch)
                directory.mkdir(parents=True)
                body = "".join(built[(p, v)][0] % ("pool/" + built[(p, v)][1]) + "\n" for p, v, where, _, _ in rows if where == pocket and component == "main")
                (directory / "Packages").write_text(body, encoding="utf-8", newline="\n")
                (directory / "Packages.gz").write_bytes(gzip.compress(body.encode(), mtime=0))
                for suffix in ("", ".gz"):
                    raw = (directory / ("Packages" + suffix)).read_bytes()
                    hashes.append(" %s %d %s/binary-%s/Packages%s" % (hashlib.sha256(raw).hexdigest(), len(raw), component, arch, suffix))
            (site / "dists" / pocket / "Release").write_text(
                "Origin: fixture\nLabel: fixture\nSuite: %s\nCodename: %s\nDate: %s\nArchitectures: %s\nComponents: main restricted universe multiverse\nSHA256:\n%s\n"
                % (pocket, pocket, date, arch, "\n".join(hashes)), encoding="utf-8", newline="\n")
        # The closure resolved once, as if nothing were installed, so every package of the chain at 8.18, as a flat index apt reads from disk.
        old_repo = tmp / "old"
        old_repo.mkdir()
        old_rows = [(p, v) for p, v, where, _, _ in rows if where == "noble"]
        (old_repo / "Packages").write_text("".join(built[r][0] % ("./" + built[r][1]) + "\n" for r in old_rows), encoding="utf-8", newline="\n")
        flat_old = "deb [trusted=yes] file:%s ./" % old_repo
        root = "libgtk-3-0t64"
        update, done = simulate(tmp, "old", image(new), flat_old, [root], "--allow-downgrades")
        out.append(("leg deps, apt: a closure fixed once, on the newer image (systemd %s installed, the fixed archive's libpam-systemd asking for %s) fails with the production line: "
                    "libpam-systemd : Depends: systemd (= %s) but %s is to be installed (%s)" % (new, old, old, new, (done.stdout + done.stderr).strip().splitlines()[-1:] or update.stderr[-200:]),
                    update.returncode == 0 and done.returncode != 0 and ("libpam-systemd : Depends: systemd (= %s) but %s is to be installed" % (old, new)) in done.stdout + done.stderr))
        update, done = simulate(tmp, "old-same", image(old), flat_old, [root], "--allow-downgrades")
        out.append(("leg deps, apt: the same fixed archive on the image it was resolved for (systemd %s installed) installs: the one thing that fails a closure fixed once is the image having moved (%s)"
                    % (old, (done.stdout + done.stderr).strip().splitlines()[-1:]), update.returncode == 0 and done.returncode == 0))

        class Quiet(http.server.SimpleHTTPRequestHandler):
            def log_message(self, *args):
                pass
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=str(site)))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            status = tmp / "dpkg-status"
            status.write_text(image(new), encoding="utf-8")
            closure = tmp / "closure"
            env = dict(os.environ, LEG_APT_ARCHIVE="http://127.0.0.1:%d" % server.server_address[1], LEG_APT_SOURCE_OPTIONS="trusted=yes", LEG_APT_STATUS=str(status),
                       LEG_APT_PACKAGES=root, LEG_APT_TRIES="1", LANG="C")
            resolved = subprocess.run(["bash", str(APT), "resolve", str(closure)], capture_output=True, text=True, env=env)
        finally:
            server.shutdown()
            server.server_close()
        index = (closure / "Packages").read_text(encoding="utf-8") if (closure / "Packages").is_file() else ""
        found = re.findall(r"^Package: (.*)\nVersion: (.*)$", index, re.M)
        out.append(("leg deps, apt: the resolver, run against the newer image and an archive holding both revisions, picks libpam-systemd %s and the rest of the chain, and no %s of anything (%s)"
                    % (new, old, resolved.stderr.strip()[-300:] or found),
                    resolved.returncode == 0 and ("libpam-systemd", new) in found and not any(v == old for _, v in found)
                    and {p for p, _ in found} == {p for p, _, _ in chain} | {"libpam-systemd"}))
        files = sorted(p.name for p in closure.glob("*.deb"))
        out.append(("leg deps, apt: it keeps what the image lacks and nothing it has: the systemd family already installed is not downloaded, and the .debs are the index's",
                    files == sorted("%s_%s_%s.deb" % (p, v, arch) for p, v in found) and not any(f.startswith(("systemd", "libsystemd")) for f in files)))
        manifest = (closure / "MANIFEST").read_text(encoding="utf-8") if (closure / "MANIFEST").is_file() else ""
        out.append(("leg deps, apt: its MANIFEST names the archive, the packages asked for and every package with its version, and the time",
                    manifest.startswith("resolved 20") and "archive http://127.0.0.1:" in manifest and "packages %s" % root in manifest and "libpam-systemd %s" % new in manifest and "status " in manifest))
        out.append(("leg deps, apt: it says the MB and the seconds of the download", re.search(r"\d+ files, \d+ MB, downloaded in \d+ s", resolved.stdout) is not None))
        update, done = simulate(tmp, "new", image(new), "deb [trusted=yes] file:%s ./" % closure, [root])
        planned = done.stdout
        out.append(("leg deps, apt: apt's own simulation of the install from the resolved closure on the newer image succeeds, installs libpam-systemd %s, removes nothing and goes down nowhere, "
                    "with no --allow-downgrades (%s)" % (new, (planned + done.stderr).strip().splitlines()[-1:]),
                    update.returncode == 0 and done.returncode == 0 and re.search(r"^Inst libpam-systemd \(%s " % re.escape(new), planned, re.M) is not None
                    and "Remv" not in planned and all(("Inst %s " % p) in planned for p, _, _ in chain)))
    return out


# Under `pipefail` a reader that leaves early (`grep -q`, `grep -m`, `head`) kills the command still writing into it with SIGPIPE: a success read as a failure, at
# random (a real package read as none by `apt-cache show | grep -qx`). `echo` and `printf` in front are one write, and `|| true` throws the status away.
EARLY = re.compile(r"(?<!\|)\|(?!\|)\s*(?:sudo\s+)?(?:head\b|grep\s+(?:-\S+\s+)*?(?:-[a-zA-Z]*[qm]|--quiet|--max-count))")


def early_readers(script: str) -> list:
    """The lines that pipe into a reader that leaves early and can fail for it."""
    bad = []
    for line in re.sub(r"\\\n\s*", " ", script).split("\n"):
        code = line.strip()
        found = EARLY.search(code)
        if not found or code.startswith("#") or re.search(r"\|\|\s*true\s*$", code):
            continue
        command = re.split(r"&&|\|\||;|\$\(|\bif\b|\bwhile\b", code[:found.start()])[-1].strip().lstrip("! ")
        if not (re.match(r"(?:echo|printf)\b", command) and "|" not in command):
            bad.append(code)
    return bad


def pipefail_cases() -> list:
    # Every shell script of scripts/ and every workflow, whole: a step with no pipefail today gets it with one line, so the form is refused everywhere.
    files = sorted(HERE.parent.rglob("*.sh")) + sorted((HERE.parents[1] / ".github" / "workflows").glob("*.yml"))
    bad = ["%s: %s" % (path.name, line) for path in files for line in early_readers(text(path))]
    found = ['apt-cache show "$r" | grep -qx "Package: $r"', 'tool --version | grep -q ":1$" || missing=1', 'diff a b | head -20 >&2', 'a="$(find . | head -1)"']
    quiet = ["printf '%s' \"$R\" | grep -Eq x || exit 1", '[ a ] && ! echo "$s" | grep -qE x', 'find /tmp | head -40 || true', 'grep -m1 x file', '# a | head -1']
    return [("pipefail: the forms that fail at random are found", [line for line in found if early_readers(line) == [line]] == found),
            ("pipefail: the forms that cannot fail so are let be", [line for line in quiet if early_readers(line)] == []),
            ("pipefail: no script and no workflow pipes into a reader that leaves early (%d files read%s)" % (len(files), ": %s" % bad if bad else ""),
             len(files) > 10 and not bad)]


def cases() -> list:
    out = static_cases() + pipefail_cases()
    if sys.platform.startswith("linux"):
        out += bash_cases() + apt_cases() + real_apt_cases()
    else:
        print("skip  leg scripts run: bash, apt and timeout, Linux only")
    return out


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
