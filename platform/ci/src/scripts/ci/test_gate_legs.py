r"""The wrapper's list of required suites and the matrix of gate.yml agree before the node is turned on, and the fake web's suite has its legs and its control.

Run 44834434976 was red only on `wrapper-e2e-complete`: the list had `wrapper.e2e.fakeweb` on Linux and Windows and the hand-written matrix of `wrapper-e2e` had
no leg for it, which the run learned 40 minutes in, after the engine build. `scripts/ci/gate_legs.py` reads the two files and says it in the `checks` job of
release.yml; these cases hold that script to its known-bad inputs, and hold the real gate.yml to the legs and the control that the suite needs.

    python3 scripts/ci/test_gate_legs.py
"""
from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import cargo_oracles  # noqa: E402
import gate_legs  # noqa: E402
from zip_fixture import zipped  # noqa: E402
import test_every_download_of_the_gate_has_a_limit_and_a_second_try as download_rule  # noqa: E402
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402

WORKFLOWS = ROOT / ".github" / "workflows"
FAKEWEB = "wrapper.e2e.fakeweb"
SUITE_STEP = "The suite - every listed test runs and passes"
VERDICT_STEP = "Verdict - required suite"
KEEP_STEP = "Keep the result"


def _gate(*pairs) -> dict:
    return {"jobs": {"wrapper-e2e": {"strategy": {"matrix": {"include": [{"suite": s, "os": o} for s, o in pairs]}}}}}


def _host_gate_legs(gate: dict) -> bool:
    """The legs the `host-gate` job expects a dump of are the legs of the `gate` matrix, each once."""
    matrix = [row["leg"] for row in gate["jobs"]["gate"]["strategy"]["matrix"]["include"]]
    expected = [step["env"]["HOST_GATE_LEGS"].split() for step in gate["jobs"]["host-gate"]["steps"]
                if "ci_host_gate.py compare" in str(step.get("run", "")) and "HOST_GATE_LEGS" in step.get("env", {})]
    return len(expected) == 1 and sorted(expected[0]) == sorted(matrix) and len(matrix) > 1


def _row(suite_id, os_list=("linux", "windows")) -> dict:
    return {"id": suite_id, "os": list(os_list), "min_tests": 1, "tests": ["tests/x.py"]}


def _cli(required: Path, gate: Path):
    return subprocess.run([sys.executable, str(Path(gate_legs.__file__)), "--required", str(required), "--gate", str(gate)], capture_output=True, text=True)


def cases() -> list:
    import yaml

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # the host gate expects every leg of the matrix: a leg that left no dump was compared with no one, and passed
    real = yaml.safe_load((WORKFLOWS / "gate.yml").read_text(encoding="utf-8"))
    add("gate legs: the host gate expects the dump of every leg of the gate matrix", _host_gate_legs(real))
    more = yaml.safe_load((WORKFLOWS / "gate.yml").read_text(encoding="utf-8"))
    more["jobs"]["gate"]["strategy"]["matrix"]["include"].append({"leg": "linux-arm64"})
    add("gate legs: a leg of the matrix the host gate does not expect is reported", not _host_gate_legs(more))

    # the known bad: the run that taught this
    want = FAKEWEB + "/linux has no leg in gate.yml's wrapper-e2e matrix"
    lines = gate_legs.missing([_row("a"), _row(FAKEWEB)], _gate(("a", "linux"), ("a", "windows"), (FAKEWEB, "windows")))
    add("gate legs: a suite whose Linux leg is missing is reported (run 44834434976)%s" % ("" if lines == [want] else ": %s" % lines), lines == [want])
    lines = gate_legs.missing([_row("a"), _row(FAKEWEB)], _gate(("a", "linux"), ("a", "windows"), (FAKEWEB, "linux")))
    add("gate legs: a suite whose Windows leg is missing is reported%s" % ("" if len(lines) == 1 else ": %s" % lines),
        len(lines) == 1 and lines[0].startswith(FAKEWEB + "/windows "))
    lines = gate_legs.missing([_row("a"), _row(FAKEWEB)], _gate(("a", "linux"), ("a", "windows")))
    add("gate legs: a suite with no leg at all is reported once per system", len(lines) == 2)
    add("gate legs: every leg present is no problem",
        gate_legs.missing([_row("a"), _row("b", ["linux"])], _gate(("a", "linux"), ("a", "windows"), ("b", "linux"))) == [])
    add("gate legs: a Linux-only row needs no Windows leg", gate_legs.missing([_row("b", ["linux"])], _gate(("b", "linux"))) == [])
    stray = _gate(("a", "linux"), ("a", "windows"), ("stray", "linux"))
    lines = gate_legs.unlisted([_row("a")], stray)
    add("gate legs: a leg whose suite is not in the list is said%s" % ("" if len(lines) == 1 else ": %s" % lines), len(lines) == 1 and "stray" in lines[0])
    add("gate legs: a leg whose suite is not in the list does not fail the check (the series reaches main before the wrapper lists the suite)",
        gate_legs.missing([_row("a")], stray) == [])
    add("gate legs: a gate with no wrapper-e2e job reports every leg of the list", len(gate_legs.missing([_row("a")], {"jobs": {}})) == 2)

    # the real gate.yml: the legs
    gate = yaml.safe_load((WORKFLOWS / "gate.yml").read_text(encoding="utf-8"))
    have = {(r.get("suite"), r.get("os")) for r in gate_legs.legs(gate)}
    add("gate legs: the real gate.yml has a %s leg on Linux" % FAKEWEB, (FAKEWEB, "linux") in have)
    add("gate legs: the real gate.yml has a %s leg on Windows" % FAKEWEB, (FAKEWEB, "windows") in have)
    # the run that taught this (candidate 50684236931, job `checks / tree`): the wrapper listed .windows.1 to .7 and the matrix had the legs 1 to 6
    seven = ["wrapper.e2e.dualstack.windows.%d" % i for i in range(1, 8)]
    six_legs = _gate(*[(sid, "windows") for sid in seven[:6]])
    lines = gate_legs.missing([_row(sid, ["windows"]) for sid in seven], six_legs)
    add("gate legs: a Windows row of the wrapper with no leg in the matrix is reported (candidate 50684236931, .windows.7)%s" % ("" if len(lines) == 1 else ": %s" % lines),
        len(lines) == 1 and lines[0].startswith(seven[6] + "/windows "))
    add("gate legs: the same rows with the seventh leg present are no problem",
        gate_legs.missing([_row(sid, ["windows"]) for sid in seven], _gate(*[(sid, "windows") for sid in seven])) == [])
    add("gate legs: the real gate.yml has a leg on Windows for each of the wrapper's rows wrapper.e2e.dualstack.windows.1 to .7 (ci/required-suites.json of the wrapper, 915d12c7)",
        all((sid, "windows") in have for sid in seven))
    # the whole e2e suite of the wrapper, in parts: the matrix has exactly the rows of the list, each on its system (ci/required-suites.json of the wrapper, 7cc6393e)
    parts = [("wrapper.e2e.suite.linux.%d" % i, "linux-x86_64", "ubuntu-24.04", "linux", "linux") for i in range(1, 7)]
    parts += [("wrapper.e2e.suite.%s" % name, "win-x86_64", "windows-latest", "win", "windows") for name in ["windows.%d" % i for i in range(1, 7)] + ["windows.control_a"]]

    def suite_rows(doc):
        return sorted(tuple(str(r.get(k)) for k in ("suite", "leg", "runner", "kind", "os")) for r in gate_legs.legs(doc) if str(r.get("suite", "")).startswith("wrapper.e2e.suite."))

    found = suite_rows(gate)
    add("gate legs: the rows wrapper.e2e.suite.* of the real gate.yml are exactly .linux.1 to .6, .windows.1 to .6 and .windows.control_a%s" % ("" if found == sorted(parts) else ": %s" % [r[0] for r in found]),
        found == sorted(parts))

    # the cells of the Linux distributions, in six rows (ci/required-suites.json of the wrapper, wrapper.e2e.distributions.linux.1 to .6): Linux legs only, one per row,
    # each given the wheel of the core under test before the suite runs
    distro = ["wrapper.e2e.distributions.linux.%d" % i for i in range(1, 7)]
    found = sorted((str(r.get("suite")), str(r.get("leg")), str(r.get("os"))) for r in gate_legs.legs(gate) if str(r.get("suite", "")).startswith("wrapper.e2e.distributions."))
    add("gate legs: the rows wrapper.e2e.distributions.* of the real gate.yml are exactly .linux.1 to .6 on Linux%s" % ("" if found == [(s, "linux-x86_64", "linux") for s in distro] else ": %s" % found),
        found == [(s, "linux-x86_64", "linux") for s in distro])
    order = [s.get("name", "") for s in gate["jobs"]["wrapper-e2e"]["steps"]]
    part = [s for s in gate["jobs"]["wrapper-e2e"]["steps"] if s.get("name", "").startswith("The distribution rows")]
    add("gate legs: the distribution rows get the wheel of the core before the suite step",
        len(part) == 1 and "INVPW_CORE_WHEEL=" in part[0]["run"]
        and part[0]["if"] == "startsWith(matrix.suite, 'wrapper.e2e.distributions.')"
        and order.index(part[0]["name"]) < order.index("The suite - every listed test runs and passes"))

    # the real gate.yml: the control of the fake web
    steps = gate["jobs"]["wrapper-e2e"]["steps"]
    names = [s.get("name", "") for s in steps]
    ctl = [i for i, s in enumerate(steps) if "run_fakeweb.py" in (s.get("run") or "")]
    run = [steps[i]["run"] for i in ctl]
    add("gate legs: the fake web's control has three steps (P2, P4 journey, P4 trace)%s" % ("" if len(ctl) == 3 else ": %d" % len(ctl)), len(ctl) == 3)
    add("gate legs: every control step runs on the candidate's binary and only for the fake web's suite, even after a red suite",
        bool(ctl) and all('--binary "$FF_EXE"' in steps[i]["run"] and "matrix.suite == 'wrapper.e2e.fakeweb'" in steps[i].get("if", "")
                          and "always()" in steps[i].get("if", "") for i in ctl))
    add("gate legs: the control runs P2, the P4 journey and a traced P4 walk",
        any("--profile p2" in r for r in run) and sum("--profile p4" in r for r in run) == 2 and any("--trace" in r for r in run))
    add("gate legs: the control judges the journey and the trace with the wrapper's report",
        any("fakeweb_p4_report.py journey" in r for r in run) and any("fakeweb_p4_report.py trace" in r for r in run))
    verdict = names.index(VERDICT_STEP) if VERDICT_STEP in names else -1
    keep = names.index(KEEP_STEP) if KEEP_STEP in names else -1
    add("gate legs: the control runs after the verdict and before the result is kept", verdict >= 0 and keep >= 0 and bool(ctl) and all(verdict < i < keep for i in ctl))
    # The fake web's reports go to fakeweb/ and an artifact of their own: result/ is what the completeness judge reads, and it takes every JSON
    # file there for a verdict (candidate 44865995733 was red on the three reports alone).
    add("gate legs: the control writes under fakeweb/, never under result/",
        bool(run) and all("fakeweb/fakeweb-" in r and "result/fakeweb" not in r for r in run))
    kept = [s for s in steps if (s.get("with") or {}).get("path") == "fakeweb" and not upload_rule.is_second_attempt(s)]
    add("gate legs: what the fake web wrote is kept in an artifact of its own, only for the fake web's suite",
        len(kept) == 1 and not upload_rule.pair_problems_of(steps, kept[0]) and "matrix.suite == 'wrapper.e2e.fakeweb'" in kept[0].get("if", "") and "always()" in kept[0].get("if", "")
        and not str(kept[0]["with"].get("name", "")).startswith("result-"))
    add("gate legs: the control steps set the environment of the suite step",
        bool(run) and all("INVISIBLE_CORE_AUTOFIX=off INVISIBLE_CORE_PIN=allow" in r and 'INVISIBLE_SEAL_FILE="$PWD/gate.seal.json"' in r
                          and 'INVPW_BINARY_PATH="$FF_EXE"' in r and 'STEALTHFOX_E2E_BINARY="$FF_EXE"' in r for r in run))
    browser = [i for i, s in enumerate(steps) if "playwright install firefox" in (s.get("run") or "")]
    suite = names.index(SUITE_STEP) if SUITE_STEP in names else -1
    add("gate legs: Playwright's own Firefox is installed for the fake web, before the suite",
        len(browser) == 1 and "matrix.suite == 'wrapper.e2e.fakeweb'" in steps[browser[0]].get("if", "") and 0 <= browser[0] < suite)
    # the host oracle's stock control on Windows launches Playwright's own Firefox (run 45121964904: not installed, so the control never ran); only there
    add("gate legs: Playwright's own Firefox is installed for the host oracle on Windows only, before the suite",
        len(browser) == 1 and "(matrix.suite == 'wrapper.e2e.ab_host' && matrix.os == 'windows')" in steps[browser[0]].get("if", "") and 0 <= browser[0] < suite)

    # the A/B oracles (published engine against the candidate: page, network, host): their legs, their longer budget, and their files kept
    ORACLES = ("wrapper.e2e.ab_oracle", "wrapper.e2e.ab_network", "wrapper.e2e.ab_host")
    CRASH = "wrapper.e2e.ab_host_crash"
    for ORACLE in ORACLES:
        add("gate legs: the real gate.yml has a %s leg on Linux and on Windows" % ORACLE, {(ORACLE, "linux"), (ORACLE, "windows")} <= have)
    # the host oracle's recorder: a leg of its own on Linux only, under its own row id (the verdict of the suite step judges it as that row)
    # The fake web's controls run on a machine of their own: for each of its legs one row runs the suite and one the controls, and no control is lost between them
    fw = [r for r in gate_legs.legs(gate) if r.get("suite") == FAKEWEB]
    add("gate legs: each fake web leg has one row for the suite (controls: apart) and one for the controls (controls: only, a suffix of its own)",
        all(sorted(str(r.get("controls")) for r in fw if r.get("leg") == leg) == ["apart", "only"] for leg in ("linux-x86_64", "win-x86_64")) and len(fw) == 4
        and all(bool(r.get("suffix")) == (r.get("controls") == "only") for r in fw))
    kept_results = [s for s in steps if str(s.get("name", "")).startswith(KEEP_STEP)]
    add("gate legs: only the controls' row skips the suite, its verdict and the kept result, and only the suite's row skips the controls",
        "matrix.controls != 'only'" in steps[suite].get("if", "") and '[ "${{ matrix.controls }}" != only ] || {' in (steps[verdict].get("run") or "") and len(kept_results) == 2
        and all("matrix.controls != 'only'" in s.get("if", "") for s in kept_results)
        and bool(ctl) and all("matrix.controls != 'apart'" in steps[i].get("if", "") and "matrix.controls != 'only'" not in steps[i].get("if", "") for i in ctl))
    crash_rows = [r for r in gate_legs.legs(gate) if r.get("suite") == CRASH]
    add("gate legs: the real gate.yml has a %s leg on Linux and none on Windows (the row is linux_only)" % CRASH,
        (CRASH, "linux") in have and (CRASH, "windows") not in have and len(crash_rows) == 1 and crash_rows[0].get("kind") == "linux")
    add("gate legs: the %s leg has 35 minutes (its test's own guard and the setup), and the job reads its budget from the leg" % CRASH,
        len(crash_rows) == 1 and int(crash_rows[0].get("timeout", 0)) == 35
        and str(gate["jobs"]["wrapper-e2e"].get("timeout-minutes", "")).replace(" ", "") == "${{matrix.timeout||25}}")
    oracle_rows = [r for r in gate_legs.legs(gate) if r.get("suite") in ORACLES]
    add("gate legs: the oracles' legs have more than the default 25 minutes, and the job reads its budget from the leg",
        len(oracle_rows) == 2 * len(ORACLES) + 5 and all(int(r.get("timeout", 0)) > 25 for r in oracle_rows)
        and str(gate["jobs"]["wrapper-e2e"].get("timeout-minutes", "")).replace(" ", "") == "${{matrix.timeout||25}}")
    # the network legs: the test's guard with a candidate (3285 s, the measured run plus 25%) and the job's own steps fit with room for a slow runner (runs 45121964904, 45153612447)
    net_rows = [r for r in gate_legs.legs(gate) if r.get("suite") == "wrapper.e2e.ab_network"]
    add("gate legs: the network oracle's legs have 75 minutes (its guard of 3285 s with a candidate and the job's steps)",
        len(net_rows) == 6 and all(int(r.get("timeout", 0)) == 75 for r in net_rows))
    # the parts of the network oracle: the three of each system, and one job puts them together and judges them
    add("gate legs: the network oracle runs the parts 1/3, 2/3 and 3/3 on each system, parts 2 and 3 with a suffix of their own",
        sorted((r.get("os"), r.get("part"), r.get("suffix", "")) for r in net_rows)
        == sorted((o, "%d/3" % i, "" if i == 1 else "-part%d" % i) for o in ("linux", "windows") for i in (1, 2, 3))
        and gate["jobs"]["wrapper-e2e"].get("env", {}).get("AB_NETWORK_PART") == "${{ matrix.part }}")
    done = gate["jobs"]["wrapper-e2e-complete"]["steps"]
    joins = [s for s in done if "ci_ab_network.py ab-join --candidate" in str(s.get("run", ""))]
    fetched = sorted(str((s.get("with") or {}).get("pattern")) for s in done if "download-artifact" in str(s.get("uses", "")) and not download_rule.is_second_attempt(s))
    add("gate legs: the job of the verdict joins the parts of the network oracle on both systems, red when a system has none, even after another red step",
        len(joins) == 1 and joins[0].get("if") == "${{ always() }}" and not joins[0].get("continue-on-error")
        and "for os in linux windows; do" in joins[0]["run"] and 'red=1; continue' in joins[0]["run"] and 'exit "$red"' in joins[0]["run"]
        and fetched == ["evidence-wrapper.e2e.coherence.*", "part-result-wrapper.e2e.doh-part*-windows", "result-*", "wrapper.e2e.ab_network*-linux", "wrapper.e2e.ab_network*-windows",
                            "{wrapper.e2e.ab_host-linux,wrapper.e2e.ab_host-part2-linux}"])
    # the coherence bench on every value: four blocks of seeds on each system, and the job of the verdict judges the eight legs' readings once, every seed
    coherence = sorted((r.get("suite"), r.get("os")) for r in gate_legs.legs(gate) if str(r.get("suite", "")).startswith("wrapper.e2e.coherence."))
    add("gate legs: the coherence bench runs its blocks .1 to .4 on Linux and on Windows",
        coherence == [("wrapper.e2e.coherence.%d" % i, o) for i in (1, 2, 3, 4) for o in ("linux", "windows")])
    judges = [s for s in done if "coherence-readings --all-values" in str(s.get("run", ""))]
    add("gate legs: the job of the verdict judges the coherence readings on every value, even after another red step, and nothing lets it pass",
        len(judges) == 1 and judges[0].get("if") == "${{ always() }}" and not judges[0].get("continue-on-error")
        and "exit 0" in judges[0]["run"].split("if [ \"$listed\" = 0 ]; then", 1)[-1].split("fi", 1)[0]
        and judges[0]["run"].rstrip().endswith('python "$JUDGE" coherence-readings --all-values'))
    # the parts of the host oracle: two on Linux, the whole run on Windows (its stock control is of one run), and one join that judges them
    host_rows = [r for r in gate_legs.legs(gate) if r.get("suite") == "wrapper.e2e.ab_host"]
    add("gate legs: the host oracle runs the parts 1/2 and 2/2 on Linux and whole on Windows, the second part with a suffix of its own",
        sorted((r.get("os"), r.get("part", ""), r.get("suffix", "")) for r in host_rows) == [("linux", "1/2", ""), ("linux", "2/2", "-part2"), ("windows", "", "")]
        and gate["jobs"]["wrapper-e2e"].get("env", {}).get("AB_HOST_PART") == "${{ matrix.part }}")
    joins = [s for s in done if "ci_ab_host.py ab-join --candidate" in str(s.get("run", ""))]
    add("gate legs: the job of the verdict joins the parts of the host oracle, red when there is none, even after another red step",
        len(joins) == 1 and joins[0].get("if") == "${{ always() }}" and not joins[0].get("continue-on-error")
        and "parts=(ab-parts-host/*/ab-host)" in joins[0]["run"] and "has no part on linux\"; exit 1;" in joins[0]["run"])
    # a suite cut by files: every part is a leg with a suffix (no result-* of its own), and the job of the verdict joins them and judges the whole once
    doh = sorted((r.get("files", ""), r.get("suffix", "")) for r in gate_legs.legs(gate) if r.get("suite") == "wrapper.e2e.doh" and r.get("os") == "windows")
    whole = [s for s in done if "suite_parts.py join --dir suite-parts/doh-windows --parts 2" in str(s.get("run", ""))]
    add("gate legs: the DoH suite on Windows runs in the parts 1/2 and 2/2, and the job of the verdict judges it once over both",
        doh == [("1/2", "-part1"), ("2/2", "-part2")] and len(whole) == 1 and not whole[0].get("continue-on-error")
        and "set -euo pipefail" in whole[0]["run"] and whole[0]["run"].count('"$JUDGE" judge ') == 1)
    runs = "\n".join(str(s.get("run", "")) for s in gate["jobs"]["wrapper-e2e"]["steps"])
    add("gate legs: a part of a suite runs its own files and judges nothing",
        'suite_parts.py split --args result/args.txt --part "${{ matrix.files }}"' in runs
        and 'suite_parts.py record --part "${{ matrix.files }}"' in runs)
    kept = [s for s in gate["jobs"]["wrapper-e2e"]["steps"] if str((s.get("with") or {}).get("name", "")).endswith("-${{ matrix.os }}") and (s.get("with") or {}).get("path") == "result"]
    add("gate legs: only the first part's junit is kept as result-*: one suite has one verdict",
        bool(kept) and all(str(s["with"]["name"]).startswith("${{ matrix.suffix && 'part-result' || 'result' }}-") for s in kept))
    # the host oracle's laboratory on Windows: the location service of the runner is turned on before the suite (run 45153612447: off and denied, the stock control stood still)
    location = [i for i, s in enumerate(steps) if s.get("name") == "Turn on the Windows location service of the runner (the laboratory of the geolocation step)"]
    loc_run = steps[location[0]].get("run", "") if location else ""
    add("gate legs: the location service of the runner is turned on for the host oracle on Windows only, before the suite, and a setting that does not hold is red",
        len(location) == 1 and steps[location[0]].get("if", "") == "matrix.suite == 'wrapper.e2e.ab_host' && matrix.os == 'windows'"
        and steps[location[0]].get("shell") == "pwsh" and 0 <= location[0] < suite
        and "Start-Service -Name lfsvc" in loc_run and "-Value 'Allow'" in loc_run and "throw" in loc_run
        # a missing key is created with its parents (-Force; run 45176061220: a parent key of HKCU was not there), and only when it is not there
        and "if (-not (Test-Path $key)) { New-Item -Path $key -Force | Out-Null }" in loc_run and "Get-ItemProperty -Path $key -Name Value" in loc_run)
    # every seed declares a build of 26100 or more: every Windows leg that runs our browser is on windows-latest (build 26100), and the only leg on
    # windows-2022 (build 20348) is the host older than the declared build
    host_win = [r for r in gate_legs.legs(gate) if r.get("suite") == "wrapper.e2e.ab_host" and r.get("os") == "windows"]
    add("gate legs: the host oracle's Windows leg runs on windows-latest (build 26100), a host of the declared build",
        len(host_win) == 1 and host_win[0].get("runner") == "windows-latest")
    on_2022 = [r for r in gate_legs.legs(gate) if r.get("runner") == "windows-2022"]
    add("gate legs: wrapper.e2e.host_floor is the only leg on windows-2022 (build 20348), the host older than the declared build",
        len(on_2022) == 1 and on_2022[0].get("suite") == "wrapper.e2e.host_floor" and on_2022[0].get("os") == "windows")
    add("gate legs: the location step reads Windows' answer (CheckAccess) before and after and is red unless it is Allowed",
        "AppCapability]::Create('location').CheckAccess()" in loc_run and "CheckAccess(location) before:" in loc_run
        and "if ($after -ne 'Allowed')" in loc_run and loc_run.index("CheckAccess(location) before:") < loc_run.index("Set-ItemProperty"))
    suite_run = steps[suite]["run"] if suite >= 0 else ""
    add("gate legs: the suite step gives the oracles' tests a folder of their own outside result/ (the completeness judge reads every JSON in result/)",
        'export AB_ORACLE_OUT="$PWD/ab-oracle"' in suite_run and "mkdir -p ab-oracle" in suite_run and "result/ab-oracle" not in suite_run)
    oracle_kept = [s for s in steps if (s.get("with") or {}).get("path") == "ab-oracle" and not upload_rule.is_second_attempt(s)]
    add("gate legs: the oracles' dumps and diffs are kept in an artifact of their own per suite and system, after a red suite too, for the oracles' suites only",
        len(oracle_kept) == 1 and not upload_rule.pair_problems_of(steps, oracle_kept[0]) and all("matrix.suite == '%s'" % o in oracle_kept[0].get("if", "") for o in ORACLES + (CRASH,)) and "always()" in oracle_kept[0].get("if", "")
        and str(oracle_kept[0]["with"].get("name")).endswith("-${{ matrix.os }}") and "result-" not in str(oracle_kept[0]["with"]["name"]))
    add("gate legs: the oracles' artifact is kept before the result",
        len(oracle_kept) == 1 and keep >= 0 and steps.index(oracle_kept[0]) < keep and steps.index(oracle_kept[0]) > verdict >= 0)

    # every Linux leg of wrapper-e2e, no list of suites (candidate 50132130413, wrapper.e2e.suite.linux.2: the parent of our browser exited with -11 and no core was left, because the step held only for the four oracles' suites):
    # gdb, elfutils and the kernel's core pattern pointed at INVPW_CORE_DIR, before the suite; strace for the host ones (the case below)
    cores = [s for s in steps if "$RUNNER_TEMP/cores" in str(s.get("run", ""))]
    cond = str(cores[0].get("if", "")) if len(cores) == 1 else ""
    e2e_deps = ((gate["jobs"].get("linux-deps-e2e") or {}).get("with") or {})
    e2e_list = str(e2e_deps.get("packages", "")).split()
    add("gate legs: the cores step of every Linux leg has gdb and elfutils (the linux-deps-e2e list), sets the pattern to $RUNNER_TEMP/cores, exports INVPW_CORE_DIR, on Linux, for every suite (no list of suites), before the suite",
        len(cores) == 1 and cond.strip() == "matrix.kind == 'linux'"
        and {"gdb", "elfutils"} <= set(e2e_list) and "apt-get" not in cores[0]["run"]
        and 'mkdir -p "$RUNNER_TEMP/cores"' in cores[0]["run"] and 'chmod 1777 "$RUNNER_TEMP/cores"' in cores[0]["run"]
        and 'kernel.core_pattern="$RUNNER_TEMP/cores/core.%e.%p.%t"' in cores[0]["run"]
        and 'echo "INVPW_CORE_DIR=$RUNNER_TEMP/cores" >> "$GITHUB_ENV"' in cores[0]["run"] and "matrix.os" not in cond and names.index(cores[0]["name"]) < suite)
    deps = " ".join(str(s.get("run", "")) for s in steps if s.get("name") == "Linux system deps (Firefox runtime libs, a virtual display)")
    add("gate legs: the host oracle's leg and the recorder's leg have strace, as the fontconfig ones (the linux-deps-e2e list, installed by the system deps step of every Linux leg)",
        "strace" in e2e_list and "sudo apt-get $APT install -y --no-download --no-install-recommends $(cat /tmp/linux-deps/roots.txt)" in deps and "linux-deps-e2e" in gate["jobs"]["wrapper-e2e"].get("needs"))

    # a leg first, its row second: a suite the wrapper's list does not have yet is said, not failed, and nothing else is skipped
    listed = [i for i, s in enumerate(steps) if "LISTED=1" in str(s.get("run", ""))]
    guard = '[ "$LISTED" = 1 ] || {'
    guarded = [s.get("name", "") for s in steps if str(s.get("run", "")).lstrip().startswith(guard)]
    add("gate legs: a leg whose suite is not in the wrapper's list is said before the suite, and only the suite, the GeoIP check and the verdict wait for the row",
        len(listed) == 1 and 0 <= listed[0] < suite
        and sorted(guarded) == sorted(["The suite - every listed test runs and passes", "The leg ran with the pinned GeoIP database", "Verdict - required suite"]))

    # ... and a suite that IS listed and reports nothing stays red: the completeness job runs whatever the legs did, on the candidate's list
    comp = gate["jobs"].get("wrapper-e2e-complete", {})
    comp_run = " ".join(str(s.get("run", "")) for s in comp.get("steps", []))
    listed_run = steps[listed[0]]["run"] if len(listed) == 1 else ""
    add("gate legs: a listed suite with no result is red (wrapper-e2e-complete runs always, after the legs, `complete` on the candidate's list), "
        "and a list the leg cannot read is red, never 'not listed'",
        comp.get("needs") in ("wrapper-e2e", ["wrapper-e2e"]) and "always()" in str(comp.get("if", ""))
        and "complete --required ci/required-suites.json" in comp_run
        and "3) " in listed_run and "*) " in listed_run and "exit 1" in listed_run.split("*) ", 1)[-1])

    # the xpcshell leg: our xpcshell tests on the candidate's packaged binary, called from the gate
    xjob = gate["jobs"].get("xpcshell") or {}
    xdoc = yaml.safe_load((WORKFLOWS / "xpcshell.yml").read_text(encoding="utf-8"))
    xlegs = {(l["runner"], l["kind"]) for l in xdoc["jobs"]["xpcshell"]["strategy"]["matrix"]["include"]}
    # (the gate passes no published tag of its own: the one it passes is the published mode's release_tag, empty in a candidate's gate, which then tests the candidate's artifacts;
    # test_published_mode_is_apart.py evaluates the call with the new inputs empty)
    add("gate legs: the real gate.yml has an xpcshell job that calls xpcshell.yml with the gate's build_run_id (the candidate's artifacts)",
        xjob.get("uses") == "./.github/workflows/xpcshell.yml"
        and xjob.get("with", {}) == {"build_run_id": "${{ inputs.build_run_id }}", "wrapper_ref": "${{ inputs.wrapper_ref }}",
                                     "series_main": "${{ inputs.series_main }}", "core_main": "${{ inputs.core_main }}", "wrapper_main": "${{ inputs.wrapper_main }}",
                                     "published_tag": "${{ inputs.release_tag }}", "release_tag": "${{ inputs.release_tag }}", "base_tag": "${{ inputs.base_tag }}"})
    add("gate legs: the xpcshell job runs on Linux and on Windows, 15 minutes each, and has the read permissions the called workflow needs",
        xlegs == {("ubuntu-24.04", "linux"), ("windows-latest", "win")} and xdoc["jobs"]["xpcshell"]["timeout-minutes"] == 15
        and xjob.get("permissions") == {"actions": "read", "contents": "read"})
    add("gate legs: the xpcshell job binds the gate (no continue-on-error, no `if` that skips it)", "continue-on-error" not in xjob and "if" not in xjob)

    # the real release.yml: the check runs before the node
    release = yaml.safe_load((WORKFLOWS / "release.yml").read_text(encoding="utf-8"))
    rsteps = yaml.safe_load((WORKFLOWS / "checks.yml").read_text(encoding="utf-8"))["jobs"]["tree"]["steps"]
    check = [i for i, s in enumerate(rsteps) if "gate_legs.py" in (s.get("run") or "")]
    add("gate legs: the job `tree` of checks.yml (which the checks job of release.yml calls) runs gate_legs.py on the wrapper's list",
        len(check) == 1 and "--required .wrapper/ci/required-suites.json" in rsteps[check[0]]["run"])
    co = [i for i, s in enumerate(rsteps) if (s.get("with") or {}).get("path") == ".wrapper"]
    w = rsteps[co[0]]["with"] if len(co) == 1 else {}
    add("gate legs: the checks job checks out the wrapper's list at wrapper_ref (main by default) before the check",
        len(co) == 1 and len(check) == 1 and co[0] < check[0] and w.get("repository") == "oss-invisible/playwright"
        and w.get("ref") == "${{ needs.core-ref.outputs.wrapper_commit }}" and "ci/required-suites.json" in w.get("sparse-checkout", ""))
    add("gate legs: the publish and the hook tests judges wait for the checks job green (the py-deps jobs and the build run beside it), which calls checks.yml with the run's wrapper_ref",
        all("checks" in release["jobs"][n]["needs"] and "needs.checks.result == 'success'" in release["jobs"][n]["if"] for n in ("publish", "hook-tests-judge", "hook-tests-judge-reuse"))
        and all(release["jobs"]["py-deps-build-" + n]["needs"] == ["plan", "still-head"] for n in ("core", "mach", "lavapipe"))
        and release["jobs"]["checks"]["uses"] == "./.github/workflows/checks.yml"
        and release["jobs"]["checks"]["with"]["wrapper_ref"] == "${{ needs.plan.outputs.wrapper_commit }}")

    # the command, on a gate without the fake web's legs (what the commit before this one had): red there, green with them
    with tempfile.TemporaryDirectory() as tmp:
        req = Path(tmp) / "required.json"
        req.write_text(json.dumps([_row("a"), _row(FAKEWEB)]), encoding="utf-8")
        old = Path(tmp) / "gate-old.yml"
        old.write_text(yaml.safe_dump(_gate(("a", "linux"), ("a", "windows"))), encoding="utf-8")
        res = _cli(req, old)
        add("gate legs: the command exits 1 and names the two missing legs on a gate without them", res.returncode == 1 and res.stdout.count(FAKEWEB) == 2)
        new = Path(tmp) / "gate-new.yml"
        new.write_text(yaml.safe_dump(_gate(("a", "linux"), ("a", "windows"), (FAKEWEB, "linux"), (FAKEWEB, "windows"))), encoding="utf-8")
        res = _cli(req, new)
        add("gate legs: the command exits 0 and says ok on a gate with them", res.returncode == 0 and res.stdout.startswith("ok:"))
    # the cargo job: the unit tests of OUR Rust in WebRender run on a GitHub runner, and a run in which none of ours ran is red
    out.extend(cargo_cases(gate))
    # the runner's screen on Windows: the wrapper's e2e legs declare 1920x1080 and read it back, as the wrapper's own e2e jobs do
    out.extend(display_cases(gate))
    # the package manifest A/B: the published engine's archives against a build's, a reusable workflow like the cargo one
    out.extend(package_cases(gate))
    # the dual-stack matrix: four Linux legs of two parts each (two labs at the same time), six Windows legs of one part
    out.extend(dualstack_cases(gate))
    # ci-03: no leg of the gate (nor verify-assets, nor linux-deps) reads the index, a mirror or an unchecked archive
    out.extend(ci03_cases())
    return out


def _heredoc(run: str, which: int = 0) -> str:
    """The Python of the `which`th `python - <<'PY'` block of a step's script, as the shell hands it to the interpreter."""
    blocks = re.findall(r"<<'PY'\n(.*?)\n[ \t]*PY\n", run if run.endswith("\n") else run + "\n", re.S)
    return blocks[which]


def _run_python(code: str, args=(), cwd=None, env=None, isolated=True):
    with tempfile.TemporaryDirectory() as tmp:
        script = Path(tmp) / "step.py"
        script.write_text(code, encoding="utf-8")
        return subprocess.run([sys.executable] + (["-I"] if isolated else []) + [str(script), *args], capture_output=True, text=True, cwd=cwd, env=env)


def _fake_house(tmp: Path, core_commit: str, wrapper_commit: str, drift: str = ""):
    """A wheelhouse as py-deps.yml leaves it (two wheels, refs.json) and a site-packages with the same two distributions installed, as pip leaves them: the
    wheel's files in the installed RECORD. `drift` changes one thing: core-commit, wrapper-commit, core-file, core-wheel."""
    import hashlib
    import json
    import zipfile

    house, site = tmp / "py-deps", tmp / "site"
    house.mkdir()
    site.mkdir()
    refs = {}
    for kind, dist, commit in (("core", "invisible_core", core_commit), ("wrapper", "invisible_playwright", wrapper_commit)):
        files = {"%s/__init__.py" % dist: ("VERSION = 1\n" * 3).encode()}
        record = "".join("%s,sha256=%s,%d\n" % (n, hashlib.sha256(b).hexdigest(), len(b)) for n, b in sorted(files.items()))
        wheel = house / ("%s-1.0-py3-none-any.whl" % dist)
        wheel.write_bytes(zipped({**files,
                                  "%s-1.0.dist-info/METADATA" % dist: "Metadata-Version: 2.1\nName: %s\nVersion: 1.0\n" % dist.replace("_", "-"),
                                  "%s-1.0.dist-info/RECORD" % dist: record + "%s-1.0.dist-info/RECORD,,\n" % dist}))
        refs[kind] = {"dist": dist, "wheel": wheel.name, "sha256": hashlib.sha256(wheel.read_bytes()).hexdigest(), "commit": commit, "extras": ""}
        # the installation: the files, and a dist-info whose RECORD has the wheel's lines (and more, as pip writes them)
        for n, b in files.items():
            (site / n).parent.mkdir(exist_ok=True)
            (site / n).write_bytes(b if not (drift == "core-file" and kind == "core") else b + b"# patched\n")
        info = site / ("%s-1.0.dist-info" % dist)
        info.mkdir()
        (info / "METADATA").write_text("Metadata-Version: 2.1\nName: %s\nVersion: 1.0\n" % dist.replace("_", "-"), encoding="utf-8")
        (info / "RECORD").write_text(record + "%s-1.0.dist-info/INSTALLER,,\n%s-1.0.dist-info/RECORD,,\n" % (dist, dist), encoding="utf-8")
    if drift == "core-file":
        # pip records what it wrote: the patched file has another hash than the wheel's line
        info = site / "invisible_core-1.0.dist-info" / "RECORD"
        body = "invisible_core/__init__.py,sha256=%s,%d\n" % (hashlib.sha256(b"VERSION = 1\n" * 3 + b"# patched\n").hexdigest(), 40)
        info.write_text(body + "invisible_core-1.0.dist-info/RECORD,,\n", encoding="utf-8")
    if drift == "core-wheel":
        wheel = house / refs["core"]["wheel"]
        wheel.write_bytes(wheel.read_bytes() + b"\0")
    (house / "refs.json").write_text(json.dumps(refs, indent=2), encoding="utf-8")
    return house, site


def _core_under_test_runs(code: str) -> dict:
    """The assertion of the core under test, run against a fake wheelhouse and a fake installation, in a repository whose HEAD is the wrapper's commit."""
    import os

    sha = "a" * 40
    results = {}
    for drift in ("", "core-commit", "wrapper-commit", "core-file", "core-wheel"):
        with tempfile.TemporaryDirectory() as raw:
            tmp = Path(raw)
            repo = tmp / "wrapper"
            repo.mkdir()
            git = ["git", "-c", "user.name=t", "-c", "user.email=t@users.noreply.github.com"]
            subprocess.run(git + ["init", "-q"], cwd=repo, check=True, capture_output=True)
            (repo / "f").write_text("x", encoding="utf-8")
            subprocess.run(git + ["add", "f"], cwd=repo, check=True, capture_output=True)
            subprocess.run(git + ["commit", "-q", "-m", "x"], cwd=repo, check=True, capture_output=True)
            head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=repo, check=True, capture_output=True, text=True).stdout.strip()
            house, site = _fake_house(tmp, "b" * 40 if drift == "core-commit" else sha, "c" * 40 if drift == "wrapper-commit" else head, drift)
            env = dict(os.environ, RUNNER_TEMP=str(tmp), CORE_REF=sha, PYTHONPATH=str(site))
            results[drift] = _run_python(code, cwd=repo, env=env, isolated=False)
    return results


def ci03_cases() -> list:
    """ci-03 over gate.yml, verify-assets.yml and linux-deps.yml: every pip install reads only the run's wheelhouse (--no-index --find-links, --require-hashes on the lock), the
    core under test is the wheel built from core_ref, Playwright's browser comes from a hash-checked archive, the Ubuntu packages of verify-assets from linux-deps."""
    import yaml

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    gate = yaml.safe_load((WORKFLOWS / "gate.yml").read_text(encoding="utf-8"))
    gate_text = (WORKFLOWS / "gate.yml").read_text(encoding="utf-8")
    verify = yaml.safe_load((WORKFLOWS / "verify-assets.yml").read_text(encoding="utf-8"))
    deps = yaml.safe_load((WORKFLOWS / "linux-deps.yml").read_text(encoding="utf-8"))
    LOCK_INSTALL = 'python -m pip install --quiet --no-index --find-links "$RUNNER_TEMP/py-deps" --require-hashes -r "$RUNNER_TEMP/py-deps/lock.txt"'
    WHEELS_INSTALL = 'python -m pip install --quiet --no-index --no-deps --find-links "$RUNNER_TEMP/py-deps" invisible_core invisible_playwright'
    # The legs of `gate` also install the core's test environment (a venv of its own, from the wheelhouse of py-deps-gate-core: the lock of the core's checks, then the core's wheel), the
    # only two other installs of that job, written exactly: still no index, every hash, no dependency of the wheel.
    CORE_ENV_INSTALLS = ['"$vpy" -m pip install --quiet --no-index --find-links "$RUNNER_TEMP/py-deps-core" --require-hashes -r "$RUNNER_TEMP/py-deps-core/lock.txt"',
                         '"$vpy" -m pip install --quiet --no-index --no-deps --find-links "$RUNNER_TEMP/py-deps-core" invisible_core']

    # --- the wheelhouse of the gate: one call, the wrapper's lock, the two refs -----------------------------------------------------------------------------
    call = gate["jobs"].get("py-deps-gate") or {}
    w = call.get("with") or {}
    add("ci-03 gate.yml: py-deps-gate calls py-deps.yml with the wrapper's gate lock at the wrapper_ref of the run, Python 3.11, the core at core_ref, the wrapper at wrapper_ref with its dev extra, "
        "Linux and Windows",
        call.get("uses") == "./.github/workflows/py-deps.yml" and w.get("lock_repository") == "oss-invisible/playwright" and w.get("lock_ref") == "${{ inputs.wrapper_ref }}"
        and w.get("lock") == "ci/py-lock/gate.txt" and w.get("python") == "3.11" and w.get("name") == "gate" and w.get("core_ref") == "${{ inputs.core_ref }}"
        and w.get("wrapper_ref") == "${{ inputs.wrapper_ref }}" and w.get("wrapper_extras") == "dev" and "core_extras" not in w
        and sorted(re.findall(r"[a-z0-9.-]+", w.get("runners", "")) ) == ["ubuntu-24.04", "windows-latest"])
    for job_name, artifact in (("gate", "py-deps-gate-${{ matrix.kind == 'win' && 'windows' || 'linux' }}"), ("wrapper-e2e", "py-deps-gate-${{ matrix.os }}")):
        job = gate["jobs"][job_name]
        steps = job["steps"]
        need = job.get("needs")
        need = [need] if isinstance(need, str) else list(need or [])
        fetch = [i for i, s in enumerate(steps) if str(s.get("uses", "")).startswith("actions/download-artifact") and (s.get("with") or {}).get("name") == artifact and not download_rule.is_second_attempt(s)]
        lock = [i for i, s in enumerate(steps) if str(s.get("run", "")).strip() == LOCK_INSTALL]
        wheels = [i for i, s in enumerate(steps) if WHEELS_INSTALL in str(s.get("run", ""))]
        pips = [l.strip() for s in steps for l in str(s.get("run", "")).splitlines() if re.search(r"\bpip3?\s+install\b", l) and not l.strip().startswith("#")]
        add("ci-03 gate.yml %s: it needs py-deps-gate, downloads the wheelhouse of its OS, installs the lock with its hashes, then the core and the wrapper wheels by name (no index, no dependency); "
            "no other pip install" % job_name,
            "py-deps-gate" in need and len(fetch) == 1 and len(lock) == 1 and len(wheels) == 1 and fetch[0] < lock[0] < wheels[0]
            and sorted(pips) == sorted([LOCK_INSTALL, WHEELS_INSTALL] + (CORE_ENV_INSTALLS if job_name == "gate" else [])) and (steps[fetch[0]].get("with") or {}).get("path") == "${{ runner.temp }}/py-deps")
    add("ci-03 gate.yml: no install from git or from a version, no direct_url.json: the core under test is read from the wheelhouse's refs.json",
        "git+https" not in gate_text and "direct_url" not in gate_text and "playwright==" not in gate_text and "cryptography==" not in gate_text and gate_text.count("refs.json") >= 2)
    os_values = {r.get("os") for r in gate["jobs"]["wrapper-e2e"]["strategy"]["matrix"]["include"]}
    add("ci-03 gate.yml: every leg of wrapper-e2e names its OS, linux or windows (the wheelhouse artifact is py-deps-gate-<os>)", os_values == {"linux", "windows"})

    # --- the core under test: the same assertion in both jobs, and it is red on every drift --------------------------------------------------------------------
    texts = []
    for job_name in ("gate", "wrapper-e2e"):
        steps = [s for s in gate["jobs"][job_name]["steps"] if WHEELS_INSTALL in str(s.get("run", ""))]
        texts.append(_heredoc(steps[0]["run"]) if len(steps) == 1 else "")
    add("ci-03 gate.yml: the core-under-test assertion of the gate and of the e2e legs is the same code", texts[0] == texts[1] and "refs.json" in texts[0] and "THE CORE UNDER TEST IS NOT core_ref" in texts[0])
    runs = _core_under_test_runs(texts[0]) if texts[0] else {}
    add("ci-03 gate.yml: the assertion is green when the wheelhouse's core is built from core_ref's commit, the wrapper from the checkout's, and the installed files are the wheels'%s"
        % ("" if runs.get("", None) is None or runs[""].returncode == 0 else ": " + runs[""].stderr[-300:]),
        bool(runs) and runs[""].returncode == 0 and "core under test: 1.0 from " + "a" * 40 in runs[""].stdout)
    add("ci-03 gate.yml: the assertion is RED when the core's wheel was built from another commit than core_ref's, naming it",
        bool(runs) and runs["core-commit"].returncode != 0 and "THE CORE UNDER TEST IS NOT core_ref" in runs["core-commit"].stderr and "b" * 40 in runs["core-commit"].stderr)
    add("ci-03 gate.yml: the assertion is RED when the wrapper's wheel was built from another commit than the checkout's",
        bool(runs) and runs["wrapper-commit"].returncode != 0 and "THE WRAPPER UNDER TEST IS NOT THIS CHECKOUT" in runs["wrapper-commit"].stderr)
    add("ci-03 gate.yml: the assertion is RED when what is installed is not the wheel's files (something put another core over it)",
        bool(runs) and runs["core-file"].returncode != 0 and "THE INSTALLED invisible-core IS NOT ITS WHEEL" in runs["core-file"].stderr)
    add("ci-03 gate.yml: the assertion is RED when the wheel in the wheelhouse is not the one the resolver built (sha256)",
        bool(runs) and runs["core-wheel"].returncode != 0 and "THE CORE WHEEL IS NOT THE ONE THE RESOLVER BUILT" in runs["core-wheel"].stderr)

    # --- Playwright's browser: a hash-checked archive, served on the loopback ---------------------------------------------------------------------------------
    pf = gate["jobs"].get("playwright-firefox") or {}
    pf_steps = pf.get("steps") or []
    pf_run = [s for s in pf_steps if "urlopen" in str(s.get("run", ""))]
    pf_code = _heredoc(pf_run[0]["run"]) if len(pf_run) == 1 else ""
    co = [s for s in pf_steps if str(s.get("uses", "")).startswith("actions/checkout")]
    add("ci-03 gate.yml: playwright-firefox reads the wrapper's pin of the archives (ci/py-lock/playwright-browsers.json) at wrapper_ref, on Linux and on Windows, and uploads playwright-firefox-<os>",
        len(co) == 1 and co[0]["with"].get("ref") == "${{ inputs.wrapper_ref }}" and "ci/py-lock/playwright-browsers.json" in co[0]["with"].get("sparse-checkout", "")
        and {(m["os"], m["platform"]) for m in pf["strategy"]["matrix"]["include"]} == {("linux", "ubuntu24.04-x64"), ("windows", "win64")}
        and any((s.get("with") or {}).get("name") == "playwright-firefox-${{ matrix.os }}" for s in pf_steps))
    add("ci-03 gate.yml: playwright-firefox puts TEMP and TMP on D:\\a\\_temp on Windows, as every Windows job",
        "D:\\a\\_temp" in str((pf.get("env") or {}).get("TEMP", "")) and "D:\\a\\_temp" in str((pf.get("env") or {}).get("TMP", "")))
    with tempfile.TemporaryDirectory() as raw:
        tmp = Path(raw)
        (tmp / "wrapper" / "scripts").mkdir(parents=True)
        (tmp / "wrapper" / "scripts" / "playwright_pin.txt").write_text("1.61.0\n", encoding="utf-8")
        env = {"RUNNER_TEMP": str(tmp / "rt"), "PLATFORM": "win64", "SYSTEMROOT": __import__("os").environ.get("SYSTEMROOT", "")}
        missing = _run_python(pf_code, cwd=tmp, env=env) if pf_code else None
        pin = tmp / "wrapper" / "ci" / "py-lock"
        pin.mkdir(parents=True)
        (pin / "playwright-browsers.json").write_text(json.dumps({"playwright": "1.60.0", "platforms": {"win64": [{"path": "builds/firefox/1/firefox-win64.zip", "sha256": "0" * 64}]}}), encoding="utf-8")
        moved = _run_python(pf_code, cwd=tmp, env=env) if pf_code else None
        (pin / "playwright-browsers.json").write_text(json.dumps({"playwright": "1.61.0", "platforms": {"ubuntu24.04-x64": []}}), encoding="utf-8")
        none = _run_python(pf_code, cwd=tmp, env=env) if pf_code else None
        (pin / "playwright-browsers.json").write_text(json.dumps({"playwright": "1.61.0", "platforms": {"win64": [{"path": "builds/../x.zip", "sha256": "0" * 64}]}}), encoding="utf-8")
        badpath = _run_python(pf_code, cwd=tmp, env=env) if pf_code else None
    add("ci-03 gate.yml: playwright-firefox is RED, naming ci/py-lock/playwright-browsers.json, when the wrapper_ref has no such file",
        missing is not None and missing.returncode != 0 and "no wrapper/ci/py-lock/playwright-browsers.json" in missing.stderr)
    add("ci-03 gate.yml: playwright-firefox is RED when the pin is for another Playwright than scripts/playwright_pin.txt, when the platform has no archive, and on a path that is not under builds/",
        moved is not None and moved.returncode != 0 and "is for Playwright 1.60.0" in moved.stderr
        and none is not None and none.returncode != 0 and "no archives for win64" in none.stderr
        and badpath is not None and badpath.returncode != 0 and "not a path under builds/" in badpath.stderr)
    add("ci-03 gate.yml: playwright-firefox compares every download with the pinned sha256 and goes on to another host only when a download FAILS, never on another hash",
        "hashlib.sha256(data).hexdigest()" in pf_code and "if got != sha:" in pf_code and "except Exception" in pf_code and pf_code.count("break") == 1
        and pf_code.index("if got != sha:") > pf_code.index("except Exception"))
    e2e = gate["jobs"]["wrapper-e2e"]
    e2e_steps = e2e["steps"]
    names = [s.get("name", "") for s in e2e_steps]
    cond = "env.STOCK_FIREFOX == '1' || matrix.suite == 'wrapper.e2e.fakeweb' || (matrix.suite == 'wrapper.e2e.ab_host' && matrix.os == 'windows')"
    fetch = [i for i, s in enumerate(e2e_steps) if (s.get("with") or {}).get("name") == "playwright-firefox-${{ matrix.os }}" and not download_rule.is_second_attempt(s)]
    inst = [i for i, s in enumerate(e2e_steps) if re.search(r"\bplaywright install firefox\b", str(s.get("run", "")))]
    suite = names.index(SUITE_STEP)
    install_run = str(e2e_steps[inst[0]].get("run", "")) if len(inst) == 1 else ""
    install_code = _heredoc(install_run) if install_run else ""
    add("ci-03 gate.yml: the e2e legs that need Playwright's Firefox need playwright-firefox, download its archives and let Playwright's installer read them from a server on 127.0.0.1 "
        "(PLAYWRIGHT_DOWNLOAD_HOST), checked first against the pin of the checkout, before the suite",
        "playwright-firefox" in e2e["needs"] and len(fetch) == 1 and len(inst) == 1 and fetch[0] < inst[0] < suite and e2e_steps[fetch[0]].get("if") == cond and e2e_steps[inst[0]].get("if") == cond
        and 'export PLAYWRIGHT_DOWNLOAD_HOST="http://127.0.0.1:$PORT"' in install_run and "--bind 127.0.0.1" in install_run and "hashlib.sha256" in install_code
        and install_run.index("hashlib.sha256") < install_run.index("python -m playwright install firefox") and "trap 'kill \"$SERVER\"" in install_run)
    # the control of the A/B oracles is the published set: its wheels are in the run's wheelhouse (py-deps-gate reads the wrapper's published lock at wrapper_ref, like the gate
    # lock), and each oracle leg installs it into a venv of its own before the suite and hands its python to the oracle in INVPW_PUBLISHED_PYTHON
    pdg = gate["jobs"]["py-deps-gate"]["with"] or {}
    add("ci-03 gate.yml: py-deps-gate's wheelhouse also holds the wheels of the wrapper's published set (layer_locks: ci/py-lock/published.txt), read at the same repository and ref as the gate lock",
        pdg.get("layer_locks") == "ci/py-lock/published.txt" and pdg.get("lock") == "ci/py-lock/gate.txt" and pdg.get("lock_repository") == "oss-invisible/playwright"
        and pdg.get("lock_ref") == "${{ inputs.wrapper_ref }}" and "extra_locks" not in pdg)
    pub = [i for i, s in enumerate(e2e_steps) if "ci_published_set.py" in str(s.get("run", ""))]
    pub_step = e2e_steps[pub[0]] if len(pub) == 1 else {}
    pub_run = str(pub_step.get("run", ""))
    core_under_test = [i for i, s in enumerate(e2e_steps) if str(s.get("name", "")).startswith("The core under test (core_ref, from the wheelhouse)")]
    ab_if = "matrix.suite == 'wrapper.e2e.ab_oracle' || matrix.suite == 'wrapper.e2e.ab_network' || matrix.suite == 'wrapper.e2e.ab_host'"
    add("ci-03 gate.yml: ONE step installs the published set, on the three A/B oracle legs only (page, network, host: both systems; not the host recorder, not any other suite), "
        "after the step that installs the core under test and before the suite",
        len(pub) == 1 and pub_step.get("if") == ab_if and len(core_under_test) == 1 and core_under_test[0] < pub[0] < suite
        and re.findall(r"matrix\.suite == '([^']+)'", pub_step.get("if", "")) == ["wrapper.e2e.ab_oracle", "wrapper.e2e.ab_network", "wrapper.e2e.ab_host"]
        and all({(o, "linux"), (o, "windows")} <= {(r.get("suite"), r.get("os")) for r in gate_legs.legs(gate)} for o in ("wrapper.e2e.ab_oracle", "wrapper.e2e.ab_network", "wrapper.e2e.ab_host")))
    add("ci-03 gate.yml: the published set is installed from the run's wheelhouse into a venv of its own and its python goes to INVPW_PUBLISHED_PYTHON for the later steps; "
        "red with a clear message when it does not install, no continue-on-error",
        len(pub) == 1 and pub_step.get("shell") == "bash" and "set -euo pipefail" in pub_run and not pub_step.get("continue-on-error")
        and 'python scripts/ci_published_set.py install --house "$RUNNER_TEMP/py-deps" --venv "$RUNNER_TEMP/published-set"' in pub_run
        and 'echo "INVPW_PUBLISHED_PYTHON=$PUB" >> "$GITHUB_ENV"' in pub_run and "::error::the published set" in pub_run and pub_run.count("exit 1") == 2
        and pub_run.index("exit 1") < pub_run.index("INVPW_PUBLISHED_PYTHON"))
    add("ci-03 gate.yml: no comment of the gate names a fixed engine of the A/B control (dump-68, firefox-68): the published one is the latest, whatever its number",
        "dump-68" not in gate_text and "firefox-68" not in gate_text)
    flag_step = [s for s in e2e_steps if s.get("name") == "The row says whether the suite needs Playwright's own Firefox"]
    twin_rows = ("wrapper.e2e.stock_twin.dnd", "wrapper.e2e.stock_twin.select", "wrapper.e2e.stock_twin.tooltip", "wrapper.e2e.stock_twin.intersection",
                 "wrapper.e2e.stock_twin.bodies", "wrapper.e2e.stock_twin.worker_canvas", "wrapper.e2e.stock_twin.popup_blocker",
                 "wrapper.e2e.stock_twin.orb", "wrapper.e2e.stock_twin.translations", "wrapper.e2e.stock_twin.ice")
    all_legs = {(r.get("suite"), r.get("os")) for r in gate_legs.legs(gate)}
    fonts_row = "wrapper.e2e.stock_twin.fonts"
    fonts_legs = [r for r in gate_legs.legs(gate) if r.get("suite") == fonts_row]
    add("ci-03 gate.yml: the stock twin is eleven rows: ten (dnd, select, tooltip, intersection, bodies, worker_canvas, popup_blocker, orb, translations, ice) with a Linux and a Windows leg each, and fonts with one Windows leg on windows-11-arm (the image with the font files of the reference set), and no leg of the one row it was",
        all_legs >= {(row, os_) for row in twin_rows for os_ in ("linux", "windows")} and not any(suite_id == "wrapper.e2e.stock_twin" for suite_id, _ in all_legs)
        and len(fonts_legs) == 1 and (fonts_legs[0].get("os"), fonts_legs[0].get("runner")) == ("windows", "windows-11-arm")
        and len([r for r in gate_legs.legs(gate) if str(r.get("suite", "")).startswith("wrapper.e2e.stock_twin")]) == 21)
    add("ci-03 gate.yml: the step before the install reads the row's stock_firefox into STOCK_FIREFOX (every row of the twin says it in the wrapper's list: the legs of .dnd and .intersection get Playwright's Firefox from it alone)",
        len(flag_step) == 1 and "stock_firefox" in str(flag_step[0].get("run", "")) and "STOCK_FIREFOX" in str(flag_step[0].get("run", ""))
        and names.index(flag_step[0]["name"]) < fetch[0])
    retail = [s for s in e2e_steps if str(s.get("name", "")).startswith("Retail Firefox reference") and not download_rule.is_second_attempt(s)]
    retail_run = "\n".join(str(s.get("run", "")) for s in retail)
    # no suite is named: the row of the wrapper's ci/required-suites.json says on which systems its tests read INVPW_RETAIL_FIREFOX (needs_retail; the wrapper's
    # tests/test_a_row_that_runs_a_test_of_the_retail_declares_it.py holds the field to the files of the row); the dual-stack rows are DUALSTACK=1
    retail_if = "env.NEEDS_RETAIL == '1' || env.DUALSTACK == '1'"
    dual_if = "startsWith(matrix.suite, 'wrapper.e2e.dualstack.')"

    def retail_condition_binds(steps):
        # every "Retail Firefox reference" step has exactly retail_if; ONE step writes NEEDS_RETAIL from the row and ONE writes DUALSTACK=1, with exactly dual_if, both
        # before the first retail step and before the suite
        rt = [i for i, st in enumerate(steps) if str(st.get("name", "")).startswith("Retail Firefox reference") and not download_rule.is_second_attempt(st)]
        dual = [i for i, st in enumerate(steps) if 'echo "DUALSTACK=1"' in str(st.get("run", ""))]
        suite_at = [i for i, st in enumerate(steps) if st.get("name") == SUITE_STEP]
        needs = [i for i, st in enumerate(steps) if "NEEDS_RETAIL=" in str(st.get("run", ""))]
        return (len(needs) == 1 and "needs_retail" in str(steps[needs[0]].get("run", "")) and not steps[needs[0]].get("if") and bool(rt) and needs[0] < rt[0] and all(steps[i].get("if") == retail_if for i in rt) and len(dual) == 1 and steps[dual[0]].get("if") == dual_if
                and len(suite_at) == 1 and dual[0] < rt[0] and rt[-1] < suite_at[0])
    r_down = [s for s in retail if str(s.get("uses", "")).startswith("actions/download-artifact@")]
    r_core = [s for s in retail if (s.get("with") or {}).get("repository") == "oss-invisible/core"]
    r_ci = [s for s in retail if (s.get("with") or {}).get("repository") == "${{ github.repository }}"]
    r_verify = [s for s in retail if "retail_ref.py verify" in str(s.get("run", ""))]
    add("ci-03 gate.yml: the legs whose row declares the retail Firefox for their system (needs_retail) and the dual-stack legs, and only they, get the retail Firefox reference before the suite as an artifact of the run's py-deps-gate job, verified again by "
        "retail_ref.py verify (red as \"reference unavailable\", no continue-on-error, no skip), with INVPW_RETAIL_FIREFOX; the leg reads no archive and gate.yml has no actions/cache",
        len(retail) == 4 and all(s.get("if") == retail_if for s in retail) and all(not s.get("continue-on-error") for s in retail if "download-artifact" not in str(s.get("uses", ""))) and not download_rule.problems(gate)
        and names.index(retail[-1]["name"]) < suite and "actions/cache" not in gate_text and "archive.mozilla.org" not in gate_text
        and "py-deps-gate" in e2e["needs"]
        and len(r_down) == 1 and r_down[0]["with"]["name"] == "${{ needs.py-deps-gate.outputs.retail_artifact_prefix }}-${{ matrix.os }}"
        and r_down[0]["with"]["path"] == "${{ runner.temp }}/retail-house"
        and len(r_core) == 1 and r_core[0]["with"]["ref"] == "${{ inputs.core_ref }}" and r_core[0]["with"]["path"] == "core-retail"
        and "scripts/retail/" in r_core[0]["with"]["sparse-checkout"] and "captures/runner/" in r_core[0]["with"]["sparse-checkout"]
        and len(r_ci) == 1 and r_ci[0]["with"]["ref"] == "${{ github.sha }}" and r_ci[0]["with"]["sparse-checkout"] == "/platform/ci/src/scripts/ci/retail_ref.py\n/platform/ci/src/scripts/ci/suite_parts.py\n"
        and r_ci[0]["with"]["path"] == "engine-ci"
        and len(r_verify) == 1 and retail[-1] is r_verify[0] and retail.index(r_verify[0]) > max(retail.index(r_down[0]), retail.index(r_core[0]), retail.index(r_ci[0]))
        and "engine-ci/platform/ci/src/scripts/ci/retail_ref.py verify --core core-retail" in retail_run and "--env INVPW_RETAIL_FIREFOX" in retail_run
        and '--house "$RUNNER_TEMP/retail-house"' in retail_run and retail_run.count("reference unavailable") == 1 and "firefox_build.py" not in retail_run
        and "win64" in str(r_verify[0]["env"]["PLATFORM"]) and "linux-x86_64" in str(r_verify[0]["env"]["PLATFORM"]))
    add("ci-03 gate.yml: the retail steps' condition is exactly NEEDS_RETAIL=1 or DUALSTACK=1 and names no suite, ONE step writes NEEDS_RETAIL from the row's needs_retail and ONE step writes DUALSTACK=1, with `startsWith(matrix.suite, 'wrapper.e2e.dualstack.')`, before the retail steps and the suite",
        retail_condition_binds(e2e_steps))
    def telemetry_host_binds(steps):
        # the line of the telemetry host is written before the suite and taken out after it (always), on the wrapper.e2e.doh legs only, and the root leg of that row runs under a display
        at = [i for i, st in enumerate(steps) if "incoming\\.telemetry" in str(st.get("run", "")) or "incoming.telemetry.mozilla.org" in str(st.get("run", ""))]
        suite_at = [i for i, st in enumerate(steps) if st.get("name") == SUITE_STEP]
        return (len(at) == 2 and len(suite_at) == 1 and at[0] < suite_at[0] < at[1]
                and steps[at[0]].get("if") == "matrix.suite == 'wrapper.e2e.doh'"
                and steps[at[1]].get("if") == "always() && matrix.suite == 'wrapper.e2e.doh'"
                and '[ "${{ matrix.suite }}" = wrapper.e2e.doh ] && PYTEST=(xvfb-run' in str(steps[suite_at[0]].get("run", "")))
    add("ci-03 gate.yml: the telemetry host is at the loopback for the suite of the wrapper.e2e.doh legs only, out again after it, and their root leg has a display", telemetry_host_binds(e2e_steps))
    import copy as _copy
    kept = _copy.deepcopy(e2e_steps)
    next(st for st in kept if str(st.get("name", "")).startswith("The telemetry host is out")).update({"if": "matrix.suite == 'wrapper.e2e.doh'"})
    add("ci-03 gate.yml, known red: a hosts line that a red suite would leave behind is not accepted", not telemetry_host_binds(kept))
    import copy as _copy
    wide = _copy.deepcopy(e2e_steps)
    next(st for st in wide if str(st.get("name", "")).startswith("Retail Firefox reference - the house of the run's")).update({"if": "env.DUALSTACK == '1' || matrix.os == 'linux'"})
    add("ci-03 gate.yml, known red: a retail step with a wider condition (every Linux leg) is not accepted", not retail_condition_binds(wide))
    nodual = _copy.deepcopy(e2e_steps)
    next(st for st in nodual if 'echo "DUALSTACK=1"' in str(st.get("run", ""))).pop("if")
    add("ci-03 gate.yml, known red: DUALSTACK=1 written by a step with no `if` (on every leg) is not accepted", not retail_condition_binds(nodual))
    twice = _copy.deepcopy(e2e_steps)
    twice.insert(0, {"name": "a second writer", "run": 'echo "DUALSTACK=1" >> "$GITHUB_ENV"', "if": dual_if})
    add("ci-03 gate.yml, known red: a second step that writes DUALSTACK=1 is not accepted", not retail_condition_binds(twice))
    # a suite written by hand in the condition, or a condition that no longer reads the row, is red
    for what, changed in (("name a suite", retail_if + " || matrix.suite == 'wrapper.e2e.suite.windows.6'"), ("do not read the row", "env.DUALSTACK == '1'")):
        other = _copy.deepcopy(e2e_steps)
        for st in other:
            if str(st.get("name", "")).startswith("Retail Firefox reference"):
                st["if"] = str(st.get("if", "")).replace(retail_if, changed)
        add("ci-03 gate.yml, known red: retail steps whose condition %s are not accepted" % what, not retail_condition_binds(other))
    # the step that reads the row, run as written against a list of its own: the system of the leg decides, and a listed suite with no row is red
    code = re.search(r'-c "(import json,os; rows = .*)"\s*$', str(flag_step[0].get("run", "")) if flag_step else "", re.M)

    def row_env(suite_id, system, listed="1"):
        import os
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "ci").mkdir()
            (Path(d) / "ci" / "required-suites.json").write_text(json.dumps(
                [{"id": "s.win", "needs_retail": ["windows"], "stock_firefox": True}, {"id": "s.none"}]), encoding="utf-8")
            out = Path(d) / "env"
            got = subprocess.run([sys.executable, "-c", code.group(1)], cwd=d, capture_output=True, text=True,
                                 env=dict(os.environ, SUITE=suite_id, SYSTEM=system, LISTED=listed, GITHUB_ENV=str(out)))
            return got.returncode, out.read_text(encoding="utf-8").split() if out.exists() else []
    add("ci-03 gate.yml: the row's step writes NEEDS_RETAIL=1 only on a system the row declares, 0 for a leg the list does not have yet, and is red for a listed suite with no row",
        bool(code) and row_env("s.win", "windows") == (0, ["STOCK_FIREFOX=1", "NEEDS_RETAIL=1"]) and row_env("s.win", "linux") == (0, ["STOCK_FIREFOX=1", "NEEDS_RETAIL=0"])
        and row_env("s.none", "windows") == (0, ["STOCK_FIREFOX=0", "NEEDS_RETAIL=0"]) and row_env("s.absent", "linux", "0") == (0, ["STOCK_FIREFOX=0", "NEEDS_RETAIL=0"])
        and row_env("s.absent", "linux")[0] != 0)
    resolver = yaml.safe_load((WORKFLOWS / "py-deps.yml").read_text(encoding="utf-8"))
    r_outputs = (resolver.get("on") or resolver.get(True))["workflow_call"]["outputs"]
    add("ci-03 gate.yml: py-deps-gate asks py-deps.yml for the retail Firefox 159.0, and the legs name the artifact and the version from its outputs, which py-deps.yml's retail-ref job uploads",
        (gate["jobs"]["py-deps-gate"]["with"] or {}).get("retail_firefox") == "159.0" and r_verify and r_verify[0]["env"]["VERSION"] == "${{ needs.py-deps-gate.outputs.retail_firefox }}"
        and r_outputs["retail_firefox"]["value"] == "${{ inputs.retail_firefox }}" and r_outputs["retail_artifact_prefix"]["value"].endswith("format('retail-firefox-{0}', inputs.retail_firefox) || '' }}"))
    # the step's own shell, run on a house made with a fake core: green on a good one, red on a house whose build is another file
    import os
    import shutil
    import test_py_deps
    import hashlib
    verify_run = str(r_verify[0].get("run", "")) if r_verify else ""
    py_line = 'PY="$(command -v python3 || command -v python)"'
    with tempfile.TemporaryDirectory() as raw:
        tmp = Path(raw)
        (tmp / "engine-ci" / "platform" / "ci" / "src" / "scripts" / "ci").mkdir(parents=True)
        shutil.copyfile(Path(__file__).resolve().parent / "retail_ref.py", tmp / "engine-ci" / "platform" / "ci" / "src" / "scripts" / "ci" / "retail_ref.py")
        (tmp / "core-retail" / "scripts" / "retail").mkdir(parents=True)
        (tmp / "core-retail" / "captures" / "runner").mkdir(parents=True)
        (tmp / "core-retail" / "scripts" / "retail" / "firefox_build.py").write_text(test_py_deps.FAKE_CORE, encoding="utf-8")
        (tmp / "core-retail" / "captures" / "runner" / "mozilla-release-key.asc").write_text("key", encoding="utf-8")
        (tmp / "core-retail" / "captures" / "runner" / "mozilla-release-key.fingerprint").write_text("F" * 40, encoding="utf-8")
        results = {}
        for label, platform, build, sums_name in (("good", "win64", "installer.exe", "win64/en-US/Firefox Setup 159.0.exe"), ("twin", "linux-x86_64", "firefox.tar.xz", "linux-x86_64/en-US/firefox-159.0.tar.xz")):
            for variant in ("good", "other build"):
                house = tmp / ("rt-%s-%s" % (platform, variant.replace(" ", "")))
                (house / "retail-house").mkdir(parents=True)
                sums = ("%s  %s\n" % (hashlib.sha256(b"Firefox 159.0").hexdigest(), sums_name)).encode("utf-8")
                (house / "retail-house" / "SHA256SUMS").write_bytes(sums)
                (house / "retail-house" / "SHA256SUMS.asc").write_text("GOODSIG " + hashlib.sha256(sums).hexdigest(), encoding="utf-8")
                (house / "retail-house" / build).write_text("Firefox 159.0" if variant == "good" else "Firefox 158.0", encoding="utf-8")
                env = {k: v for k, v in os.environ.items() if k not in ("GITHUB_ENV",)}
                env.update({"RUNNER_TEMP": str(house), "VERSION": "159.0", "PLATFORM": platform, "GITHUB_ENV": str(house / "github.env")})
                script = verify_run.replace(py_line, 'PY="%s"' % sys.executable.replace("\\", "/"))
                done = subprocess.run([shutil.which("bash") or "bash", "-c", script], cwd=tmp, env=env, capture_output=True, text=True, timeout=60) if script != verify_run else None
                results[(platform, variant)] = (done, (house / "github.env").read_text(encoding="utf-8") if (house / "github.env").exists() else None)
    for platform in ("win64", "linux-x86_64"):
        done, text_env = results[(platform, "good")]
        add("ci-03 gate.yml: the leg's verification step is green on a good house (%s) and writes INVPW_RETAIL_FIREFOX=<the binary's path> to GITHUB_ENV%s"
            % (platform, "" if done is not None and done.returncode == 0 else ": " + (done.stderr if done else "the step has no python line")),
            done is not None and done.returncode == 0 and (text_env or "").startswith("INVPW_RETAIL_FIREFOX=") and text_env.rstrip("\n").endswith(("firefox.exe", "firefox")))
        done, other_env = results[(platform, "other build")]
        add("ci-03 gate.yml: the leg's verification step is RED, as reference unavailable, on a house whose build file is another file (%s), and sets nothing" % platform,
            done is not None and done.returncode != 0 and "reference unavailable" in (done.stdout + done.stderr) and other_env is None)
    with tempfile.TemporaryDirectory() as raw:
        tmp = Path(raw)
        env = {"RUNNER_TEMP": str(tmp), "RUNNER_OS": "Windows", "SYSTEMROOT": __import__("os").environ.get("SYSTEMROOT", "")}
        nopin = _run_python(install_code, ["1"], cwd=tmp, env=env) if install_code else None
    add("ci-03 gate.yml: the leg is RED, naming ci/py-lock/playwright-browsers.json, when its checkout has no pin of the archives",
        nopin is not None and nopin.returncode != 0 and "no ci/py-lock/playwright-browsers.json" in nopin.stderr)

    # --- verify-assets.yml ---------------------------------------------------------------------------------------------------------------------------------------
    vtext = (WORKFLOWS / "verify-assets.yml").read_text(encoding="utf-8")
    vj = verify["jobs"]
    vcall = vj.get("py-deps-assets") or {}
    vdeps = vj.get("linux-deps-assets") or {}
    drive = vj["drive"]
    vsteps = drive["steps"]
    vrun = "\n".join(str(s.get("run", "")) for s in vsteps)
    add("ci-03 verify-assets.yml: the Python packages come from the gate lock's wheelhouse (py-deps.yml, the wrapper's ci/py-lock/gate.txt at main, which is the wrapper it checks out), "
        "installed offline with their hashes",
        vcall.get("uses") == "./.github/workflows/py-deps.yml" and vcall["with"].get("lock_repository") == "oss-invisible/playwright" and vcall["with"].get("lock_ref") == "${{ needs.mains.outputs.wrapper_main }}"
        and vcall["with"].get("lock") == "ci/py-lock/gate.txt" and "py-deps-assets" in drive["needs"] and LOCK_INSTALL in vrun
        and any((s.get("with") or {}).get("name") == "py-deps-assets-${{ matrix.kind == 'win' && 'windows' || 'linux' }}" for s in vsteps)
        and not re.search(r"\bpip3?\s+install\b(?!.*--no-index)", vrun) and "playwright==" not in vtext)
    add("ci-03 verify-assets.yml: the Ubuntu packages of Firefox's runtime come from linux-deps.yml (the roots of install-deps from the locked Playwright's table), by name with --no-download; no install-deps",
        vdeps.get("uses") == "./.github/workflows/linux-deps.yml" and vdeps["with"].get("playwright_wrapper_ref") == "${{ needs.mains.outputs.wrapper_main }}" and "linux-deps-assets" in drive["needs"]
        and "install-deps" not in vrun and "sudo apt-get $APT install -y --no-download --no-install-recommends $(cat /tmp/linux-deps/roots.txt)" in vrun
        and "sudo apt-get $APT update" in vrun and "sudo apt-get update" not in vrun
        and any((s.get("with") or {}).get("name") == "${{ needs.linux-deps-assets.outputs.artifact }}" and (s.get("with") or {}).get("path") == "/tmp/linux-deps" for s in vsteps))

    # --- linux-deps.yml: the table is read from the locked wheel ---------------------------------------------------------------------------------------------
    dsteps = deps["jobs"]["debs"]["steps"]
    spec = [s for s in dsteps if s.get("id") == "spec"][0]
    miss = [s for s in dsteps if "apt-get download" in str(s.get("run", ""))][0]
    dco = [s for s in dsteps if str(s.get("uses", "")).startswith("actions/checkout")]
    add("ci-03 linux-deps.yml: the Playwright whose table names install-deps' roots is the wrapper's locked one: its gate lock is checked out, no `pip install playwright`, the one wheel is downloaded "
        "with --require-hashes --no-deps (on a miss only) and coreBundle.js is read from the zip; the stanza is part of the entry's key",
        len(dco) == 1 and dco[0]["with"].get("sparse-checkout") == "ci/py-lock/gate.txt" and "playwright==" not in miss["run"] and not re.search(r"pip3?\s+install", miss["run"])
        and "pip download --quiet --disable-pip-version-check --only-binary=:all: --no-deps --require-hashes" in miss["run"] and "zipfile.ZipFile(wheels[0])" in miss["run"]
        and "playwright/driver/package/lib/coreBundle.js" in miss["run"] and "playwright-lock-stanza: sha256" in spec["run"]
        and miss.get("if") == "steps.restore.outputs.cache-hit != 'true'" and "no ci/py-lock/gate.txt at $PW_REF" in spec["run"])
    code = _heredoc(spec["run"])
    good = "aiohttp==3.9.0 \\\n    --hash=sha256:" + "1" * 64 + "\nplaywright==1.61.0 \\\n    --hash=sha256:" + "2" * 64 + " \\\n    --hash=sha256:" + "3" * 64 + "\npluggy==1.0 \\\n    --hash=sha256:" + "4" * 64 + "\n"
    cases_ = {"good": good, "none": "pluggy==1.0 \\\n    --hash=sha256:" + "4" * 64 + "\n", "nohash": "playwright==1.61.0 \\\n\npluggy==1.0\n",
              "badhash": "playwright==1.61.0 \\\n    --hash=sha256:xyz\n", "open": "playwright==1.61.0 \\\n    --hash=sha256:" + "2" * 64 + " \\\n"}
    got = {}
    with tempfile.TemporaryDirectory() as raw:
        tmp = Path(raw)
        for k, text in cases_.items():
            (tmp / (k + ".txt")).write_text(text, encoding="utf-8")
            got[k] = _run_python(code, [str(tmp / (k + ".txt")), str(tmp / (k + ".out"))])
        stanza = (tmp / "good.out").read_text(encoding="utf-8") if (tmp / "good.out").exists() else ""
    add("ci-03 linux-deps.yml: the playwright stanza is read from the lock (version and every hash, as a requirements file) and the step is RED on a lock with no playwright, with no hash, "
        "a line that is not a hash, or a stanza that does not end",
        got["good"].returncode == 0 and got["good"].stdout.strip() == "1.61.0" and stanza == "playwright==1.61.0 \\\n    --hash=sha256:" + "2" * 64 + " \\\n    --hash=sha256:" + "3" * 64 + "\n"
        and all(got[k].returncode != 0 for k in ("none", "nohash", "badhash", "open")))
    return out


def dualstack_cases(gate: dict) -> list:
    """The dual-stack legs of wrapper-e2e: the matrix has the rows .linux.1 to .7 (root, 15 minutes) and .windows.1 to .7; the step that writes each leg's parts gives the fourteen Linux
    parts 1 to 14 once each, two distinct prefixes to a leg, and the Windows parts i/7 (run, on the lists of the wrapper); the step that makes one junit of the two parts of a Linux leg
    keeps the count of the row (3 + 3 = 6), and is red on a part of another size or a part with no junit."""
    import os
    import shutil

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    job = gate["jobs"]["wrapper-e2e"]
    steps = job["steps"]
    legs = [leg for leg in job["strategy"]["matrix"]["include"] if str(leg.get("suite", "")).startswith("wrapper.e2e.dualstack.")]
    linux = sorted(leg["suite"] for leg in legs if leg.get("os") == "linux")
    windows = sorted(leg["suite"] for leg in legs if leg.get("os") == "windows")
    add("dual-stack: the matrix has the Linux legs .linux.1 to .7 (root, 30 minutes, ubuntu-24.04) and the Windows legs .windows.1 to .7 (30 minutes), and no other",
        linux == ["wrapper.e2e.dualstack.linux.%d" % i for i in (1, 2, 3, 4, 5, 6, 7)] and windows == ["wrapper.e2e.dualstack.windows.%d" % i for i in (1, 2, 3, 4, 5, 6, 7)]
        and all(leg.get("root") is True and leg.get("timeout") == 30 and leg.get("runner") == "ubuntu-24.04" for leg in legs if leg.get("os") == "linux")
        and all(not leg.get("root") and leg.get("timeout") == 30 for leg in legs if leg.get("os") == "windows"))

    renewals = [s for s in steps if "runner_renewals.py" in str(s.get("run", ""))]
    add("dual-stack: one step prints what the program of GitHub wrote about renewing the job, on every dual-stack leg and whatever happened to the job (always)",
        len(renewals) == 1 and renewals[0].get("if") == "always() && env.DUALSTACK == '1'" and str(renewals[0].get("run", "")).strip() == "python scripts/runner_renewals.py")

    rows_step = [s for s in steps if str(s.get("name", "")).startswith("The dual-stack rows - the parts")]
    merge_step = [s for s in steps if str(s.get("name", "")).startswith("The dual-stack leg - the junits of its parts")]
    add("dual-stack: one step writes the parts of a leg and one step makes the junit of its parts, in this order after the suite and before the verdict",
        len(rows_step) == 1 and len(merge_step) == 1
        and [s.get("name") for s in steps].index(rows_step[0]["name"]) < [s.get("name") for s in steps].index(SUITE_STEP) < [s.get("name") for s in steps].index(merge_step[0]["name"]) < [s.get("name") for s in steps].index(VERDICT_STEP))
    if len(rows_step) != 1 or len(merge_step) != 1:
        return out
    rows_run = str(rows_step[0]["run"])
    merge_run = str(merge_step[0]["run"])
    py_line = 'PY="$(command -v python3 || command -v python)"'
    py = sys.executable.replace("\\", "/")
    bash = shutil.which("bash") or "bash"
    ids = ["wrapper.e2e.dualstack.linux.%d" % i for i in (1, 2, 3, 4, 5, 6, 7)] + ["wrapper.e2e.dualstack.windows.%d" % i for i in (1, 2, 3, 4, 5, 6, 7)] + ["wrapper.e2e.other"]

    def parts_of(run: str, suite: str) -> dict:
        """The variables the rows step writes for one leg, run against the list of the wrapper (the seven Linux rows, the seven Windows rows)."""
        with tempfile.TemporaryDirectory() as raw:
            tmp = Path(raw)
            (tmp / "ci").mkdir()
            (tmp / "ci" / "required-suites.json").write_text(json.dumps([{"id": i} for i in ids]), encoding="utf-8")
            (tmp / "temp").mkdir()
            env = {k: v for k, v in os.environ.items() if k not in ("GITHUB_ENV", "DUALSTACK_PREFIXES")}
            env.update({"SUITE": suite, "WRAPPER_REF": "x", "LISTED": "1", "RUNNER_TEMP": str(tmp / "temp"), "GITHUB_ENV": str(tmp / "github.env")})
            done = subprocess.run([bash, "-c", run.replace(py_line, 'PY="%s"' % py)], cwd=tmp, env=env, capture_output=True, text=True)
            written = {}
            if (tmp / "github.env").exists():
                for line in (tmp / "github.env").read_text(encoding="utf-8").splitlines():
                    key, _, value = line.partition("=")
                    written[key] = value
            written["rc"] = done.returncode
            return written

    def linux_cover(run: str):
        """-> (parts 1..14 each exactly once, two distinct prefixes on every leg, DUALSTACK_PARTS = 14)."""
        envs = [parts_of(run, "wrapper.e2e.dualstack.linux.%d" % i) for i in (1, 2, 3, 4, 5, 6, 7)]
        if any(e["rc"] != 0 or "DUALSTACK_LEG_PARTS" not in e for e in envs):
            return False, False, False
        every = sorted(int(p) for e in envs for p in e["DUALSTACK_LEG_PARTS"].split())
        distinct = all(len(e["DUALSTACK_PREFIXES"].split()) == 2 and len(set(e["DUALSTACK_PREFIXES"].split())) == 2 and len(e["DUALSTACK_LEG_PARTS"].split()) == 2 for e in envs)
        return every == list(range(1, 15)), distinct, all(e.get("DUALSTACK_PARTS") == "14" for e in envs)

    covered, distinct, total = linux_cover(rows_run)
    add("dual-stack: the parts of the seven Linux legs, as the step writes them against the wrapper's seven rows, are 1 to 14 of 14, each once (DUALSTACK_PARTS=14)", covered and total)
    add("dual-stack: every Linux leg has two distinct prefixes, one per part, for two labs on the machine", distinct)
    wins = [parts_of(rows_run, "wrapper.e2e.dualstack.windows.%d" % i) for i in (1, 2, 3, 4, 5, 6, 7)]
    add("dual-stack: the Windows legs are one part each, 1/7 to 7/7, with no prefixes and no leg parts",
        [w.get("DUALSTACK_PART") for w in wins] == ["%d/7" % i for i in (1, 2, 3, 4, 5, 6, 7)] and all("DUALSTACK_LEG_PARTS" not in w and "DUALSTACK_PREFIXES" not in w for w in wins))
    overlap = rows_run.replace("$(( (I - 1) * PER_LEG + SLOT ))", "$(( I + SLOT - 1 ))")
    add("dual-stack, known red: a formula whose legs overlap (leg i runs the parts i and i+1) does not cover the parts 1 to 14 once each", overlap != rows_run and not linux_cover(overlap)[0])
    same_prefix = rows_run.replace('PREFIXES="d1 d2"', 'PREFIXES="d1 d1"')
    add("dual-stack, known red: a leg whose two parts share a prefix (one lab for both) is not accepted", same_prefix != rows_run and not linux_cover(same_prefix)[1])
    bad_leg = parts_of(rows_run, "wrapper.e2e.dualstack.linux.8")
    add("dual-stack: a Linux leg above the rows of the list (.linux.8 of seven) is red", bad_leg["rc"] != 0)

    def merged(counts, missing=()):
        """The merge step against fake junits of the parts of leg .linux.2 (the parts 3 and 4): -> (exit code, testcases in the junit it wrote, or None)."""
        with tempfile.TemporaryDirectory() as raw:
            tmp = Path(raw)
            (tmp / "ci").mkdir()
            (tmp / "scripts").mkdir()
            (tmp / "ci" / "required-suites.json").write_text(json.dumps([{"id": "wrapper.e2e.dualstack.linux.2", "os": ["linux"], "min_tests": 6}]), encoding="utf-8")
            (tmp / "scripts" / "ci_verdict.py").write_text(
                "import json\n\ndef effective_rows(path):\n    return json.load(open(path, encoding='utf-8'))\n\n\n"
                "def find_suite(rows, suite, os_name):\n    return next(r for r in rows if r['id'] == suite and os_name in r['os'])\n", encoding="utf-8")
            (tmp / "temp").mkdir()
            (tmp / "report").mkdir()
            for part, count in zip(("3", "4"), counts):
                if part in missing:
                    continue
                cases_xml = "".join('<testcase classname="tests.test_dualstack_matrix_e2e" name="test_%d" time="1"/>' % i for i in range(count))
                (tmp / "temp" / ("dualstack-e2e-%s.xml" % part)).write_text('<?xml version="1.0"?><testsuites><testsuite name="pytest" tests="%d">%s</testsuite></testsuites>' % (count, cases_xml), encoding="utf-8")
            env = {k: v for k, v in os.environ.items()}
            env.update({"SUITE": "wrapper.e2e.dualstack.linux.2", "OS": "linux", "RUNNER_TEMP": str(tmp / "temp"), "DUALSTACK_LEG_PARTS": "3 4", "DUALSTACK_REPORT_DIR": str(tmp / "report")})
            done = subprocess.run([bash, "-c", merge_run.replace(py_line, 'PY="%s"' % py)], cwd=tmp, env=env, capture_output=True, text=True)
            junit = tmp / "result" / "wrapper.e2e.dualstack.linux.2.linux.xml"
            import xml.etree.ElementTree as ET
            count = len(list(ET.parse(junit).getroot().iter("testcase"))) if junit.exists() else None
            kept = sorted(p.name for p in (tmp / "report").glob("part-*/*.xml"))
            return done.returncode, count, kept

    rc, count, kept = merged((3, 3))
    add("dual-stack: the junits of the two parts (3 + 3) make ONE junit of the row's 6 testcases, whole, and the parts' junits are kept with their reports",
        rc == 0 and count == 6 and kept == ["dualstack-e2e-3.xml", "dualstack-e2e-4.xml"])
    rc, count, _ = merged((4, 2))
    add("dual-stack, known red: two parts of 4 and 2 tests (6 in all) are red, as the wrapper's job reads them", rc != 0)
    rc, count, _ = merged((3, 3), missing=("4",))
    add("dual-stack, known red: a part with no junit is red, and the junit that is written holds only the 3 tests that ran", rc != 0 and count == 3)
    return out


def _log(*rows) -> str:
    """What libtest prints for a run: one line per test and the closing line, whose counts follow the rows."""
    passed = sum(1 for _, how in rows if how == "ok")
    failed = sum(1 for _, how in rows if how == "FAILED")
    ignored = sum(1 for _, how in rows if how == "ignored")
    lines = ["running %d tests" % len(rows)] + ["test %s ... %s" % row for row in rows]
    status = "FAILED" if failed else "ok"
    return "\n".join(lines + ["", "test result: %s. %d passed; %d failed; %d ignored; 0 measured; 0 filtered out; finished in 0.00s" % (status, passed, failed, ignored)]) + "\n"


def cargo_cases(gate: dict) -> list:
    import yaml

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    mod_b = "render_backend::stealth_shared_fonts::tests::"
    mdns = "stealth_tests::"
    glean = cargo_oracles.GLEAN_TEST
    assert set(cargo_oracles.OURS) == {mod_b, mdns, glean}
    floor = cargo_oracles.OURS
    rows = ([(mod_b + "t%d" % i, "ok") for i in range(floor[mod_b])] + [(mdns + "t%d" % i, "ok") for i in range(floor[mdns])]
            + [(glean, "ok")] * floor[glean])
    add("cargo: a log with every module of ours at its floor is green", cargo_oracles.judge(_log(*rows)) == [])
    add("cargo: a log with no test of ours is red (cargo itself is green on `0 passed`)", len(cargo_oracles.judge(_log(("tests::other", "ok")))) == len(cargo_oracles.OURS))
    short = [r for r in rows if r != (mod_b + "t0", "ok")]
    add("cargo: a module one test below its floor is red and names the module", any(mod_b in r for r in cargo_oracles.judge(_log(*short))))
    add("cargo: a log without the test of mdns_service (a tree that does not have it: cargo says `0 passed`) is red and names it",
        any(mdns in r for r in cargo_oracles.judge(_log(*[r for r in rows if not r[0].startswith(mdns)]))))
    add("cargo: the test of mdns_service that failed is red",
        any("FAILED" in r for r in cargo_oracles.judge(_log(*[r for r in rows if r[0] != mdns + "t0"], (mdns + "t0", "FAILED")))))
    # the test of upstream's that the glean-core backport carries: a tree without the backport has no such test (cargo says `0 passed`: red, the row is red on the code as
    # vendored), with it the row is green; a failure of it is red
    add("cargo: a log without the glean-core test (the crate as vendored, without the backport: cargo says `0 passed` for the filter) is red and names it",
        any(glean in r for r in cargo_oracles.judge(_log(*[r for r in rows if r[0] != glean]))))
    add("cargo: the glean-core test that failed is red", any("FAILED" in r for r in cargo_oracles.judge(_log(*[r for r in rows if r[0] != glean], (glean, "FAILED")))))
    add("cargo: the glean-core filter is the full path of the one test, a path under its module (dispatcher::test::), and the row's floor is 1",
        cargo_oracles.GLEAN_FILTERS == (glean,) and glean.startswith("dispatcher::test::") and floor[glean] == 1)
    failing = [(rows[0][0], "FAILED")] + rows[1:]
    add("cargo: a test of ours that failed is red", any("FAILED" in r for r in cargo_oracles.judge(_log(*failing))))
    ignored = [(rows[0][0], "ignored")] + rows[1:]
    add("cargo: an ignored test of ours is red, not a smaller green", cargo_oracles.judge(_log(*ignored)) != [])
    add("cargo: a binary that ended FAILED is red even when no line of ours failed",
        cargo_oracles.judge(_log(*rows, ("tests::other", "FAILED"))) != [])
    add("cargo: a log with no `test result:` line (the build died) is red", cargo_oracles.judge("error: could not compile `webrender`\n") != [])
    # the floors are what the sources have: a test added to a module of ours raises the floor, never silently runs unjudged
    wr = ROOT / "gfx" / "wr"
    for mod, rel, head in ((mod_b, "webrender/src/render_backend/stealth_shared_fonts.rs", "mod tests"),):
        text = (wr / rel).read_text(encoding="utf-8")
        body = text.split(head, 1)[1] if head in text else ""
        add("cargo: the floor of %s is the number of #[test] in %s (%d)" % (mod, rel, floor[mod]), body.count("#[test]") == floor[mod])
    # mdns_service: src/stealth_tests.rs is a file of ours (declared in lib.rs by `#[cfg(test)] mod stealth_tests;`), so its floor is held to its count of #[test] too.
    # Where the tree does not have the file (a tree without hooks/fingerprint__webrtc__declared-network) there is nothing to count here, and the job is red (`0 passed`).
    ms = ROOT / "dom" / "media" / "webrtc" / "transport" / "mdns_service" / "src"
    three = "#[test]\nfn a() {}\n#[test]\nfn b() {}\n#[test]\nfn c() {}\n"
    add("cargo: a stealth_tests.rs with a test more than the floor does not match it (the count check below is red on it)", three.count("#[test]") != floor[mdns])
    if (ms / "stealth_tests.rs").exists():
        body = (ms / "stealth_tests.rs").read_text(encoding="utf-8")
        add("cargo: the floor of %s is the number of #[test] in mdns_service/src/stealth_tests.rs (%d)" % (mdns, floor[mdns]), body.count("#[test]") == floor[mdns])
        # the registration form: one line, `#[cfg(test)] mod stealth_tests;` with its marker; without #[cfg(test)] the module would build into the product
        decl = re.compile(r"^#\[cfg\(test\)\] mod stealth_tests;  // STEALTH-HOOK\([\w/\-]+\)$", re.M)
        add("cargo: the registration line is recognised, and the same line without #[cfg(test)] or without its marker is not",
            bool(decl.search("#[cfg(test)] mod stealth_tests;  // STEALTH-HOOK(fingerprint/webrtc/declared-network)\n"))
            and not decl.search("mod stealth_tests;  // STEALTH-HOOK(fingerprint/webrtc/declared-network)\n")
            and not decl.search("#[cfg(test)] mod stealth_tests;\n"))
        add("cargo: lib.rs of mdns_service declares the module of ours, for the tests only, on one registration line (`#[cfg(test)] mod stealth_tests;` and its marker)",
            bool(decl.search((ms / "lib.rs").read_text(encoding="utf-8").replace("\r\n", "\n"))))
    # glean-core: the test the backport carries is in the vendored crate's dispatcher tests, once, as a #[test] fn
    gd = (ROOT / "third_party" / "rust" / "glean-core" / "src" / "dispatcher" / "mod.rs").read_text(encoding="utf-8").replace("\r\n", "\n")
    name = glean.rsplit("::", 1)[1]
    add("cargo: the glean-core test named by the row is a #[test] fn of mod test in glean-core's dispatcher/mod.rs, once (the backport carries it)",
        gd.count("    #[test]\n    fn %s()" % name) == 1 and gd.count("fn %s(" % name) == 1 and "\nmod test {" in gd)
    wb = (wr / "webrender" / "Cargo.toml").read_text(encoding="utf-8")
    gr = (wr / "wr_glyph_rasterizer" / "Cargo.toml").read_text(encoding="utf-8")
    add("cargo: the dev-dependencies the job drops are in the manifests (mozangle once; glutin, glutin-winit, winit)",
        wb.count("\nmozangle = ") == 1 and all(gr.count("\n%s = " % d) == 1 for d in ("glutin", "glutin-winit", "winit")))

    # the real workflows
    text = (WORKFLOWS / "cargo-tests.yml").read_text(encoding="utf-8")
    wf = yaml.safe_load(text)
    on = wf.get("on", wf.get(True)) or {}
    job = wf["jobs"]["cargo-tests"]
    steps = job["steps"]
    run = {s.get("name", ""): str(s.get("run", "")) for s in steps}
    call = gate["jobs"].get("cargo-tests") or {}
    add("cargo: gate.yml has one job that calls cargo-tests.yml, with no `needs` (beside the rest of the gate, never after it)",
        call.get("uses") == "./.github/workflows/cargo-tests.yml" and "needs" not in call and "runs-on" not in call
        and sum(1 for j in gate["jobs"].values() if "cargo-tests.yml" in str(j.get("uses", ""))) == 1)
    add("cargo: cargo-tests.yml is a reusable workflow, and runs on its own only for a push to latitude/*-oracles",
        set(on) == {"workflow_call", "push"} and on["push"].get("branches") == ["latitude/*-oracles"])
    # 18 minutes: the old max of 12m22s plus the glean-core step (2m03 on win, run 45718525016: job 9m41s win, 6m02s linux) is about 14.5 minutes, plus 25%; to be set
    # again to the largest measured time plus 25% when three runs have the third run
    add("cargo: the job has 18 minutes a leg (15 before the glean-core run: its worst case is about 14.5 minutes, plus 25%), on a GitHub runner of each system (the legs' own runners are for compiling)",
        job.get("timeout-minutes") == 18 and {r["runner"] for r in job["strategy"]["matrix"]["include"]} == {"ubuntu-24.04", "windows-latest"}
        and "latitude-" not in str(job.get("runs-on")) and "self-hosted" not in text)
    add("cargo: no cache is written (a target/ entry would evict release.yml's compile cache) and none is restored",
        "actions/cache" not in text and "Swatinem" not in text and "SCCACHE" not in text)
    tree = [n for n in run if "engine.py materialize" in run[n]]
    add("cargo: the tree is the materialized series (checked against UPSTREAM.json) into a repository whose sparse checkout, gfx/wr and the scripts, is set before",
        len(tree) == 1 and run[tree[0]].index("git sparse-checkout set --no-cone") < run[tree[0]].index("engine.py materialize --into .")
        and "'/gfx/wr/'" in run[tree[0]] and job["env"].get("MSYS_NO_PATHCONV") == "1")
    rust = [n for n in run if "upstream_toolchain.py" in run[n]]
    add("cargo: the Rust is the retail's release for this tree (the build's own script), not the runner's",
        len(rust) == 1 and "rust-version" in run[rust[0]] and "rustup default" in run[rust[0]])
    test = [s for s in steps if "cargo test -p" in str(s.get("run", ""))]
    cmd = str(test[0]["run"]) if len(test) == 1 else ""
    add("cargo: one cargo test, on the lib tests of webrender, filtered to our module and to nothing else, failing with cargo's own exit code",
        len(test) == 1 and "-p webrender --lib" in cmd and "wr_glyph_rasterizer" not in cmd and "set -o pipefail" in cmd
        and cmd.split(" -- ", 1)[-1].split(" 2>&1")[0].split() == list(cargo_oracles.FILTERS)
        and "continue-on-error" not in test[0] and "if" not in test[0] and "--no-fail-fast" not in cmd and "--workspace" not in cmd)
    verdict = [s for s in steps if "cargo_oracles.py verdict" in str(s.get("run", ""))]
    add("cargo: the verdict reads the log after the tests, even when cargo failed, and cannot be turned off",
        len(verdict) == 1 and len(test) == 1 and steps.index(verdict[0]) > steps.index(test[0]) and "always()" in str(verdict[0].get("if", ""))
        and "continue-on-error" not in verdict[0] and "|| true" not in verdict[0]["run"] and "set +e" not in verdict[0]["run"]
        and "gfx/wr/cargo-test.log" in verdict[0]["run"])
    second = [s for s in steps if "cargo test --lib" in str(s.get("run", "")) and s.get("working-directory") == "dom/media/webrtc/transport/mdns_service"]
    third = [s for s in steps if "cargo test --lib" in str(s.get("run", "")) and s.get("working-directory") == "third_party/rust/glean-core"]
    tcmd = str(third[0]["run"]) if len(third) == 1 else ""
    add("cargo: the test of the glean-core backport has its own cargo run (`--lib`, in third_party/rust/glean-core, standalone: [workspace], the unused dev-dependencies dropped and checked), after mdns_service's, even if that was red",
        len(third) == 1 and len(second) == 1 and steps.index(third[0]) > steps.index(second[0]) and "!cancelled()" in str(third[0].get("if", ""))
        and "set -eo pipefail" in tcmd and "[workspace]" in tcmd and "exit 1" in tcmd and "continue-on-error" not in third[0]
        and all(d in tcmd for d in ("criterion", "pulldown-cmark-to-cmark", "xshell", "yaml-rust2"))
        and "env_logger" not in tcmd and "tempfile" not in tcmd and "ctor" not in tcmd
        and tcmd.split(" -- ", 1)[-1].split(" 2>&1")[0].split() == list(cargo_oracles.GLEAN_FILTERS)
        and "-p " not in tcmd and "--workspace" not in tcmd and "--no-fail-fast" not in tcmd and "tee -a" in tcmd and "gfx/wr/cargo-test.log" in tcmd
        and len(verdict) == 1 and steps.index(verdict[0]) > steps.index(third[0]))
    add("cargo: the sparse tree has the directory of glean-core",
        len(tree) == 1 and "'/third_party/rust/glean-core/'" in run[tree[0]])
    scmd = str(second[0]["run"]) if len(second) == 1 else ""
    add("cargo: the test of mdns_service has its own cargo run (`--lib`, in its directory, standalone: [workspace], no gecko-profiler), after WebRender's, even if that was red",
        len(second) == 1 and len(test) == 1 and steps.index(second[0]) > steps.index(test[0]) and "if" in second[0] and "!cancelled()" in str(second[0]["if"])
        and second[0].get("working-directory") == "dom/media/webrtc/transport/mdns_service" and "set -eo pipefail" in scmd
        and "[workspace]" in scmd and "gecko-profiler" in scmd and "Cargo.lock" in scmd and "continue-on-error" not in second[0]
        and scmd.split(" -- ", 1)[-1].split(" 2>&1")[0].split() == list(cargo_oracles.MDNS_FILTERS)
        and "-p " not in scmd and "--workspace" not in scmd and "--no-fail-fast" not in scmd)
    add("cargo: the second run appends to the log of the first (one verdict reads both), and the verdict runs after it",
        len(second) == 1 and "tee -a" in scmd and "gfx/wr/cargo-test.log" in scmd and len(verdict) == 1 and steps.index(verdict[0]) > steps.index(second[0]))
    add("cargo: the sparse tree has the root Cargo.lock and the directory of mdns_service",
        len(tree) == 1 and "'/Cargo.lock'" in run[tree[0]] and "'/dom/media/webrtc/transport/mdns_service/'" in run[tree[0]])
    drop = [i for i, s in enumerate(steps) if "mozangle" in str(s.get("run", ""))]
    add("cargo: the dev-dependencies are dropped before cargo runs, and the step stops if one is still there",
        len(drop) == 1 and len(test) == 1 and drop[0] < steps.index(test[0]) and "exit 1" in str(steps[drop[0]]["run"]))
    keep = [s for s in steps if (s.get("with") or {}).get("path") == "gfx/wr/cargo-test.log" and not upload_rule.is_second_attempt(s)]
    add("cargo: the log is kept after a red run too", len(keep) == 1 and "always()" in str(keep[0].get("if", "")) and not upload_rule.pair_problems_of(steps, keep[0]))
    return out


# ---------------------------------------------------------------------------------------------------- the runner's screen on Windows

#: The step every Windows leg of the wrapper's e2e carries (wrapper PR 609, run 45730213378 of oss-invisible/playwright): the runner's screen is 1024x768 and the
#: browser window of the e2e is 1936x1048, so the OS cursor cannot be parked outside the window (tests/_os_cursor.py) and a native move for it reaches the page.
DISPLAY_STEP = "The runner's screen is 1920x1080, larger than the browser window is tall (read back)"
DISPLAY_SET = "Set-DisplayResolution -Width 1920 -Height 1080 -Force"
DISPLAY_READBACK = "if ($b.Width -lt 1920 -or $b.Height -lt 1080) {"


def _condition(expr, leg: dict) -> bool:
    """The `if:` of a step for one leg of the matrix: the forms gate.yml uses (`matrix.<key>`, ==, &&, ||, !, startsWith)."""
    if expr is None:
        return True
    text = str(expr).strip()
    if text.startswith("${{") and text.endswith("}}"):
        text = text[3:-2].strip()
    text = re.sub(r"startsWith\(\s*matrix\.(\w+)\s*,\s*('[^']*')\s*\)", lambda m: "(str(leg.get(%r, '')).startswith(%s))" % (m.group(1), m.group(2)), text)
    text = re.sub(r"matrix\.(\w+)", lambda m: "leg.get(%r)" % m.group(1), text)
    text = text.replace("&&", " and ").replace("||", " or ")
    text = re.sub(r"!(?!=)", " not ", text)
    return bool(eval(text, {"__builtins__": {}, "str": str}, {"leg": leg}))


def display_problems(job: dict) -> list:
    """What is wrong with the screen step of a job like `wrapper-e2e`: every Windows leg whose suite is a wrapper.e2e.* one runs a step of exactly that name and body, before the
    step of the suite, and no Linux leg runs it; the read-back exits 1 below 1920x1080."""
    steps = job.get("steps") or []
    legs = [leg for leg in job["strategy"]["matrix"]["include"]]
    named = [s for s in steps if s.get("name") == DISPLAY_STEP]
    suite_at = next((i for i, s in enumerate(steps) if str(s.get("name", "")).startswith(SUITE_STEP)), -1)
    found = []
    if len(named) != 1:
        return ["the job has %d steps named %r, one is expected" % (len(named), DISPLAY_STEP)]
    step = named[0]
    body = str(step.get("run", ""))
    if step.get("shell") != "pwsh":
        found.append("the step does not run in pwsh")
    if DISPLAY_SET not in body:
        found.append("the step does not set the mode with `%s`" % DISPLAY_SET)
    if DISPLAY_READBACK not in body or "exit 1" not in body.split(DISPLAY_READBACK, 1)[-1] or "Write-Error" not in body.split(DISPLAY_READBACK, 1)[-1]:
        found.append("the read-back does not fail (Write-Error, exit 1) below 1920x1080")
    if "VirtualScreen" not in body:
        found.append("the screen is not read back from the VirtualScreen")
    if suite_at < 0 or steps.index(step) > suite_at:
        found.append("the step is not before the step of the suite")
    for leg in legs:
        windows_e2e = leg.get("os") == "windows" and str(leg.get("suite", "")).startswith("wrapper.e2e.")
        runs = _condition(step.get("if"), leg)
        if windows_e2e and not runs:
            found.append("the Windows leg %s does not run it" % leg.get("suite"))
        if not windows_e2e and runs:
            found.append("the leg %s (%s) runs it, and is not a Windows wrapper.e2e leg" % (leg.get("suite"), leg.get("os")))
    return found


def display_cases(gate: dict) -> list:
    import copy

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    job = gate["jobs"]["wrapper-e2e"]
    legs = job["strategy"]["matrix"]["include"]
    windows_e2e = [l["suite"] for l in legs if l.get("os") == "windows" and str(l["suite"]).startswith("wrapper.e2e.")]
    add("screen: gate.yml has Windows wrapper.e2e legs (the step is for them)", len(windows_e2e) >= 10)
    add("screen: every Windows wrapper.e2e leg of gate.yml has the step, in the right place, and no other leg has it: %s" % (", ".join(display_problems(job)) or "ok"),
        display_problems(job) == [])
    add("screen: the wrapper.unit.* legs of Windows, which run no browser, do not get it", any(str(l["suite"]).startswith("wrapper.unit.") and l.get("os") == "windows" for l in legs)
        and not any(_condition(next(s for s in job["steps"] if s.get("name") == DISPLAY_STEP).get("if"), l) for l in legs if str(l["suite"]).startswith("wrapper.unit.")))

    def mutated(change):
        j = copy.deepcopy(job)
        change(j)
        return display_problems(j)

    def drop(j):
        j["steps"] = [s for s in j["steps"] if s.get("name") != DISPLAY_STEP]

    def late(j):
        step = next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)
        j["steps"].remove(step)
        j["steps"].append(step)

    def weak(j):
        step = next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)
        step["run"] = step["run"].replace("$b.Width -lt 1920 -or $b.Height -lt 1080", "$b.Width -lt 1024 -or $b.Height -lt 768")

    def no_exit(j):
        step = next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)
        step["run"] = step["run"].replace("exit 1", "")

    def other_mode(j):
        step = next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)
        step["run"] = step["run"].replace("-Width 1920 -Height 1080", "-Width 1280 -Height 1024")

    def renamed(j):
        next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)["name"] = "The runner's screen"

    def everywhere(j):
        next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP).pop("if")

    def linux_only(j):
        next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)["if"] = "matrix.os == 'linux'"

    def one_leg_short(j):
        next(s for s in j["steps"] if s.get("name") == DISPLAY_STEP)["if"] = "matrix.os == 'windows' && matrix.suite != 'wrapper.e2e.page'"

    add("screen: a job without the step is red", mutated(drop) != [])
    add("screen: the step after the suite is red", mutated(late) != [])
    add("screen: a read-back that accepts 1024x768 is red", mutated(weak) != [])
    add("screen: a read-back that does not exit 1 is red", mutated(no_exit) != [])
    add("screen: another mode than 1920x1080 is red", mutated(other_mode) != [])
    add("screen: another name is red", mutated(renamed) != [])
    add("screen: the step on every leg, Linux included, is red", mutated(everywhere) != [])
    add("screen: the step for Linux only is red", mutated(linux_only) != [])
    add("screen: a Windows wrapper.e2e leg without it is red and names it", any("wrapper.e2e.page" in p for p in mutated(one_leg_short)))
    return out


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


def package_cases(gate: dict) -> list:
    import yaml

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    text = (WORKFLOWS / "package-ab.yml").read_text(encoding="utf-8")
    wf = yaml.safe_load(text)
    on = wf.get("on", wf.get(True)) or {}
    job = wf["jobs"]["package-ab"]
    steps = job["steps"]
    call = gate["jobs"].get("package-ab") or {}
    add("package-ab: gate.yml has one job that calls package-ab.yml, with no `needs` and no runner of its own, passing the build's run and the published tag",
        call.get("uses") == "./.github/workflows/package-ab.yml" and "needs" not in call and "runs-on" not in call and "steps" not in call
        and sum(1 for j in gate["jobs"].values() if "package-ab.yml" in str(j.get("uses", ""))) == 1
        # (the published mode's base, base_tag, is empty in a candidate's gate: the published tag is then the gate's own, as it was)
        and (call.get("with") or {}) == {"build_run_id": "${{ inputs.build_run_id }}", "published_tag": "${{ inputs.published_tag || inputs.base_tag }}",
                                                 "series_main": "${{ inputs.series_main }}", "core_main": "${{ inputs.core_main }}", "wrapper_main": "${{ inputs.wrapper_main }}"})
    add("package-ab: the call can read the other run's artifacts and the release (actions: read, contents: read), and writes nothing",
        call.get("permissions") == {"actions": "read", "contents": "read"} and wf.get("permissions") == {"actions": "read", "contents": "read"})
    inputs = (on.get("workflow_call") or {}).get("inputs") or {}
    add("package-ab: package-ab.yml is a reusable workflow (build_run_id, published_tag empty - the latest published, candidate_tag empty), and runs on its own only for a push to latitude/*-oracles",
        set(on) == {"workflow_call", "push"} and on["push"].get("branches") == ["latitude/*-oracles"] and set(inputs) == {"build_run_id", "published_tag", "candidate_tag", "series_main", "core_main", "wrapper_main"}
        and inputs["published_tag"].get("default") == "" and inputs["candidate_tag"].get("default") == ""
        # the three mains the run pinned are required from a caller (a push has none: the job `mains` resolves them); no other input is
        and not any("required" in i for n, i in inputs.items() if not n.endswith("_main")) and all(inputs[n].get("required") is True for n in ("series_main", "core_main", "wrapper_main")))
    mode = ((job.get("strategy") or {}).get("matrix") or {}).get("mode", "")
    add("package-ab: a push runs two legs of the job, the A/B of two releases (the latest against the one before it) and the A/A of the latest with itself; a call with candidate_tag is the A/A alone; the gate's call is the A/B alone",
        (job["strategy"].get("fail-fast") is False) and '["ab","tag"]' in mode and "github.event_name == 'push'" in mode and "inputs.candidate_tag != '' && '[\"tag\"]'" in mode
        and mode.rstrip(" }").endswith("'[\"ab\"]')")
        and job["env"].get("CAND_TAG") == "${{ matrix.mode == 'tag' && (inputs.candidate_tag || inputs.published_tag) || '' }}")
    add("package-ab: a call uses the run the gate passed, else this run's own (never a run id written in the workflow); the published engine is the input, else the latest published",
        job["env"].get("BUILD_RUN_ID") == "${{ inputs.build_run_id || github.run_id }}" and job["env"].get("TAG") == "${{ inputs.published_tag }}")
    latest = [s for s in steps if "published_release.py" in str(s.get("run", ""))]
    add("package-ab: the resolver step runs only when published_tag is empty, writes TAG (and CAND_TAG of the A/A, and of the A/B of two releases on its own push, with --rank 2 for the base) to GITHUB_ENV, has the token",
        len(latest) == 1 and latest[0].get("if") == "inputs.published_tag == ''" and 'echo "TAG=$BASE" >> "$GITHUB_ENV"' in latest[0]["run"]
        and 'echo "CAND_TAG=$LATEST" >> "$GITHUB_ENV"' in latest[0]["run"] and "--rank 2" in latest[0]["run"] and latest[0]["env"].get("GH_TOKEN") == "${{ github.token }}"
        and "engine-series/platform/ci/src/scripts/ci/published_release.py" in latest[0]["run"])
    add("package-ab: 15 minutes on a GitHub runner, never a runner of a leg",
        job.get("timeout-minutes") == 15 and job.get("runs-on") == "ubuntu-24.04" and "latitude-" not in text and "self-hosted" not in text)
    # the candidate's artifacts, of the run named by BUILD_RUN_ID (the wheelhouse of the job's py-deps call is this run's own: no run-id)
    down = [s for s in steps if str(s.get("uses", "")).startswith("actions/download-artifact") and "run-id" in (s.get("with") or {})]
    add("package-ab: the candidate is the asset-* of both legs and the source-commit of one run, read with the token when it is another run's",
        [(s["with"]["name"]) for s in down] == ["asset-linux-x86_64", "asset-win-x86_64", "source-commit"]
        and all(s["with"]["run-id"] == "${{ env.BUILD_RUN_ID }}" and "github.run_id" in s["with"]["github-token"] for s in down))
    built = [s for s in down if s["with"]["name"] == "source-commit"]
    add("package-ab: a build that recorded no source-commit is not an error of the download, the run's head_sha is the series commit",
        built[0].get("continue-on-error") is True and "series-commit.txt" in text and ".head_sha" in text)
    pub = [s for s in steps if s.get("id") == "published"]
    add("package-ab: the resolver step comes before the published download",
        len(latest) == 1 and len(pub) == 1 and steps.index(latest[0]) < steps.index(pub[0]))
    add("package-ab: the published release is checked against checksums.txt and its seal before anything is compared",
        len(pub) == 1 and "sha256sum -c checksums.txt" in pub[0]["run"] and pub[0]["run"].index("sha256sum -c") < pub[0]["run"].index("seal-check")
        and steps.index(pub[0]) < steps.index(down[0]))
    rel = [s for s in steps if s.get("id") == "candidate_release"]
    add("package-ab: the candidate release of the A/A is checked against its own checksums.txt and seal too, and only the legs of a tag download it; the artifacts of a run only the others",
        len(rel) == 1 and rel[0].get("if") == "env.CAND_TAG != ''" and "sha256sum -c checksums.txt" in rel[0]["run"] and "seal-check candidate-release" in rel[0]["run"]
        and "--output-name candidate_series_commit" in rel[0]["run"] and steps.index(rel[0]) < steps.index(down[0])
        and all(d.get("if") == "env.CAND_TAG == ''" for d in down))
    ab = [s for s in steps if ' compare "out/published' in str(s.get("run", ""))]
    cmd = str(ab[0]["run"]) if len(ab) == 1 else ""
    add("package-ab: the commits of the diff are fetched when this checkout lacks them, then explain, and one compare per leg whose red makes the step red",
        len(ab) == 1 and cmd.index("fetch --no-tags --depth=1 origin") < cmd.index(" explain ") < cmd.index(" compare ") and "FROM: ${{ steps.published.outputs.series_commit }}" in text
        and "|| RED=1" in cmd and 'exit "$RED"' in cmd and "continue-on-error" not in ab[0] and "if" not in ab[0] and "linux-x86_64 win-x86_64" in cmd)
    add("package-ab: the compare reads the content of both archives (the diff and the proof of build identity), and the A/A, a release with itself, expects that nothing changed",
        '--published-archive "$PUB" --candidate-archive "$1" $EXPECT' in cmd and 'EXPECT="--expect-identical"' in cmd and '[ "$CAND_TAG" = "$TAG" ]' in cmd
        and "CAND_FROM: ${{ steps.candidate_release.outputs.candidate_series_commit }}" in text)
    keep = [s for s in steps if (s.get("with") or {}).get("path") == "out" and not upload_rule.is_second_attempt(s)]
    add("package-ab: the lists and the reports are kept after a red run too", len(keep) == 1 and "always()" in str(keep[0].get("if", "")) and not upload_rule.pair_problems_of(steps, keep[0]) and keep[0]["with"]["name"] == "package-ab${{ matrix.mode == 'tag' && '-aa' || '' }}")
    return out


if __name__ == "__main__":
    sys.exit(main())
