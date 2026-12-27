#!/usr/bin/env python3
"""scripts/ci against the cases it exists for.

  legs
    1. the asset names are the ones the release has always published
       (firefox-157.0.1-stealth-<os>-<arch>.<ext>), derived, not written;
    2. the matrix carries every field release.yml reads;
  mozconfig
    3. the flags decided on 2026-10-27, leg by leg, in order: a flag that
       changes is a decision and changes this test;
    4. the repository's sccache lines go, case-insensitive (SCCACHE_CACHE_SIZE
       too), its comments stay;
    5. compile_cache=disk without the pinned sccache's path is refused;
    5b. parallelism: 4 by default with GitHub's file unchanged, on a leg's machine
        min(CPU, RAM GB / 2);
    6. every layer writes its reason into the file;
  phase
    7. a failing command fails the phase with its exit code, and the summary
       carries its first error lines and the memory watch's kill;
    8. a passing one records its time;
  report
    9. one row per phase; a leg that never started and a phase that never
       ended (cancelled, runner lost) are rows, not gaps;
  symbols_match
   10. a xul whose symbols describe another binary is refused (run
       40593659072), and a package with no xul to check never passes empty;
  input_watch
   11. a build input that moves is logged with who was running, and one whose
       content changed is refused.

    python3 scripts/ci/test_ci.py [--titles FILE] [--junit FILE]

  --junit FILE: the junit of every case this file runs, its own and each module's (py_junit.write_cases: one testcase per case, classname `scripts.ci.<module>`, name the
  test function, so a registry row `tree:scripts/ci/<module>.py::<test function>` has its result), written whether cases failed or not; the exit code is the cases'.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import floors_judge  # noqa: E402
import legs  # noqa: E402
import mozconfig  # noqa: E402
import phase  # noqa: E402
import py_junit  # noqa: E402
import report  # noqa: E402
import test_red_on_old as red_on_old  # noqa: E402
import zip_fixture  # noqa: E402

BASE = """# the development machines' file
ac_add_options --enable-release
ac_add_options --with-ccache=sccache
mk_add_options 'export RUSTC_WRAPPER=sccache'
mk_add_options 'export SCCACHE_CACHE_SIZE=50G'
# sccache is in PATH on both machines
ac_add_options --disable-debug-symbols
export CFLAGS="${CFLAGS:+$CFLAGS }-Werror=thread-safety-analysis"
export CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-Werror=thread-safety-analysis"
"""


def fake_pgo(leg, out):
    lto = {"win-x86_64": "full,cross", "linux-x86_64": "full,cross"}[leg]
    return ["ac_add_options --enable-profile-use=cross",
            "ac_add_options --with-pgo-profile-path=%s/merged.profdata" % out,
            "ac_add_options --with-pgo-jarlog=%s/en-US.log" % out,
            "ac_add_options --enable-lto=%s" % lto]


def expected(leg, cache):
    lines = ["ac_add_options --enable-release", "ac_add_options --disable-debug-symbols",
             'export CFLAGS="${CFLAGS:+$CFLAGS }-Werror=thread-safety-analysis"',
             'export CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-Werror=thread-safety-analysis"']
    if cache == "disk":
        lines += ["ac_add_options --with-ccache=/s/sccache", "mk_add_options 'export RUSTC_WRAPPER=/s/sccache'"]
    lines += ["ac_add_options --enable-debug-symbols=-gline-tables-only",
              "mk_add_options 'export RUSTFLAGS=-Cdebuginfo=line-tables-only'"]
    lines += fake_pgo(leg, "pgo")
    lines += ['export CFLAGS="${CFLAGS:+$CFLAGS }-Wno-backend-plugin"',
              'export CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-Wno-backend-plugin"']
    lines += {"linux-x86_64": ["ac_add_options --host=x86_64-unknown-linux-gnu",
                               "export MOZ_STDCXX_COMPAT=1"],
              "win-x86_64": ["ac_add_options --target=x86_64-pc-windows-msvc",
                             "ac_add_options --host=x86_64-unknown-linux-gnu",
                             "ac_add_options --with-redist"]}[leg]
    lines += ["mk_add_options MOZ_PARALLEL_BUILD=4", "mk_add_options MOZ_OBJDIR=@TOPSRCDIR@/obj-rel"]
    return lines


def compose(leg, cache, sccache="/s/sccache"):
    plan = mozconfig.Plan(cache, sccache, Path("pgo"), fake_pgo)
    return mozconfig.compose(BASE, legs.by_name(leg), plan)


def with_env(tmp, **env):
    old = {k: os.environ.get(k) for k in env}
    os.environ.update(env)
    return old


def restore(old):
    for k, v in old.items():
        if v is None:
            os.environ.pop(k, None)
        else:
            os.environ[k] = v


def phase_case(tmp: Path, argv, memwatch=""):
    (tmp / "memwatch.log").write_text(memwatch, encoding="utf-8")
    phase.EVENTS = tmp / "events.jsonl"
    phase.LOGS = tmp / "logs"
    old = with_env(tmp, GITHUB_STEP_SUMMARY=str(tmp / "summary.md"), CI_LEG="win-x86_64",
                   CI_MEMWATCH=str(tmp / "memwatch.log"))
    try:
        code = phase.run("build", argv)
    finally:
        restore(old)
    events = [json.loads(l) for l in (tmp / "events.jsonl").read_text(encoding="utf-8").splitlines()]
    return code, events, (tmp / "summary.md").read_text(encoding="utf-8")

def main() -> int:
    cases = []
    names = {l.leg: l.asset("157.0.1") for l in legs.LEGS}
    cases.append(("asset names as the release has always published them", names == {
        "linux-x86_64": "firefox-157.0.1-stealth-linux-x86_64.tar.gz",
        "win-x86_64": "firefox-157.0.1-stealth-win-x86_64.zip"}))
    # No linux-arm64 from firefox-56 on, and always both legs.
    cases.append(("two legs, Linux and Windows x86_64, each on a managed runner of its own (Ubicloud's, scripts/ci/legs.py), no arm64",
                  [l.leg for l in legs.LEGS] == ["linux-x86_64", "win-x86_64"] and all(l.runner == legs.RUNNER and l.runner.startswith(("ubicloud-standard-", "ubicloud-premium-")) for l in legs.LEGS)))
    inc = json.loads(legs.matrix("157.0.1"))["include"]
    need = {"leg", "runner", "family", "host", "target", "rust_target", "extra_pkgs", "asset"}
    cases.append(("the matrix carries every field release.yml reads",
                  len(inc) == 2 and all(need <= set(e) for e in inc)))

    for leg in ("linux-x86_64", "win-x86_64"):
        for cache in ("disk", "off"):
            got = mozconfig.active(compose(leg, cache))
            cases.append(("the decided flags, %s, compile_cache=%s" % (leg, cache), got == expected(leg, cache)))
    # The thread-safety analysis is an error for all our code: the base file sets it
    # in CFLAGS/CXXFLAGS and the toolchain layer must keep it (it used to ASSIGN
    # the two variables, which dropped it: red on that mozconfig.py).
    def flags_after_sourcing(leg):
        import subprocess as sp  # main() binds the name later: a local import keeps this one apart
        path = Path(tempfile.mkdtemp()) / "mozconfig"
        path.write_text(compose(leg, "off"), encoding="utf-8")
        out = sp.run(
            ["sh", "-c", 'ac_add_options() { :; }; mk_add_options() { :; }; . "$1"; printf "%s|%s" "$CFLAGS" "$CXXFLAGS"', "sh", path.as_posix()],
            capture_output=True, text=True, env={k: v for k, v in os.environ.items()
                                                 if k not in ("CFLAGS", "CXXFLAGS")})
        return out.stdout.split("|") if out.returncode == 0 else None
    for leg in ("linux-x86_64", "win-x86_64"):
        want = "-Werror=thread-safety-analysis -Wno-backend-plugin"
        text = compose(leg, "off")
        cases.append(("the layer keeps the thread-safety error in CFLAGS and CXXFLAGS, %s (text)" % leg,
                      'export CFLAGS="${CFLAGS:+$CFLAGS }-Wno-backend-plugin"' in text
                      and 'export CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-Wno-backend-plugin"' in text
                      and "export CFLAGS=-Wno-backend-plugin" not in text))
        got = flags_after_sourcing(leg)
        cases.append(("the sourced mozconfig has both flags in CFLAGS and CXXFLAGS, %s" % leg,
                      got is None or got == [want, want]))
    text = compose("linux-x86_64", "off")
    cases.append(("sccache lines go case-insensitive, comments stay",
                  "SCCACHE_CACHE_SIZE" not in text and "# sccache is in PATH on both machines" in text))

    def gha_without_path():
        try:
            compose("linux-x86_64", "disk", sccache="")
        except ValueError:
            return True
        return False
    cases.append(("compile_cache=disk without the sccache path is refused", gha_without_path()))
    plain = mozconfig.compose(BASE, legs.by_name("linux-x86_64"), mozconfig.Plan("off", "", Path("pgo"), fake_pgo))
    wide = mozconfig.compose(BASE, legs.by_name("linux-x86_64"), mozconfig.Plan("off", "", Path("pgo"), fake_pgo, 30))
    cases.append(("parallelism: 4 unless the plan says otherwise, and only that line and its reason change",
                  plain == text and "mk_add_options MOZ_PARALLEL_BUILD=4\n" in plain
                  and mozconfig.active(wide) == [l.replace("BUILD=4", "BUILD=30") for l in mozconfig.active(plain)]
                  and "no swap" in wide and "no swap" not in plain))
    node_ram = 67177832448
    gib = 2**30
    cases.append(("parallelism on a leg: min(CPU, (RAM GB - 27) / 0.7), measured values 48 CPU and 62.5 GB give 48",
                  mozconfig.node_parallel(48, node_ram) == 48
                  and mozconfig.node_parallel(24, node_ram) == 24
                  and mozconfig.node_parallel(64, node_ram) == 50
                  and mozconfig.node_parallel(48, 41 * gib) == 20
                  and mozconfig.node_parallel(48, 1) == 1))
    jobs = mozconfig.node_parallel(48, node_ram)
    cases.append(("parallelism on a leg: its compiles and the link's start fit together, and the Windows link's 37 GB fits by itself",
                  jobs * mozconfig.GB_PER_JOB + mozconfig.LINK_DURING_COMPILE_GB + mozconfig.MARGIN_GB <= node_ram / gib
                  and 37 + mozconfig.MARGIN_GB <= node_ram / gib))
    lavapipe_gb = 9.5
    cases.append(("parallelism on a leg: lavapipe's 9.5 GB fits beside the link's 24 GB on the Linux leg's own machine, under memory_watch's kill",
                  24 + lavapipe_gb + mozconfig.MARGIN_GB <= node_ram / gib))
    cases.append(("parallelism on GitHub's runners: 4, as it was, whatever a leg's limits are",
                  mozconfig.Plan("off").parallel == 4 and "MOZ_PARALLEL_BUILD=4" in plain))
    cases.append(("every layer writes its reason",
                  all(("# [%s] " % f.__name__) in text for f in mozconfig.LAYERS)))

    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        code, events, summ = phase_case(tmp, [sys.executable, "-c",
            "print('compiling'); print('warning: unused'); print('121:36.08 E clang++: error: linker command failed'); raise SystemExit(3)"],
            memwatch="14:10:15 [mem] KILLED pid 1 (14086 MB) to keep the runner alive: ld.lld\n")
        cases.append(("a failing command fails the phase with its exit code", code == 3 and events[-1]["exit"] == 3))
        cases.append(("the summary names the first error and the kill, not the warning",
                      "E clang++: error: linker command failed" in summ and "KILLED" in summ and "unused" not in summ))
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        code, events, summ = phase_case(tmp, [sys.executable, "-c", "print('ok')"])
        cases.append(("a passing command records its time",
                      code == 0 and events[0]["event"] == "start" and events[-1]["exit"] == 0 and "✅" in summ))

    with tempfile.TemporaryDirectory() as t:
        root = Path(t)
        ok = root / "events-linux-x86_64"
        ok.mkdir()
        (ok / "events.jsonl").write_text("\n".join(json.dumps(e) for e in [
            {"phase": "build", "event": "start"}, {"phase": "build", "event": "end", "exit": 0, "seconds": 5400},
            {"phase": "package", "event": "start"}]) + "\n", encoding="utf-8")
        (ok / "memwatch.log").write_text("[mem] available 1000/16000 MB, swap used 4000/24000 MB, disk free 40 GB\n", encoding="utf-8")
        (ok / "sccache-stats.txt").write_text("Cache hits rate                 87.50 %\n", encoding="utf-8")
        bad = root / "events-win-x86_64"
        bad.mkdir()
        (bad / "events.jsonl").write_text(json.dumps({"phase": "build", "event": "start"}) + "\n" + json.dumps(
            {"phase": "build", "event": "end", "exit": 2, "seconds": 60, "killed": ["[mem] KILLED pid 9 ld.lld"]}) + "\n", encoding="utf-8")
        got = report.rows(root)
        table = {(r[0], r[1]): r for r in got}
        cases.append(("a passing phase: time, memory peak, cache hits",
                      table[("linux-x86_64", "build")][2:] == ("✅", "1h30m", "18.6 GB", "87.50 %")))
        cases.append(("a phase that never ended is a row",
                      table[("linux-x86_64", "package")][2].startswith("⏹️")))
        cases.append(("a failed phase names why", "KILLED" in table[("win-x86_64", "build")][2]))
        (bad / "events.jsonl").unlink()
        cases.append(("a leg that never started is a row",
                      {(r[0], r[1]): r for r in report.rows(root)}[("win-x86_64", "-")][2] == "⚪ never started"))

    import re
    literal = re.compile(r"firefox-\d+(\.\d+)*-stealth-")
    wf = HERE.parent.parent / ".github" / "workflows"
    written = sorted("%s:%d" % (p.name, i + 1) for p in wf.glob("*.yml")
                     for i, l in enumerate(p.read_text(encoding="utf-8").splitlines()) if literal.search(l))
    cases.append(("no workflow writes a versioned asset name (%s)" % (", ".join(written) or "none"), not written))

    # A workflow that copied the gate's guards with another setup (the published core, no seal) said it was the same command.
    copies = sorted(p.name for p in wf.glob("*.yml")
                    if "tests/test_hidden_desktop.py" in p.read_text(encoding="utf-8") and p.name != "gate.yml")
    cases.append(("the gate's guards run in gate.yml only (copies: %s)" % (", ".join(copies) or "none"), not copies))
    # WebGL on the engine's own GL, under X11 as every Linux session runs: candidate
    # 42484125583 had no WebGL on the Linux gate (the surfaceless display was asked
    # for with the X11 display), and only a guard about pixel noise said so.
    guards = (wf / "gate.yml").read_text(encoding="utf-8")
    cases.append(("the gate's guards run the own-GL test, by name, beside the WebGL masking one",
                  "tests/test_webgl_draws_on_the_engine_s_own_gl_e2e.py" in guards
                  and guards.index("test_webgl_readpixels_no_masking_signature")
                  < guards.index("tests/test_webgl_draws_on_the_engine_s_own_gl_e2e.py") < guards.index("-m e2e -o addopts")))

    # The host gate asks the general question (is anything the host's?) of which the
    # font gate asked one case (is the font list the persona's?). It was to stay until
    # the host gate ran green on a release: firefox-55, run 41754346016.
    font_gate = sorted(p.name for p in wf.glob("*.yml") if "ci_font_gate" in p.read_text(encoding="utf-8"))
    cases.append(("the font gate is gone, the host gate covers it (still in: %s)" % (", ".join(font_gate) or "none"),
                  not font_gate and "ci_host_gate.py dump" in (wf / "gate.yml").read_text(encoding="utf-8")))

    # A re-gate by hand once installed a core two engines old: core_ref, empty or `main`, is the main the run pinned.
    regate = (wf / "gate-only.yml").read_text(encoding="utf-8")
    cases.append(("gate-only: core_ref empty or main is the main the run pinned, and no other way of reading it is left",
                  "(inputs.core_ref == 'main' || inputs.core_ref == '') && needs.mains.outputs.core_main || inputs.core_ref" in regate
                  and regate.count("inputs.core_ref") == 3))

    # An edit made on Windows wrote CRLF into 13 files at once, package_linux.sh and
    # node_deps_build.sh among them (2026-11-04): bash stops at the first line, "set:
    # pipefail: invalid option name". What runs on Linux keeps LF.
    scripts = HERE.parent
    crlf = sorted(str(p.relative_to(scripts.parent)) for p in [*scripts.rglob("*.sh"), *HERE.glob("*.py")]
                  if b"\r" in p.read_bytes())
    cases.append(("the CI's shell scripts and Python have LF line ends (CRLF: %s)" % (", ".join(crlf) or "none"), not crlf))

    import payload_guard as pg

    def guard(view, download=(0, "", ""), published=b"SEAL", ours=b"SEAL"):
        with tempfile.TemporaryDirectory() as t:
            seal = Path(t) / "seal.json"
            seal.write_bytes(ours)

            def gh(args):
                if args[:2] == ["release", "view"]:
                    return view
                if download[0] == 0:
                    out = Path(args[args.index("--dir") + 1])
                    (out / "seal.json").write_bytes(published)
                return download
            try:
                return pg.check("firefox-60", "o/r", seal, gh)
            except pg.GuardError as exc:
                return "REFUSED " + str(exc)
    with_seal = (0, json.dumps({"assets": [{"name": "seal.json"}]}), "")
    cases.append(("payload guard: no release yet proceeds",
                  "first publish" in guard((1, "", "release not found"))))
    cases.append(("payload guard: a network error is refused, not read as 'no seal yet'",
                  guard((1, "", "HTTP 502: Bad Gateway")).startswith("REFUSED")))
    cases.append(("payload guard: a release without a seal proceeds",
                  "first seal" in guard((0, json.dumps({"assets": [{"name": "x.zip"}]}), ""))))
    cases.append(("payload guard: an identical seal proceeds", "identical" in guard(with_seal)))
    cases.append(("payload guard: a different seal is refused",
                  "DIFFERENT" in guard(with_seal, published=b"OTHER")))
    cases.append(("payload guard: a seal that cannot be downloaded is refused",
                  guard(with_seal, download=(1, "", "HTTP 500")).startswith("REFUSED")))

    import struct
    import symbols_match as sm

    def pe(guid_hex, age):
        # MZ -> PE32+ with one section holding the debug directory and its RSDS.
        g = bytes.fromhex(guid_hex)
        raw16 = struct.pack("<IHH", *struct.unpack(">IHH", g[:8])) + g[8:]
        data = bytearray(0x600)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, 0x40)
        data[0x40:0x44] = b"PE\0\0"
        struct.pack_into("<HH", data, 0x44, 0x8664, 1)
        struct.pack_into("<H", data, 0x54, 240)
        struct.pack_into("<H", data, 0x58, 0x20B)
        struct.pack_into("<II", data, 0x58 + 112 + 6 * 8, 0x1000, 28)
        struct.pack_into("<IIII", data, 0x58 + 240 + 8, 0x200, 0x1000, 0x200, 0x400)
        struct.pack_into("<IIII", data, 0x400 + 12, 2, 24, 0, 0x500)
        data[0x500:0x504] = b"RSDS"
        data[0x504:0x514] = raw16
        struct.pack_into("<I", data, 0x514, age)
        return bytes(data)

    def elf(build_id):
        data = bytearray(0x200)
        data[:6] = b"\x7fELF\x02\x01"
        struct.pack_into("<Q", data, 0x28, 0x100)
        struct.pack_into("<HH", data, 0x3A, 64, 2)
        note = struct.pack("<III", 4, len(build_id), 3) + b"GNU\0" + build_id
        struct.pack_into("<IIQQQQ", data, 0x100 + 64, 0, 7, 0, 0, 0x180, len(note))
        data[0x180:0x180 + len(note)] = note
        return bytes(data)

    shipped, described = "030D79D80656024F4C4C44205044422E", "3E2BB50004249B654C4C44205044422E"
    cases.append(("symbols: a PE's id is its CodeView GUID and age",
                  sm.pe_debug_id(pe(shipped, 1)) == shipped + "1"))
    cases.append(("symbols: an ELF's id is its build id in breakpad's byte order",
                  sm.elf_debug_id(elf(bytes(range(1, 21)))) == "040302010605080709" + "0A0B0C0D0E0F10" + "0"))

    def symbols(binaries, ids):
        try:
            return sm.check(binaries, ids)
        except sm.MismatchError as exc:
            return "REFUSED " + str(exc)
    # Run 40593659072: the package's xul.dll and the archive's xul.pdb.
    got = symbols({"xul.dll": pe(shipped, 1)}, {"xul.pdb": {described + "1"}})
    cases.append(("symbols: run 40593659072's xul (shipped 030D79D8, described 3E2BB500) is refused",
                  got.startswith("REFUSED") and shipped in got and described in got))
    cases.append(("symbols: a xul the archive describes passes",
                  symbols({"xul.dll": pe(shipped, 1), "firefox.exe": pe(described, 2)},
                          {"xul.pdb": {shipped + "1"}}) == ["xul.dll %s1" % shipped]))
    cases.append(("symbols: a package with no xul to check is refused, never passed empty",
                  symbols({"firefox.exe": pe(shipped, 1)}, {"firefox.pdb": {shipped + "1"}}).startswith("REFUSED")))
    cases.append(("symbols: an ELF xul is checked by its own name",
                  symbols({"libxul.so": elf(bytes(range(1, 21)))},
                          {"libxul.so": {"0403020106050807090A0B0C0D0E0F100"}})[0].startswith("libxul.so")))

    def closed(*records):
        with tempfile.TemporaryDirectory() as t:
            zipped = Path(t) / "symbols.zip"
            zipped.write_bytes(zip_fixture.zipped({
                "xul.pdb/%s1/xul.sym" % shipped: ("MODULE windows x86_64 %s1 xul.pdb\n" % shipped
                                                  + "".join(r + "\n" for r in records) + "FUNC 1000 10 0 gfx/idwr is not a FILE record\n").encode(),
                "xul.pdb/%s1/xul.pdb" % shipped: b"FILE 0 gfx/idwr/not-a-sym"}))
            package = Path(t) / "out.zip"
            package.write_bytes(zip_fixture.zipped({"firefox/xul.dll": pe(shipped, 1)}))
            try:
                return sm.run(package, zipped)
            except sm.MismatchError as exc:
                return "REFUSED " + str(exc)
    cases.append(("symbols: an archive whose FILE records are of the open tree passes",
                  closed("FILE 0 hg:hg.mozilla.org/x:gfx/thebes/gfxFont.cpp:abc") == ["xul.dll %s1" % shipped]))
    for separator, record in (("a slash", "FILE 1 /builds/src/%s/secret.cpp" % "gfx/idwr"),
                              ("a backslash", "FILE 1 z:\\task\\src\\gfx\\IDWR\\secret.cpp")):
        got = closed("FILE 0 gfx/thebes/gfxFont.cpp", record)
        cases.append(("symbols: a FILE record of the closed library written with %s is refused, counted and not named" % separator,
                      str(got).startswith("REFUSED") and "1 FILE record(s)" in got and "secret" not in got))

    import threading
    import input_watch as iw
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        prof, log = tmp / "merged.profdata", tmp / "inputwatch.log"
        prof.write_bytes(b"PROFILE")
        appeared = []
        real_replace = iw.os.replace

        def spy(src, dst):
            appeared.append(Path(dst).exists())
            real_replace(src, dst)
        iw.os.replace = spy
        try:
            iw.watch(prof, log, 0.01, stop=lambda: True)
        finally:
            iw.os.replace = real_replace
        record = log.with_suffix(".start.json")
        cases.append(("input watch: the start record appears whole, by one rename (run 41356589923 read it empty)",
                      appeared == [False] and json.loads(record.read_text(encoding="utf-8"))["sha256"]
                      and not list(tmp.glob("*.partial"))))
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        prof, log = tmp / "merged.profdata", tmp / "inputwatch.log"
        prof.write_bytes(b"PROFILE")
        th = threading.Thread(target=iw.watch, args=(prof, log, 0.05))
        th.start()
        while not log.with_suffix(".start.json").exists():
            time.sleep(0.01)
        cases.append(("input watch: an untouched profile verifies", "unchanged" in iw.verify(prof, log)
                      and "mtime moved" not in iw.verify(prof, log)))
        st = prof.stat()
        os.utime(prof, ns=(st.st_atime_ns, st.st_mtime_ns + 10 ** 9))
        th.join(60)
        cases.append(("input watch: the first touch is logged with the processes then running",
                      not th.is_alive() and "changed: mtime" in log.read_text(encoding="utf-8")))
        cases.append(("input watch: a touched but identical profile verifies, saying so",
                      "mtime moved" in iw.verify(prof, log)))
        try:
            iw.verify(prof, log, strict=True)
            refused = False
        except ValueError as exc:
            refused = "new mtime" in str(exc)
        cases.append(("input watch: strict, a rewritten profile is refused (what sccache 0.18.0 did)", refused))
        prof.write_bytes(b"ANOTHER")
        try:
            iw.verify(prof, log)
            refused = False
        except ValueError as exc:
            refused = "CONTENT" in str(exc)
        cases.append(("input watch: a profile whose content changed is refused", refused))
        try:
            iw.verify(prof, tmp / "never.log")
            refused = False
        except ValueError:
            refused = True
        cases.append(("input watch: a watch that never started is refused, not passed", refused))

    import subprocess
    import sccache_build as sb

    def fake_build(tmp, check_fails=False, cached=False, patches=("0002-b.patch", "0001-a.patch"), head=None, tag="v0.18.0"):
        pdir, out, calls = tmp / "patches", tmp / "bin", []
        pdir.mkdir()
        for name in patches:
            (pdir / name).write_text("diff\n", encoding="utf-8")
        if cached:
            out.mkdir()
            (out / sb.binary_name()).write_bytes(b"BIN")

        def run(cmd, check=True, env=None, **kw):
            calls.append(cmd)
            if check_fails and "--check" in cmd:
                raise subprocess.CalledProcessError(1, cmd)
            if "rev-parse" in cmd:
                return subprocess.CompletedProcess(cmd, 0, stdout=(head or sb.COMMITS["v0.18.0"]) + chr(10))
            if "init" in cmd:
                (Path(cmd[cmd.index("-C") + 1]) / ".git").mkdir(exist_ok=True)
            if cmd[0] == "cargo":
                release = Path(cmd[cmd.index("--manifest-path") + 1]).parent / "target" / "release"
                release.mkdir(parents=True)
                (release / sb.binary_name()).write_bytes(b"BIN")
            return subprocess.CompletedProcess(cmd, 0)
        try:
            exe = sb.build(tag, pdir, out, run)
        except (subprocess.CalledProcessError, ValueError, RuntimeError) as exc:
            exe = exc
        return exe, calls
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t), cached=True)
        cases.append(("sccache: a binary already built for these patches is used as it is",
                      isinstance(exe, Path) and calls == []))
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t))
        applied = [Path(c[-1]).name for c in calls if c[:1] == ["git"] and "apply" in c and "--check" not in c]
        cases.append(("sccache: fetched at the pinned commit with LF kept, every patch checked then applied in order, built --locked",
                      isinstance(exe, Path) and exe.is_file()
                      and calls[0][:3] == ["git", "-c", "core.autocrlf=false"]
                      and applied == ["0001-a.patch", "0002-b.patch"]
                      and calls[-1][:2] == ["cargo", "build"] and "--locked" in calls[-1]))
        fetches = [c for c in calls if "fetch" in c]
        cases.append(("sccache: the source is fetched by the 40-hex commit written in the script (git fetch --depth 1 URL <sha>, checkout FETCH_HEAD), never cloned by a tag (ci-03)",
                      len(fetches) == 1 and fetches[0][-2:] == [sb.URL, "01c35e69b97f516c2ebfbdb418b5cd6277bde280"] and "--depth" in fetches[0]
                      and sb.COMMITS == {"v0.18.0": "01c35e69b97f516c2ebfbdb418b5cd6277bde280"}
                      and not any("clone" in c or "--branch" in c or "v0.18.0" in c for c in calls)
                      and any("checkout" in c and "FETCH_HEAD" in c for c in calls)))
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t), head="0" * 40)
        cases.append(("sccache: a checkout that is not the pinned commit is a refusal before any patch or build",
                      isinstance(exe, RuntimeError) and not any(c[0] == "cargo" or "apply" in c for c in calls)))
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t), tag="v9.9.9")
        cases.append(("sccache: a tag with no commit pinned in the script is refused, nothing fetched",
                      isinstance(exe, ValueError) and calls == []))
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t), check_fails=True)
        cases.append(("sccache: a patch that no longer applies is a refusal, never a binary without it",
                      isinstance(exe, subprocess.CalledProcessError) and not any(c[0] == "cargo" for c in calls)
                      and not (Path(t) / "bin" / sb.binary_name()).exists()))
    with tempfile.TemporaryDirectory() as t:
        exe, calls = fake_build(Path(t), patches=())
        cases.append(("sccache: no patches is refused (that is the upstream release)", isinstance(exe, ValueError)))
    patch = (HERE / "sccache" / "0001-rust-profile-use-is-an-input.patch").read_text(encoding="utf-8")
    cases.append(("sccache: the patch takes -C profile-use off a Rust compile's outputs",
                  "-        if let Some(profile) = &self.parsed_args.profile {" in patch
                  and '-                    ("profile-use", Some(v)) => profile = Some(v.clone()),' in patch))
    rel = (wf / "release.yml").read_text(encoding="utf-8")
    pinned = re.search(r'SCCACHE_PINNED_VERSION=(\S+)"', rel).group(1)
    cases.append(("sccache: built, never downloaded, at the pinned version, keyed by its patches",
                  "sccache-action" not in rel and "sccache-build --tag v%s " % pinned in rel
                  and "hashFiles('scripts/ci/sccache/*.patch', 'scripts/ci/sccache_build.py')" in rel and "-v%s-" % pinned in rel
                  and "v%s" % pinned in sb.COMMITS))
    cases.append(("input watch: the build verifies the profile strictly", "--verify --strict" in rel))
    try:
        import yaml
    except ImportError:
        yaml = None
    if yaml is None:
        cases.append(("gtests: the workflow can be read (PyYAML is missing)", False))
    else:
        doc = yaml.safe_load(rel)
        gt_inputs = doc[True]["workflow_dispatch"]["inputs"]
        gt_step = [s for s in doc["jobs"]["build"]["steps"] if s.get("name", "").startswith("Engine gtests")]
        steps = {s.get("name", ""): s for s in doc["jobs"]["build"]["steps"]}
        again = steps.get("Compile cache - restore again if the first brought nothing", {})
        said = steps.get("Compile cache - what this build starts from", {})
        cases.append(("compile cache: a restore that brought nothing is tried again, and a cold build says so (run 40647970370)",
                      "steps.cache-restore.outputs.cache-matched-key == ''" in again.get("if", "")
                      and again.get("with", {}).get("restore-keys") == "sccache-${{ matrix.leg }}-"
                      and "builds cold" in said.get("run", "") and "GITHUB_STEP_SUMMARY" in said.get("run", "")))
        cases.append(("gtests: no input (a candidate always runs them); the build job has no gtest step of its own (both legs compile on their own runner, which only builds them: a step gated to a "
                      "GitHub runner could never run), the gtests run in the jobs gtest-linux and gtest-cross",
                      "gtests" not in gt_inputs and not gt_step
                      and all(j in doc["jobs"] for j in ("gtest-linux", "gtest-cross"))))
        # A cross-compiled leg's runner cannot execute what it builds (run 41232307511:
        # "Exec format error" on firefox.exe): its gtests are built there and run by a
        # job on the target's OS, which downloads exactly that leg's dist/bin.
        cross = [leg for leg in legs.LEGS if leg.target]
        jobs = doc["jobs"]
        runners = {"x86_64-pc-windows-msvc": "windows-latest"}
        cross_ok = bool(cross)
        for leg in cross:
            ran = [j for j in jobs.values()
                   if j.get("runs-on") == runners.get(leg.target)
                   and any(st.get("with", {}).get("name") == "gtest-bin-%s" % leg.leg for st in j.get("steps", []))
                   and any("gtest_run.py" in st.get("run", "") for st in j.get("steps", []))]
            cross_ok = (cross_ok and len(ran) == 1 and ran[0].get("if") == red_on_old.GTEST_CROSS_IF
                        and all("needs.plan.outputs.gtests == 'true'" in st.get("if", "") for st in ran[0]["steps"]))
        kept = steps.get("The leg - keep them", {})
        built = steps.get("The leg - its gtest binaries, for a job on GitHub's runners", {})
        cross_ok = (cross_ok and "recurse_gtest" in built.get("run", "")
                    and kept.get("with", {}).get("name") == "gtest-bin-${{ matrix.leg }}")
        cases.append(("gtests: a cross-compiled leg's run on its target's OS (run 41232307511)", cross_ok))
        # The build job's own steps read no apt mirror (run 41248997155 lost a leg to `apt-get update` for 5h40, until the job's limit): a leg's packages are installed by
        # scripts/ci/leg_apt_closure.sh from a closure kept by image state, which a step runs with no apt-get of its own (test_release_builder.py).
        build_steps = doc["jobs"]["build"]["steps"]
        net = [i for i, st in enumerate(build_steps) if "80-ci-network" in st.get("run", "")]
        apt_at = [i for i, st in enumerate(build_steps) if "apt-get" in st.get("run", "")]
        # WebGPU on Linux: our lavapipe, built before the gtests and the package
        # and shipped with it (without one requestAdapter() answered null).
        names = [st.get("name", "") for st in build_steps]
        lvp = steps.get("WebGPU's Vulkan driver (linux-x86_64) - build", {})
        lvp_at = names.index(lvp["name"]) if lvp else -1
        key = steps.get("WebGPU's Vulkan driver (linux-x86_64) - its inputs", {})
        kept = [st for st in build_steps if "lavapipe" in st.get("name", "") + str(st.get("with", {}))
                and "cache" in st.get("uses", "")]
        pkg = (HERE / "package_linux.sh").read_text(encoding="utf-8")
        pins = json.loads((HERE / "lavapipe" / "VERSIONS.json").read_text(encoding="utf-8"))
        cases.append(("webgpu: linux-x86_64 builds its lavapipe from pinned sources and patches before the gtests and the package, and ships it",
                      lvp.get("if", "").startswith("matrix.leg == 'linux-x86_64'")
                      and "lavapipe_build.py --out" in lvp.get("run", "")
                      and "obj-rel/dist/bin/lavapipe" in steps.get("WebGPU's Vulkan driver (linux-x86_64) - done", {}).get("run", "")
                      and 0 <= lvp_at < names.index("Package + validate")
                      and lvp_at < min(i for i, n in enumerate(names) if n.startswith("The leg - its gtest binaries"))
                      and "lavapipe_build.py --key" in key.get("run", "")
                      and len(kept) == 2 and all("compile_cache == 'disk'" in st.get("if", "") for st in kept)
                      and '"$STAGING/lavapipe/"' in pkg and "linux-x86_64" in pkg
                      and len(pins["mesa"]["sha256"]) == 64 and len(pins["llvm"]["commit"]) == 40
                      and len(sorted((HERE / "lavapipe").glob("*.patch"))) >= 4))
        import lavapipe_build
        rtti_off = "-DLLVM_ENABLE_RTTI=OFF" in lavapipe_build.LLVM_CMAKE
        cases.append(("webgpu: LLVM and Mesa agree on RTTI (meson refuses a mismatch, run 41330839671)",
                      rtti_off and "-Dcpp_rtti=false" in lavapipe_build.MESON_OPTIONS
                      or not rtti_off and "-Dcpp_rtti=false" not in lavapipe_build.MESON_OPTIONS
                      and "-DLLVM_ENABLE_RTTI=ON" in lavapipe_build.LLVM_CMAKE))
        good_dyn = (" 0x1 (NEEDED)             Shared library: [libc.so.6]\n"
                    " 0xe (SONAME)             Library soname: [libvulkan.so.1]\n")
        good_sym = ("     1: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND memcpy@GLIBC_2.14 (2)\n"
                    "     2: 0000000000001000    20 FUNC    GLOBAL DEFAULT   12 vkGetInstanceProcAddr\n"
                    "     3: 0000000000001100    20 FUNC    GLOBAL DEFAULT   12 vk_icdGetInstanceProcAddr\n")
        cases.append(("webgpu: the lavapipe check refuses a host library, the wrong SONAME, a missing entry point and a symbol above Firefox's floor",
                      lavapipe_build.check_binary(good_dyn, good_sym) == []
                      and len(lavapipe_build.check_binary(
                          good_dyn.replace("libvulkan.so.1", "libvulkan_lvp.so")
                          + " 0x1 (NEEDED)             Shared library: [libdrm.so.2]\n",
                          good_sym.replace("GLIBC_2.14", "GLIBC_2.27").replace(" vkGetInstanceProcAddr", " other"))) == 4
                      and lavapipe_build.glslang_version("Glslang Version: 11:14.0.0") == (14, 0)))
        tls_sym = ("     5: 0000000000000000     0 FUNC    WEAK   DEFAULT  UND __cxa_thread_atexit_impl@GLIBC_2.18 (5)\n"
                   "     6: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND __libc_dlopen_mode@GLIBC_PRIVATE (6)\n")
        named = lavapipe_build.check_binary(good_dyn, good_sym + tls_sym)
        cases.append(("webgpu: the lavapipe check names the import above Firefox's glibc floor (run 41346336371: GLIBC_2.18)",
                      len(named) == 1 and "GLIBC_2.18 (__cxa_thread_atexit_impl)" in named[0]))
        floor_patch = sorted((HERE / "lavapipe").glob("*-lavapipe-glibc-floor-*.patch"))
        floor_text = floor_patch[0].read_text(encoding="utf-8") if floor_patch else ""
        cases.append(("webgpu: lavapipe meets glibc 2.17 as Firefox does, defining __cxa_thread_atexit_impl in the library (hidden, -z nodelete)",
                      "+  [ 'lavapipe_target.c', 'lvp_glibc_floor.c' ],\n" in floor_text
                      and "-Wl,-z,nodelete" in floor_text
                      and '+__attribute__((visibility("hidden"))) int\n+__cxa_thread_atexit_impl(' in floor_text
                      and "-static-libstdc++" in (HERE / "lavapipe_build.py").read_text(encoding="utf-8")))
        lvp = HERE / "lavapipe"

        def patch_text(glob):
            found = sorted(lvp.glob(glob))
            return found[0].read_text(encoding="utf-8") if found else ""
        layers = patch_text("*-lavapipe-layer-enumeration-without-a-loader.patch")
        cases.append(("webgpu: with no loader lavapipe answers no layers as 0 and VK_SUCCESS (run 41358084281: wgpu gave up the instance on VK_ERROR_LAYER_NOT_PRESENT)",
                      layers.count("+   *pPropertyCount = 0;\n+   return VK_SUCCESS;\n") == 2
                      and layers.count("-   return vk_error(NULL, VK_ERROR_LAYER_NOT_PRESENT);") == 2
                      and "+   return vk_error(NULL, VK_ERROR_LAYER_NOT_PRESENT);" not in layers))
        profile = patch_text("*-cpu-profile-with-f16c-without-fma.patch")
        options = patch_text("0001-*.patch")
        cases.append(("webgpu: lavapipe's CPU profile keeps F16C (shaderFloat16, which WebGPU's compliance needs on llvmpipe; run 41358084281 had no adapter) and drops FMA, AVX2, AVX-512",
                      '"GALLIUM_OVERRIDE_CPU_CAPS"' not in options
                      and all("+   util_cpu_caps.%s = 0;" % cap in profile for cap in ("has_fma", "has_avx2", "has_avx512f"))
                      and "has_f16c = 0" not in profile and "has_avx = 0" not in profile))
        honours = patch_text("*-lavapipe-limits-it-honours.patch")
        cases.append(("webgpu: lavapipe advertises the storage limits it honours, not gallium's legacy 1 << 27 and 32+64 slots (run 41372399866: 8 declared limits above the adapter's)",
                      "+      .maxStorageBufferRange                    = (1u << 31) - 4,\n" in honours
                      and "+      .maxFragmentCombinedOutputResources       = max_render_targets + 2 * MAX_DESCRIPTORS,\n" in honours
                      and "-      .maxStorageBufferRange                    = device->pscreen->caps.max_shader_buffer_size,\n" in honours))
        with tempfile.TemporaryDirectory() as t:
            fake = Path(t)
            for name in lavapipe_build.INPUTS:
                if "*" not in name:
                    (fake / name).parent.mkdir(parents=True, exist_ok=True)
                    (fake / name).write_text("{}", encoding="utf-8")
            (fake / "scripts/ci/lavapipe/0001-x.patch").write_text("x", encoding="utf-8")
            (fake / "scripts/ci/lavapipe/proof").mkdir()
            (fake / "scripts/ci/lavapipe/proof/proof.c").write_text("a", encoding="utf-8")
            before = lavapipe_build.inputs_key("clang", fake)
            (fake / "scripts/ci/lavapipe/proof/proof.c").write_text("b", encoding="utf-8")
            after = lavapipe_build.inputs_key("clang", fake)
        good = ("A storage buffer binding of 2147483644 bytes: first 0x12345678 last 0xdeadbeef -> OK\n"
                "B fragment shader with 64 storage buffers and 64 storage images: 0 wrong -> OK\n")
        check = getattr(lavapipe_build, "proof_problems", None)
        cases.append(("webgpu: every lavapipe build uses its raised limits for real before keeping the library, and the proof is in the cache key",
                      before != after and check is not None and check(good) == []
                      and len(check(good.replace("0 wrong -> OK", "3 wrong -> WRONG"))) == 1
                      and len(check(good.splitlines()[0])) == 1
                      and "prove(lib," in (HERE / "lavapipe_build.py").read_text(encoding="utf-8")
                      and all((lvp / "proof" / f).is_file() for f in ("proof.c", "big.comp", "many.vert", "many.frag"))))
        # ci-03: Mesa's build tools come from the wheelhouse of scripts/ci/locks/lavapipe.txt, offline and by hash, never from the index.
        import subprocess as _sp
        lock_a = lvp.parent / "locks" / "lavapipe.txt"
        lvp_build = steps.get("WebGPU's Vulkan driver (linux-x86_64) - build", {})
        with tempfile.TemporaryDirectory() as t:
            fake = Path(t)
            for name in lavapipe_build.INPUTS:
                if "*" not in name:
                    (fake / name).parent.mkdir(parents=True, exist_ok=True)
                    (fake / name).write_text("{}", encoding="utf-8")
            lock = fake / "scripts/ci/locks/lavapipe.txt"
            lock.write_text("meson==1 --hash=sha256:" + "a" * 64, encoding="utf-8")
            key_a = lavapipe_build.inputs_key("clang", fake)
            lock.write_text("meson==1 --hash=sha256:" + "b" * 64, encoding="utf-8")
            key_b = lavapipe_build.inputs_key("clang", fake)
            no_house, empty_house, seen = [], [], []

            def fake_run(cmd, check=True, **kw):
                seen.append(cmd)
                if cmd[-1] == "--version" and "clang" in cmd[0]:
                    return _sp.CompletedProcess(cmd, 0, stdout="clang version 22.1.8\n")
                if cmd[0] == "glslangValidator":
                    return _sp.CompletedProcess(cmd, 0, stdout="Glslang Version: 11:14.0.0\n")
                if cmd[:1] == ["git"] and "init" in cmd:
                    raise KeyboardInterrupt("stop after the build tools")
                return _sp.CompletedProcess(cmd, 0, stdout="")
            for house, into in ((None, no_house), (fake / "nothing", empty_house)):
                try:
                    lavapipe_build.build(fake / "out", fake / "clang", fake / "sysroot", 1, run=fake_run, pip_house=house)
                except ValueError as exc:
                    into.append(str(exc))
            ran_before_refusal = list(seen)
            (fake / "house").mkdir()
            (fake / "house" / "lock.txt").write_text("x", encoding="utf-8")
            try:
                lavapipe_build.build(fake / "out", fake / "clang", fake / "sysroot", 1, run=fake_run, pip_house=fake / "house")
            except KeyboardInterrupt:
                pass
            pip_calls = [c for c in seen if len(c) > 1 and c[1] == "install"]
        command = lavapipe_build.pip_install_command(Path("venv"), Path("house"))
        source = (HERE / "lavapipe_build.py").read_text(encoding="utf-8")
        cases.append(("ci-03: lavapipe's build tools are installed from the lock's wheelhouse (--no-index --find-links HOUSE --require-hashes -r scripts/ci/locks/lavapipe.txt), never by name from the index",
                      all(f in command for f in ("--no-index", "--find-links", "--require-hashes")) and command[command.index("--find-links") + 1] == str(Path("house"))
                      and command[-2:] == ["-r", str(lock_a)] and not any("==" in c for c in command)
                      and len(pip_calls) == 1 and "--no-index" in pip_calls[0] and "--require-hashes" in pip_calls[0]
                      and '"%s==%s" % kv' not in source and 'versions["pip"]' not in source))
        cases.append(("ci-03: a lavapipe build without its wheelhouse is refused before anything runs but the compiler's version (none given, or one with no lock.txt)",
                      len(no_house) == 1 and len(empty_house) == 1 and "wheelhouse" in no_house[0] and "wheelhouse" in empty_house[0]
                      and not any("venv" in c or c[0] == "glslangValidator" for c in ran_before_refusal)))
        cases.append(("ci-03: the exact files of the build tools are in lavapipe's cache key (another lock, another library), and the lock is the one VERSIONS.json's pins make",
                      key_a != key_b and lock_a.is_file() and lavapipe_build.PIP_LOCK == lock_a
                      and "scripts/ci/py_deps.py" in lock_a.read_text(encoding="utf-8").splitlines()[0]
                      and all(("%s==%s" % kv) in lock_a.read_text(encoding="utf-8") for kv in pins["pip"].items())))
        cases.append(("ci-03: the lavapipe step of the build job hands the build the wheelhouse of its own py-deps job, downloaded before it",
                      '--pip-house "$RUNNER_TEMP/py-deps-lavapipe"' in lvp_build.get("run", "")
                      and any(st.get("with", {}).get("name") == "py-deps-build-lavapipe-linux" and "download-artifact" in st.get("uses", "") for st in build_steps)
                      and [n for n in names if "py-deps-build-lavapipe job" in n] and names.index("The wheelhouse of the run's py-deps-build-lavapipe job") < names.index(lvp_build["name"])))
        # WebGL's GL on Linux: llvmpipe behind EGL from lavapipe's tree, never
        # the host's (before, the host's Mesa or GPU driver decided the served
        # extensions and every pixel).
        gl_opts = lavapipe_build.gl_meson_options()
        changed = sorted(set(gl_opts) - set(lavapipe_build.MESON_OPTIONS))
        done_run = steps.get("WebGPU's Vulkan driver (linux-x86_64) - done", {}).get("run", "")
        script = (HERE / "lavapipe_build.py").read_text(encoding="utf-8")
        cases.append(("webgl: Linux builds WebGL's GL from lavapipe's tree and options (llvmpipe behind EGL, surfaceless only, no GLX, no glvnd), proves it, and ships it in llvmpipe/",
                      changed == ["-Degl=enabled", "-Dgallium-drivers=llvmpipe", "-Dgles2=enabled",
                                  "-Dopengl=true", "-Dvulkan-drivers="]
                      and all(o in gl_opts for o in ("-Dplatforms=", "-Dglx=disabled", "-Dglvnd=disabled",
                                                    "-Dgbm=disabled", "-Dcpp_rtti=false"))
                      and len(gl_opts) == len(lavapipe_build.MESON_OPTIONS)
                      and 'cp "$HOME/.cache/lavapipe/gl/"* obj-rel/dist/bin/llvmpipe/' in done_run
                      and done_run.index("wait lavapipe") < done_run.index("llvmpipe")
                      and '"$STAGING/llvmpipe/"' in pkg and "libEGL.so.1 libGLESv2.so.2" in pkg
                      and "prove_gl(gl," in script and (lvp / "proof" / "gl_proof.c").is_file()
                      and lavapipe_build.gl_files("26.2.6") == ("libEGL.so.1", "libGLESv2.so.2", "libgallium-26.2.6.so")))
        own = set(lavapipe_build.gl_files("26.2.6"))
        egl_dyn = (" 0x1 (NEEDED)             Shared library: [libgallium-26.2.6.so]\n"
                   " 0x1 (NEEDED)             Shared library: [libc.so.6]\n"
                   " 0xe (SONAME)             Library soname: [libEGL.so.1]\n"
                   " 0x1d (RUNPATH)            Library runpath: [$ORIGIN]\n")
        gal_dyn = (" 0x1 (NEEDED)             Shared library: [libm.so.6]\n"
                   " 0xe (SONAME)             Library soname: [libgallium-26.2.6.so]\n")
        floor_sym = "     1: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND memcpy@GLIBC_2.14 (2)\n"
        gl_check = lavapipe_build.check_gl_binary
        cases.append(("webgl: the GL check refuses a host library, a search path other than $ORIGIN, a wrong SONAME and a symbol above Firefox's floor",
                      gl_check("libEGL.so.1", egl_dyn, floor_sym, own) == []
                      and gl_check("libgallium-26.2.6.so", gal_dyn, floor_sym, own) == []
                      and len(gl_check("libEGL.so.1", egl_dyn + " 0x1 (NEEDED)             Shared library: [libdrm.so.2]\n",
                                       floor_sym, own)) == 1
                      and len(gl_check("libEGL.so.1", egl_dyn.replace("[$ORIGIN]", "[$ORIGIN/../gallium/targets/dri]"),
                                       floor_sym, own)) == 1
                      and len(gl_check("libgallium-26.2.6.so", gal_dyn + " 0x1d (RUNPATH)            Library runpath: [/usr/lib]\n",
                                       floor_sym, own)) == 1
                      and len(gl_check("libEGL.so.1", egl_dyn.replace("soname: [libEGL.so.1]", "soname: [libEGL.so]"),
                                       floor_sym, own)) == 1
                      and len(gl_check("libgallium-26.2.6.so", gal_dyn, floor_sym + tls_sym, own)) == 1))
        gl_good = ("A libEGL.so.1 loads from its directory -> OK\n"
                   "B a surfaceless display (EGL 1.5) and a GLES 3 context -> OK\n"
                   "C llvmpipe clears and reads back (llvmpipe (LLVM 22.1.8, 128 bits): 255 0 0 255) -> OK\n"
                   "D no GL library of the host mapped -> OK\n")
        gl_floor = patch_text("*-gallium-gl-glibc-floor-*.patch")
        cases.append(("webgl: every GL build draws before it is kept, a host GL library mapped beside it fails the proof, and libgallium meets glibc 2.17 as lavapipe does",
                      check(gl_good, lavapipe_build.GL_PROOF_LINES) == []
                      and len(check(gl_good.replace("mapped -> OK", "mapped -> FAIL"), lavapipe_build.GL_PROOF_LINES)) == 1
                      and len(check(gl_good.splitlines()[0], lavapipe_build.GL_PROOF_LINES)) == 3
                      and "+  files('dri_target.c', 'dri_glibc_floor.c'),\n" in gl_floor
                      and "-Wl,-z,nodelete" in gl_floor
                      and '+__attribute__((visibility("hidden"))) int\n+__cxa_thread_atexit_impl(' in gl_floor))
        cases.append(("apt: the build job has no apt-get, no apt timeouts file and no install of build tools in its own steps (the leg's closure has them: run 41248997155)",
                      not net and not apt_at and "Install Linux build tools" not in steps))
        # The repository holds the patch series only: a job that needs the source makes
        # it with tools/engine.py materialize (the Mozilla tag + the series), and no
        # checkout names a branch of Firefox's tree any more.
        tree_jobs = set()
        # checks.yml is the checks of every round (release.yml's `checks` job calls it): its jobs that read the tree count here.
        for name in ("release.yml", "checks.yml", "publish.yml", "republish.yml"):
            for job_name, job in yaml.safe_load((wf / name).read_text(encoding="utf-8"))["jobs"].items():
                if any("engine.py materialize" in s.get("run", "") for s in job.get("steps") or []):
                    tree_jobs.add("%s:%s" % (name, job_name))
        every = "\n".join((wf / n).read_text(encoding="utf-8") for n in ("release.yml", "checks.yml", "publish.yml", "republish.yml"))
        cases.append(("source: every job that reads the tree materializes it from the series, none checks out a Firefox branch",
                      tree_jobs == {"release.yml:plan", "checks.yml:tree", "checks.yml:main-titles", "checks.yml:rebuilds", "release.yml:build", "release.yml:report", "release.yml:seal",
                                    "publish.yml:publish", "republish.yml:plan"}
                      and "SOURCE_REF" not in every and "SOURCE_REPO" not in every and "source_ref" not in every
                      and "series-commit.txt" in every and "--series-commit-file" in every))

    import test_cache_rules
    import test_cache_save_still
    import test_link_pin
    import test_release_builder
    import test_release_path
    import test_leg_scripts
    import test_no_rented_node
    import test_release_checks
    import test_gate_geoip
    import test_gate_security_state
    import test_gate_protocol_mirror
    import test_workflow_steps_bind
    import test_gate_windows_temp
    import test_gate_legs
    import test_git_network
    import test_suite_parts
    import test_every_download_of_the_gate_has_a_limit_and_a_second_try
    import test_every_upload_is_tried_a_second_time
    import test_fetch_closed
    import test_xpcshell_run
    import test_ab_package
    import test_export_commit_names
    import test_cargo_junit
    import test_junit_legs
    import test_py_junit
    import test_py_deps
    import test_hook_tests_judge_job
    import test_judges_read_from_main
    import test_release_symbols
    import test_prebuild_judge
    import test_red_on_old
    import test_release_graph_unchanged
    import test_regressions_rounds
    import test_supersede
    import test_core_e2e_in_gate
    import test_floors_judge
    import test_known_defects
    import test_github_lists_are_whole
    import test_xvfb_noreset
    import test_titles_are_constant
    import test_published_gate
    import test_published_mode_is_apart
    import test_published_gate_workflow
    import test_main_pins
    import test_round_set
    import test_linux_stdcxx
    def safe(module, brings):
        """A module whose cases() raises does not take this file down with a traceback and no junit: it brings one errored case, red, and the others run."""
        try:
            return brings()
        except (Exception, SystemExit):  # noqa: BLE001  (a module that ends its process with a code, as export_commit_names does without the series beside it, has stopped too)
            return py_junit.stopped(module)

    entries = [("test_ci", case) for case in cases]  # (module, case) of every case this file runs, for the junit
    parts = {"test_leg_scripts": safe("test_leg_scripts", test_leg_scripts.cases), "test_no_rented_node": safe("test_no_rented_node", test_no_rented_node.cases), "test_link_pin": safe("test_link_pin", test_link_pin.cases), "test_cache_rules": safe("test_cache_rules", test_cache_rules.cases),
             "test_cache_save_still": safe("test_cache_save_still", test_cache_save_still.cases),
             "test_release_builder": safe("test_release_builder", test_release_builder.cases), "test_release_path": safe("test_release_path", test_release_path.cases),
             "test_release_checks": safe("test_release_checks", test_release_checks.cases), "test_gate_geoip": safe("test_gate_geoip", test_gate_geoip.cases),
             "test_gate_security_state": safe("test_gate_security_state", test_gate_security_state.cases),
             "test_gate_protocol_mirror": safe("test_gate_protocol_mirror", test_gate_protocol_mirror.cases), "test_workflow_steps_bind": safe("test_workflow_steps_bind", test_workflow_steps_bind.cases),
             "test_gate_windows_temp": safe("test_gate_windows_temp", test_gate_windows_temp.cases), "test_gate_legs": safe("test_gate_legs", test_gate_legs.cases), "test_suite_parts": safe("test_suite_parts", test_suite_parts.cases),
             "test_every_download_of_the_gate_has_a_limit_and_a_second_try": safe("test_every_download_of_the_gate_has_a_limit_and_a_second_try", test_every_download_of_the_gate_has_a_limit_and_a_second_try.cases),
             "test_every_upload_is_tried_a_second_time": safe("test_every_upload_is_tried_a_second_time", test_every_upload_is_tried_a_second_time.cases),
             "test_fetch_closed": safe("test_fetch_closed", test_fetch_closed.cases),
             "test_xpcshell_run": safe("test_xpcshell_run", test_xpcshell_run.cases),
             "test_ab_package": safe("test_ab_package", test_ab_package.cases), "test_export_commit_names": safe("test_export_commit_names", test_export_commit_names.cases),
             "test_ab_package": safe("test_ab_package", test_ab_package.cases),
             "test_xpcshell_run": safe("test_xpcshell_run", test_xpcshell_run.cases),
             "test_cargo_junit": safe("test_cargo_junit", test_cargo_junit.cases), "test_junit_legs": safe("test_junit_legs", test_junit_legs.cases), "test_py_junit": safe("test_py_junit", test_py_junit.cases), "test_py_deps": safe("test_py_deps", test_py_deps.cases),
             "test_gate_windows_temp": safe("test_gate_windows_temp", test_gate_windows_temp.cases), "test_gate_legs": safe("test_gate_legs", test_gate_legs.cases), "test_suite_parts": safe("test_suite_parts", test_suite_parts.cases), "test_every_download_of_the_gate_has_a_limit_and_a_second_try": safe("test_every_download_of_the_gate_has_a_limit_and_a_second_try", test_every_download_of_the_gate_has_a_limit_and_a_second_try.cases), "test_hook_tests_judge_job": safe("test_hook_tests_judge_job", test_hook_tests_judge_job.cases),
             "test_judges_read_from_main": safe("test_judges_read_from_main", test_judges_read_from_main.cases),
             "test_release_symbols": safe("test_release_symbols", test_release_symbols.cases), "test_prebuild_judge": safe("test_prebuild_judge", test_prebuild_judge.cases),
             "test_red_on_old": safe("test_red_on_old", test_red_on_old.cases), "test_release_graph_unchanged": safe("test_release_graph_unchanged", test_release_graph_unchanged.cases),
             "test_regressions_rounds": safe("test_regressions_rounds", test_regressions_rounds.cases),
             "test_supersede": safe("test_supersede", test_supersede.cases),
             "test_core_e2e_in_gate": safe("test_core_e2e_in_gate", test_core_e2e_in_gate.cases),
             "test_floors_judge": safe("test_floors_judge", test_floors_judge.cases), "test_known_defects": safe("test_known_defects", test_known_defects.cases),
             "test_github_lists_are_whole": safe("test_github_lists_are_whole", test_github_lists_are_whole.cases),
             "test_xvfb_noreset": safe("test_xvfb_noreset", test_xvfb_noreset.cases),
             "test_titles_are_constant": safe("test_titles_are_constant", test_titles_are_constant.cases),
             "test_published_gate": safe("test_published_gate", test_published_gate.cases),
             "test_published_mode_is_apart": safe("test_published_mode_is_apart", test_published_mode_is_apart.cases),
             "test_published_gate_workflow": safe("test_published_gate_workflow", test_published_gate_workflow.cases),
             "test_main_pins": safe("test_main_pins", test_main_pins.cases),
             "test_round_set": safe("test_round_set", test_round_set.cases),
             "test_git_network": safe("test_git_network", test_git_network.cases),
             "test_linux_stdcxx": safe("test_linux_stdcxx", test_linux_stdcxx.cases)}
    for module, found in parts.items():
        cases += found
        entries += [(module, case) for case in found]
    # A floor per module, EXACT, in scripts/ci/floors.json (one module per line): a module that brings fewer cases than its floor lost some, one that brings more has a case nobody counted, and
    # both are red. The floors are a file and not a literal here so that a judge can hold them to main's: a branch lowers one only by an entry of main's scripts/ci/retired-cases.json
    # (floors_judge.py, run by checks.yml). Raise a floor with the case that makes it rise; the message says the count a module brings.
    floors, floors_problems = floors_judge.read_floors(HERE / "floors.json")
    wrong = floors_judge.exact(floors, {name: len(found) for name, found in parts.items()})
    cases.append(("the modules this file runs bring exactly the cases of their floor, scripts/ci/floors.json%s" % ("" if not (wrong or floors_problems) else ": %s" % (wrong + floors_problems)),
                  not wrong and not floors_problems))
    entries.append(("test_ci", cases[-1]))
    # a title that holds a temporary path of the run differs on every run: a list that names a case by its title (retired-cases.json) could not name it in the next run
    found = test_titles_are_constant.temporary_paths({name: [title for title, _ in got] for name, got in parts.items()})
    cases.append(("titles: no case title of any module holds a temporary path of the run (a list that names a case by its title, as the entries of a retirement do, could not name it in the next run)"
                  + ("" if not found else ": %s" % ["%s: %s" % (module, title) for module, title in found]), not found))
    entries.append(("test_ci", cases[-1]))
    if "--titles" in sys.argv:
        # the titles of the cases each module runs, for floors_judge.py: which retired case does the branch still run
        Path(sys.argv[sys.argv.index("--titles") + 1]).write_text(json.dumps({name: [title for title, _ in found] for name, found in parts.items()}, indent=1), encoding="utf-8")

    if "--junit" in sys.argv:
        # before the verdict is printed and whatever the cases said: a registry row names one of them and needs its result, red or green
        py_junit.write_cases(sys.argv[sys.argv.index("--junit") + 1], entries)
    failures = 0
    for name, ok in cases:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(cases) - failures, len(cases)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
