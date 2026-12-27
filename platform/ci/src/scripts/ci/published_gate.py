#!/usr/bin/env python3
"""The proof on a PUBLISHED engine release: what a candidate proves after its build, redone on the bytes users download.

A release `firefox-N` that is published is immutable. A core or a wrapper changed after its publication is proved against those bytes, with the engine identical:
`published-gate.yml` (by hand, from main) runs the gate, the checks and the named hook tests on the release's own archives, with the core and the wrapper it is
given (a 40-character sha each). This script is the part of it that reads GitHub and decides, in four subcommands:

    published_gate.py verify --repo O/R --release-tag firefox-N --core-ref <sha> --wrapper-ref <sha> --event E --ref R --dir D [--github-output F]
    published_gate.py fetch  --repo O/R --release-tag firefox-N --leg <leg> --dir D
    published_gate.py seal   --repo O/R --release-tag firefox-N --dir D
    published_gate.py plan   --run-id I --release-tag firefox-N --series-commit S --wrapper-commit W --core-ref C --assets <file> --out release-plan.json

`verify` is red, in this order, when:
  a. the event is not workflow_dispatch or the ref is not refs/heads/main;
  b. the tag is not firefox-<digits>, or the core or the wrapper is not 40 lower-case hex characters;
  c. the release by tag is a draft, is not immutable, or its tag is not a ref;
  d. an asset, downloaded by its API URL, has another sha256 than the `digest` GitHub gives it (or has none), or a line of checksums.txt names an absent asset or
     another sha256;
  e. the seal.json of the release has another `tag`, a `series_commit` that series-commit.txt does not say, or an archive whose sha256 is not the asset's;
  f. src/invisible_core/seal.json of the core at the given commit is not, byte for byte, the seal.json of the release;
  g. no RELEASE firefox-K with K below N is published (draft false, immutable true): the base of the preferences is the highest such K; a tag with no release, or a
     release that is mutable or a draft, is not a base (the list of releases, never the tag refs);
  h. THE BUILD: among the runs of release.yml at the seal's series commit (the whole list) not exactly ONE satisfies all of: the path of release.yml, its build
     jobs of both legs `success` (every attempt), and its artifacts `asset-<leg>` (by name, not expired) holding the archive of the release with the digest
     of the release. Zero or several is red, with every run seen and the reason it was left out;
  i. THE GTESTS: in that run the gtest jobs of both legs are `success` at every attempt, and the artifacts `gtest-reports-<leg>` (by name) exist and are not
     expired. A report that is gone is red with its expiry date: the published proof of that release can no longer judge its gtests.
Its outputs (--github-output): series_commit, num, base_tag, build_run_id, gtest_filter (the filter that run ran: release-plan.json of its artifact
`release-plan`, else gtest-filter.txt of its `source-commit`), assets (the JSON {asset name: sha256} of every asset of the release, also written to D/assets.json).

`fetch` takes one leg's archive and seal.json of the release by API URL into D, and is red unless the archive's sha256 is the asset's `digest` and the seal's.
`seal` takes seal.json alone, the same way (by API URL, red unless its sha256 is the asset's `digest`), for a job that needs only the series commit of the binary.
Every asset, in `verify`, `fetch` and `seal`, is read by ONE function, `download_asset`.
`plan` writes the record of the run (the artifact `release-plan`) that the core reads: {"run_id", "kind": "published", "release_tag", "series_commit",
"wrapper_commit", "core_ref", "assets"}.

The fields of a release that GitHub lets change after its publication (prerelease, make_latest, name, body) are never read: the script reads draft, immutable,
tag_name, id, the assets with their digest and the tag ref.
Every read of a list is whole (page by page until a page is short) or by exact name (rule ci-06). The GitHub API goes through ONE function, `api(path, query,
accept, dest)` (`gh_api`, which the tests replace), and `gh_api` asks `gh_once`, the only place that runs `gh`. Exit codes: 0 green, 1 a refusal (the line starts
with FAIL and says where, what it saw, what it expected, how to fix), 2 a read that could not be made (never a pass). A read that GitHub answers with 500, 502, 503
or 504, or that gets no answer, is tried 4 times in all, waiting 5, 15 and 45 s, or the Retry-After of GitHub (at most 60 s; a longer one is not waited); a 4xx is
never tried again; exit 2 comes only after the last attempt. An answer that did not arrive whole is no answer: a status line of 2xx followed by a `gh` that exits with an
error (the stream dropped while the body was read) counts as status 0 and is tried again like it.
"""
from __future__ import annotations

import argparse
import datetime
import email.utils
import hashlib
import json
import math
import re
import shutil
import subprocess
import sys
import time
import urllib.parse
import zipfile
from pathlib import Path, PurePosixPath

CORE_REPO = "oss-invisible/core"
PER_PAGE = 100  # GitHub's largest page: a page shorter than this is the last one
LEGS = ("linux-x86_64", "win-x86_64")
BUILD_WORKFLOW_PATH = ".github/workflows/release.yml"
JSON, RAW, ASSET, ZIP = "json", "raw", "asset", "zip"  # what an api() call asks for
ATTEMPTS = 4  # a read GitHub answers with a status of RETRIED, or that gets no answer, is made this many times in all
WAITS = (5, 15, 45)  # seconds before attempts 2, 3 and 4
RETRY_AFTER_MOST = 60  # the most seconds a read waits when GitHub gives a Retry-After: more is not waited
RETRIED = (500, 502, 503, 504)
HEADER_END = re.compile(rb"\r?\n\r?\n")  # the end of the status line and headers that `gh api --include` prints before the body
HEAD_MOST = 1 << 16  # the most bytes of a file that are searched for the end of the headers

TAG = re.compile(r"firefox-(\d+)")
SHA40 = re.compile(r"[0-9a-f]{40}")
SHA256 = re.compile(r"[0-9a-f]{64}")
DIGEST = re.compile(r"sha256:([0-9a-f]{64})")
CHECKSUM_LINE = re.compile(r"([0-9a-f]{64})[ \t]+\*?(\S.*)")

# The endpoints, one place. A list is read by `pages` (whole) or with a name in the query.
RELEASE_BY_TAG = "repos/{repo}/releases/tags/{tag}"
TAG_REF_OF = "repos/{repo}/git/ref/tags/{tag}"
RELEASES = "repos/{repo}/releases"
RELEASE_ASSETS = "repos/{repo}/releases/{id}/assets"
ASSET_BYTES = "repos/{repo}/releases/assets/{id}"
CORE_SEAL = "repos/{repo}/contents/src/invisible_core/seal.json"
BUILD_RUNS = "repos/{repo}/actions/workflows/release.yml/runs"
RUN_JOBS = "repos/{repo}/actions/runs/{id}/jobs"
RUN_ARTIFACTS = "repos/{repo}/actions/runs/{id}/artifacts"
ARTIFACT_ZIP = "repos/{repo}/actions/artifacts/{id}/zip"


class Refusal(Exception):
    """The proof does not hold: where, what was seen, what was expected, and the next thing to do."""

    def __init__(self, where: str, saw: str, expected: str, fix: str):
        super().__init__("FAIL %s: saw %s, expected %s. Fix: %s" % (where, saw, expected, fix))


class ApiError(Exception):
    """The API answered with an error status (404 for a name that is not there); status 0 is no answer at all (a connection error). `retry_after` is the
    seconds GitHub asked to wait (its Retry-After header), or None."""

    def __init__(self, path: str, status: int, message: str = "", retry_after=None):
        super().__init__("%s answered %s %s" % (path, status, message))
        self.path, self.status, self.message, self.retry_after = path, status, message, retry_after


# ------------------------------------------------------------------------------------------------------------------------ the access to GitHub

def split_head(raw: bytes):
    """(status, headers, start of the body) of what `gh api --include` printed: the status line, the headers (names in lower case), a blank line, the body.
    (0, {}, None) when there is no header block."""
    found = HEADER_END.search(raw)
    if not found:
        return 0, {}, None
    lines = raw[:found.start()].decode("latin-1").splitlines()
    status = re.match(r"HTTP/\S+ (\d{3})", lines[0])
    headers = {}
    for line in lines[1:]:
        name, colon, value = line.partition(":")
        if colon:
            headers[name.strip().lower()] = value.strip()
    return int(status.group(1)) if status else 0, headers, found.end()


def retry_after_of(value, now=None):
    """The seconds of a Retry-After header: its digits, or the seconds from `now` (an aware datetime; the present when None) to its HTTP date (at least 0); None
    when it is neither."""
    if value is None:
        return None
    if re.fullmatch(r"[0-9]+", value):
        return int(value)
    try:
        when = email.utils.parsedate_to_datetime(value)
    except (TypeError, ValueError):
        return None
    if when.tzinfo is None:
        when = when.replace(tzinfo=datetime.timezone.utc)
    return max(0, math.ceil((when - (now or datetime.datetime.now(datetime.timezone.utc))).total_seconds()))


def failure(path: str, done, status: int, headers: dict) -> ApiError:
    """The error of a `gh api` that exited with an error, or that printed no header block. A 2xx status line is not an answer when `gh` then failed (the stream
    broke off while the body was read): the status is 0, no answer, and the message keeps what `gh` said."""
    said = done.stderr.decode("utf-8", "replace").strip()
    if not status:
        found = re.search(r"HTTP (\d{3})", said)
        status = int(found.group(1)) if found else 0
    message = said[-300:] or "gh printed no answer"
    if 200 <= status < 300:
        message, status = "the answer broke off after its %d status line (%s)" % (status, message), 0
    return ApiError(path, status, message, retry_after_of(headers.get("retry-after")))


def gh_once(path: str, query=None, accept: str = JSON, dest=None):
    """One try of a read, the only place that runs `gh` (GH_TOKEN from the environment; `--include` prints the status line and headers before the body). JSON:
    the parsed answer. RAW: the bytes of a file of the contents API. ASSET and ZIP: the bytes written to `dest` (a release asset is asked as
    application/octet-stream, which `gh` follows to the storage without sending the token on); `gh` writes to `<dest>.part`, and `dest` gets the body alone.
    An error exit is an ApiError (status 0: no HTTP answer reached us, which includes a 2xx status line whose body broke off) with the Retry-After of the answer."""
    url = path + ("?" + urllib.parse.urlencode(query) if query else "")
    header = {JSON: "application/vnd.github+json", RAW: "application/vnd.github.raw+json", ASSET: "application/octet-stream", ZIP: "application/vnd.github+json"}[accept]
    command = ["gh", "api", "--include", url, "-H", "Accept: " + header]
    if accept in (ASSET, ZIP):
        part = Path(str(dest) + ".part")
        try:
            with open(part, "wb") as out:
                done = subprocess.run(command, stdout=out, stderr=subprocess.PIPE, timeout=1800)
            with open(part, "rb") as written:
                status, headers, start = split_head(written.read(HEAD_MOST))
                if done.returncode != 0 or start is None:
                    raise failure(path, done, status, headers)
                written.seek(start)
                with open(dest, "wb") as out:
                    shutil.copyfileobj(written, out, 1 << 20)
        finally:
            part.unlink(missing_ok=True)
        return None
    done = subprocess.run(command, capture_output=True, timeout=300)
    status, headers, start = split_head(done.stdout)
    if done.returncode != 0 or start is None:
        raise failure(path, done, status, headers)
    body = done.stdout[start:]
    return json.loads(body.decode("utf-8")) if accept == JSON else body


def gh_api(path: str, query=None, accept: str = JSON, dest=None, once=gh_once, sleep=None):
    """The real access: `once` (gh_once), tried again when GitHub answers 500, 502, 503 or 504, or gives no answer (status 0): ATTEMPTS tries in all, with WAITS
    between them, or the Retry-After of GitHub when it is at most RETRY_AFTER_MOST. Any other status is raised at once. Each wait is told on stderr, and made by
    `sleep` (`time.sleep`, looked up when it waits, when None)."""
    for attempt in range(1, ATTEMPTS + 1):
        try:
            return once(path, query, accept, dest)
        except ApiError as error:
            if error.status not in RETRIED and error.status != 0:
                raise
            if error.retry_after is not None and error.retry_after > RETRY_AFTER_MOST:
                raise ApiError(path, error.status, "GitHub asks to wait %d s (Retry-After), more than the %d s a read may wait" % (error.retry_after, RETRY_AFTER_MOST), error.retry_after)
            if attempt == ATTEMPTS:
                raise ApiError(path, error.status, "after %d attempts (%s)" % (ATTEMPTS, error.message), error.retry_after)
            wait = error.retry_after if error.retry_after is not None else WAITS[attempt - 1]
            print("published-gate: %s %s at attempt %d of %d; attempt %d in %d s%s" % (
                path, "answered %d" % error.status if error.status else "got no answer", attempt, ATTEMPTS, attempt + 1, wait,
                " (Retry-After)" if error.retry_after is not None else ""), file=sys.stderr)
            (sleep or time.sleep)(wait)


def pages(api, path: str, key: str = "", query=None) -> list:
    """The whole list of an endpoint: page by page until a page is short. `key` is the field of the answer that holds the list ('' when the answer is the list)."""
    found, page = [], 1
    while True:
        asked = dict(query or {})
        asked["per_page"] = PER_PAGE
        asked["page"] = page
        body = api(path, asked)
        chunk = body.get(key) if key else body
        if not isinstance(chunk, list):
            raise ApiError(path, 200, "the answer has no list%s" % (" under %r" % key if key else ""))
        found += chunk
        if len(chunk) < PER_PAGE:
            return found
        page += 1


def sha256_file(path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def sha256_member(archive, member: str) -> str:
    digest = hashlib.sha256()
    with zipfile.ZipFile(archive) as z, z.open(member) as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def archive_of(leg: str, names) -> str:
    """The one name of `names` that is the archive of `leg` (firefox-<version>-stealth-<leg>.<ext>), or ''."""
    found = sorted(n for n in names if re.fullmatch(r"firefox-.+-stealth-%s\.(?:tar\.gz|zip)" % re.escape(leg), n))
    return found[0] if len(found) == 1 else ""


# ------------------------------------------------------------------------------------------------------------------------ a to c: the request and the release

def check_trigger(event: str, ref: str) -> None:
    if event != "workflow_dispatch":
        raise Refusal("the event of this run", repr(event), "'workflow_dispatch'", "start the proof by hand from main (Actions, published-gate, branch main)")
    if ref != "refs/heads/main":
        raise Refusal("the ref of this run", repr(ref), "'refs/heads/main'", "start the proof from main (Actions, published-gate, branch main)")


def check_inputs(release_tag: str, core_ref: str, wrapper_ref: str) -> int:
    """The number of the engine, N of firefox-N."""
    found = TAG.fullmatch(release_tag)
    if not found:
        raise Refusal("input release_tag", repr(release_tag), "firefox-<digits>", "give the tag of the published release, for example firefox-<N> with N the number of the release")
    for name, value in (("core_ref", core_ref), ("wrapper_ref", wrapper_ref)):
        if not SHA40.fullmatch(value):
            raise Refusal("input " + name, repr(value), "40 lower-case hex characters", "give the full commit sha, not a branch or a tag: a branch moves under the proof")
    return int(found.group(1))


def read_release(api, repo: str, tag: str) -> dict:
    where = "repos/%s/releases/tags/%s" % (repo, tag)
    try:
        release = api(RELEASE_BY_TAG.format(repo=repo, tag=tag))
    except ApiError as error:
        if error.status == 404:
            raise Refusal(where, "no release", "a published release with this tag", "publish the release, or give the tag of one that is")
        raise
    if release.get("draft"):
        raise Refusal(where, "draft=true", "a published release (draft=false)", "publish the release before proving it")
    if release.get("immutable") is not True:
        raise Refusal(where, "immutable=%r" % (release.get("immutable"),), "immutable=true", "the bytes of a release that can change prove nothing: publish it as an immutable release")
    where = "repos/%s/git/ref/tags/%s" % (repo, tag)
    try:
        ref = api(TAG_REF_OF.format(repo=repo, tag=tag))
    except ApiError as error:
        if error.status == 404:
            raise Refusal(where, "no such ref", "refs/tags/%s" % tag, "the release has no tag: push the tag, or give another release")
        raise
    if ref.get("ref") != "refs/tags/%s" % tag:
        raise Refusal(where, "the ref %r" % (ref.get("ref"),), "refs/tags/%s" % tag, "the tag of the release must be a ref of that name")
    return release


# ------------------------------------------------------------------------------------------------------------------------ d: the bytes of every asset

def download_asset(api, repo: str, release_tag: str, asset: dict, directory: Path) -> str:
    """The ONE way a release asset is read: downloaded by its API URL into `directory`, and its sha256, which must be the `digest` GitHub gives the asset."""
    name = asset.get("name", "")
    where = "asset %r of release %s" % (name, release_tag)
    if not name or "/" in name or "\\" in name or name in (".", ".."):
        raise Refusal(where, "a name that is a path", "a plain file name", "remove the asset from the release")
    found = DIGEST.fullmatch(asset.get("digest") or "")
    if not found:
        raise Refusal(where, "digest %r" % (asset.get("digest"),), "digest sha256:<64 hex>", "GitHub gives every asset of a release a digest: an asset without one was not uploaded whole")
    api(ASSET_BYTES.format(repo=repo, id=asset["id"]), None, ASSET, directory / name)
    got = sha256_file(directory / name)
    if got != found.group(1):
        raise Refusal(where, "downloaded bytes with sha256 %s" % got, "the digest %s" % found.group(1), "download again; if it stays, the release is not what GitHub says it is")
    return got


def download_assets(api, repo: str, release: dict, directory: Path) -> dict:
    """{asset name: sha256 of its bytes} of every asset of the release, each read by `download_asset`."""
    listed = pages(api, RELEASE_ASSETS.format(repo=repo, id=release["id"]))
    return {asset.get("name", ""): download_asset(api, repo, release.get("tag_name"), asset, directory) for asset in listed}


def check_checksums(directory: Path, sums: dict) -> None:
    path = directory / "checksums.txt"
    if "checksums.txt" not in sums:
        raise Refusal("release assets", "no checksums.txt", "a checksums.txt asset", "the release was published without its checksums")
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        found = CHECKSUM_LINE.fullmatch(line)
        if not found:
            raise Refusal("checksums.txt:%d" % number, "the line %r" % line, "<64 hex>  <asset name>", "write the checksums as sha256sum prints them")
        digest, name = found.groups()
        if name not in sums:
            raise Refusal("checksums.txt:%d" % number, "%s names an asset the release does not have" % name, "an asset of the release", "list only assets that the release holds")
        if sums[name] != digest:
            raise Refusal("checksums.txt:%d" % number, "sha256 %s for %s" % (digest, name), "the asset's sha256 %s" % sums[name], "regenerate checksums.txt from the assets of the release")


# ------------------------------------------------------------------------------------------------------------------------ e and f: the seal

def read_seal(directory: Path, sums: dict, release_tag: str) -> dict:
    for name in ("seal.json", "series-commit.txt"):
        if name not in sums:
            raise Refusal("release assets", "no %s" % name, "a %s asset" % name, "the release was published without it")
    try:
        seal = json.loads((directory / "seal.json").read_text(encoding="utf-8"))
    except ValueError as error:
        raise Refusal("seal.json of the release", "not JSON (%s)" % error, "a JSON object", "the release carries a broken seal")
    if not isinstance(seal, dict):
        raise Refusal("seal.json of the release", "%s" % type(seal).__name__, "a JSON object", "the release carries a broken seal")
    if seal.get("tag") != release_tag:
        raise Refusal("seal.json of the release", "tag %r" % (seal.get("tag"),), "tag %r" % release_tag, "the seal of another release was published under this tag")
    commit = (directory / "series-commit.txt").read_text(encoding="utf-8").strip()
    if not SHA40.fullmatch(seal.get("series_commit") or "") or seal["series_commit"] != commit:
        raise Refusal("seal.json of the release", "series_commit %r" % (seal.get("series_commit"),), "series-commit.txt's %r" % commit, "the seal and the record of the build name two series commits")
    sealed = seal.get("assets")
    if not isinstance(sealed, dict) or not sealed:
        raise Refusal("seal.json of the release", "assets %r" % (sealed,), "an object with the archives", "the seal lists no archive")
    for name, info in sorted(sealed.items()):
        want = info.get("sha256") if isinstance(info, dict) else None
        if name not in sums:
            raise Refusal("seal.json of the release", "the archive %s is not an asset of the release" % name, "an asset of that name", "the seal names an archive the release does not hold")
        if sums[name] != want:
            raise Refusal("seal.json of the release", "sha256 %r for %s" % (want, name), "the asset's sha256 %s" % sums[name], "the seal does not describe the bytes of the release")
    for leg in LEGS:
        if not archive_of(leg, sealed):
            raise Refusal("seal.json of the release", "no single archive of %s among %s" % (leg, sorted(sealed)), "one archive of each leg", "the release must carry both legs")
    return seal


def check_core_seal(api, core_repo: str, core_ref: str, directory: Path) -> None:
    where = "src/invisible_core/seal.json of %s at %s" % (core_repo, core_ref)
    try:
        theirs = api(CORE_SEAL.format(repo=core_repo), {"ref": core_ref}, RAW)
    except ApiError as error:
        if error.status == 404:
            raise Refusal(where, "no such file or commit", "the seal of the release", "give the commit of the core that was released with this engine")
        raise
    ours = (directory / "seal.json").read_bytes()
    if theirs != ours:
        raise Refusal(where, "%d bytes, sha256 %s" % (len(theirs), hashlib.sha256(theirs).hexdigest()),
                      "the bytes of the release's seal.json (%d bytes, sha256 %s)" % (len(ours), hashlib.sha256(ours).hexdigest()),
                      "prove the core that carries this engine's seal, not another")


# ------------------------------------------------------------------------------------------------------------------------ g: the base

def base_of(api, repo: str, num: int) -> str:
    """The tag of the highest RELEASE firefox-K, K below `num`, that is published and immutable: draft false, immutable true (no other field of the release is read)."""
    found = {}
    for row in pages(api, RELEASES.format(repo=repo)):
        match = TAG.fullmatch(row.get("tag_name") or "")
        if match and int(match.group(1)) < num and row.get("draft") is False and row.get("immutable") is True:
            found[int(match.group(1))] = row["tag_name"]
    if not found:
        raise Refusal("the releases firefox-<K> of %s" % repo, "no immutable published release below %d" % num,
                      "a release firefox-K with K < %d, draft=false, immutable=true (the base of the preferences)" % num,
                      "an engine with no earlier immutable release has no base to compare with: it is proved by its candidate")
    return found[max(found)]


# ------------------------------------------------------------------------------------------------------------------------ h and i: the build and its gtests

def jobs_of(api, repo: str, run_id) -> dict:
    """{job name: [conclusion of each attempt]} of a run, every attempt (filter=all)."""
    found = {}
    for job in pages(api, RUN_JOBS.format(repo=repo, id=run_id), "jobs", {"filter": "all"}):
        found.setdefault(job.get("name"), []).append(job.get("conclusion"))
    return found


def job_problem(jobs: dict, name: str) -> str:
    """Why a job is not green at every attempt, or ''."""
    results = jobs.get(name)
    if not results:
        return "it has no job %s" % name
    if any(result != "success" for result in results):
        return "its job %s ended %s" % (name, results)
    return ""


def artifact_named(api, repo: str, run_id, name: str) -> list:
    """The artifacts of that exact name of a run (a run holds hundreds: the list is asked for the name)."""
    return [a for a in pages(api, RUN_ARTIFACTS.format(repo=repo, id=run_id), "artifacts", {"name": name}) if a.get("name") == name]


def run_problem(api, repo: str, run: dict, series_commit: str, archives: dict, digests: dict, directory: Path) -> str:
    """Why this run of release.yml is not the build of the release, or '' when it is."""
    if run.get("head_sha") != series_commit:
        return "its head_sha is %s, not the seal's series commit" % run.get("head_sha")
    if run.get("path") != BUILD_WORKFLOW_PATH:
        return "its path is %r, not %s" % (run.get("path"), BUILD_WORKFLOW_PATH)
    jobs = jobs_of(api, repo, run["id"])
    for leg in LEGS:
        problem = job_problem(jobs, "build-" + leg)
        if problem:
            return problem
    for leg in LEGS:
        live = [a for a in artifact_named(api, repo, run["id"], "asset-" + leg) if not a.get("expired")]
        if not live:
            return "its artifact asset-%s is missing or expired" % leg
        if len(live) > 1:
            return "it has %d live artifacts named asset-%s" % (len(live), leg)
        temporary = directory / (".build-%s-%s.zip" % (run["id"], leg))
        try:
            api(ARTIFACT_ZIP.format(repo=repo, id=live[0]["id"]), None, ZIP, temporary)
            try:
                with zipfile.ZipFile(temporary) as z:  # closed here, not when the interpreter collects it: an open handle keeps a file that is to be removed
                    member = next((m for m in z.namelist() if PurePosixPath(m).name == archives[leg]), "")
                got = sha256_member(temporary, member)
            except (KeyError, zipfile.BadZipFile):
                return "its artifact asset-%s does not hold %s" % (leg, archives[leg])
        finally:
            temporary.unlink(missing_ok=True)
        if got != digests[archives[leg]]:
            return "its artifact asset-%s holds %s with sha256 %s, the release's digest is %s" % (leg, archives[leg], got, digests[archives[leg]])
    return ""


def find_build(api, repo: str, series_commit: str, seal: dict, sums: dict, directory: Path) -> dict:
    """The one run of release.yml that built the release's bytes: {'id': run id, 'jobs': {job: [conclusions]}}."""
    archives = {leg: archive_of(leg, seal["assets"]) for leg in LEGS}
    digests = {name: sums[name] for name in archives.values()}
    runs = pages(api, BUILD_RUNS.format(repo=repo), "workflow_runs", {"head_sha": series_commit})
    matched, seen = [], []
    for run in runs:
        why = run_problem(api, repo, run, series_commit, archives, digests, directory)
        seen.append("run %s: %s" % (run.get("id"), why or "builds the bytes of the release"))
        if not why:
            matched.append(run)
    if len(matched) != 1:
        raise Refusal("the runs of release.yml at series commit %s" % series_commit, "%d that build the bytes of the release (%d runs seen): %s" % (len(matched), len(runs), "; ".join(seen) or "none"),
                      "exactly one", "name the build by re-publishing the release from a build whose archives are the release's, or prove a release whose build still exists")
    return matched[0]


def check_gtests(api, repo: str, build: dict) -> None:
    jobs = jobs_of(api, repo, build["id"])
    for leg in LEGS:
        problem = job_problem(jobs, "gtest-" + leg)
        if problem:
            raise Refusal("run %s of release.yml" % build["id"], problem, "the gtest job of %s green at every attempt" % leg, "the engine's gtests did not pass on these bytes: the release is not provable")
    for leg in LEGS:
        name = "gtest-reports-" + leg
        found = artifact_named(api, repo, build["id"], name)
        live = [a for a in found if not a.get("expired")]
        if not live:
            if found:
                said = "expired on %s" % ", ".join(str(a.get("expires_at")) for a in found)
            else:
                said = "gone (no artifact of that name)"
            raise Refusal("run %s of release.yml, artifact %s" % (build["id"], name), said, "the gtest report of %s, alive" % leg,
                          "the published proof of this release can no longer judge its gtests: its reports are kept 14 days; prove a release whose build still has them")


def gtest_filter_of(api, repo: str, run_id, directory: Path) -> str:
    """The gtest filter the build ran: release-plan.json of its artifact `release-plan`, else gtest-filter.txt of its `source-commit`."""
    def member(artifact: str, file: str):
        live = [a for a in artifact_named(api, repo, run_id, artifact) if not a.get("expired")]
        if len(live) != 1:
            return None
        temporary = directory / (".record-%s-%s.zip" % (run_id, artifact))
        try:
            api(ARTIFACT_ZIP.format(repo=repo, id=live[0]["id"]), None, ZIP, temporary)
            with zipfile.ZipFile(temporary) as z:
                names = {PurePosixPath(n).name: n for n in z.namelist()}
                return z.read(names[file]).decode("utf-8") if file in names else None
        finally:
            temporary.unlink(missing_ok=True)

    text = member("release-plan", "release-plan.json")
    if text is not None:
        value = json.loads(text).get("gtest_filter")
    else:
        value = member("source-commit", "gtest-filter.txt")
    if not isinstance(value, str) or not value.strip():
        raise Refusal("run %s of release.yml" % run_id, "no record of the gtest filter (artifact release-plan or source-commit, or an empty filter)", "the filter the gtests ran",
                      "the reports are of a run that kept no filter: the hook tests cannot be judged against it")
    return value.strip()


# ------------------------------------------------------------------------------------------------------------------------ the subcommands

def verify(api, repo: str, release_tag: str, core_ref: str, wrapper_ref: str, event: str, ref: str, directory, core_repo: str = CORE_REPO) -> dict:
    """The outputs of a proof that holds (see the top of this file); a Refusal otherwise."""
    check_trigger(event, ref)
    num = check_inputs(release_tag, core_ref, wrapper_ref)
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    release = read_release(api, repo, release_tag)
    sums = download_assets(api, repo, release, directory)
    check_checksums(directory, sums)
    seal = read_seal(directory, sums, release_tag)
    check_core_seal(api, core_repo, core_ref, directory)
    base = base_of(api, repo, num)
    build = find_build(api, repo, seal["series_commit"], seal, sums, directory)
    check_gtests(api, repo, build)
    (directory / "assets.json").write_text(json.dumps(sums, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    return {"series_commit": seal["series_commit"], "num": str(num), "base_tag": base, "build_run_id": str(build["id"]),
            "gtest_filter": gtest_filter_of(api, repo, build["id"], directory), "assets": json.dumps(sums, sort_keys=True, separators=(",", ":"))}


def take_seal(api, repo: str, release_tag: str, directory: Path):
    """The release (draft, immutable and its tag ref read), its assets by name, and its seal.json taken by `download_asset` into `directory`: (listed, seal)."""
    if not TAG.fullmatch(release_tag):
        raise Refusal("input release_tag", repr(release_tag), "firefox-<digits>", "give the tag of the published release")
    directory.mkdir(parents=True, exist_ok=True)
    release = read_release(api, repo, release_tag)
    listed = {a.get("name"): a for a in pages(api, RELEASE_ASSETS.format(repo=repo, id=release["id"]))}
    if "seal.json" not in listed:
        raise Refusal("asset 'seal.json' of release %s" % release_tag, "no such asset", "an asset of that name", "the release was published without it")
    download_asset(api, repo, release_tag, listed["seal.json"], directory)
    try:
        seal = json.loads((directory / "seal.json").read_text(encoding="utf-8"))
        if not isinstance(seal, dict) or not isinstance(seal.get("assets"), dict):
            raise ValueError("no assets")
    except ValueError:
        raise Refusal("seal.json of release %s" % release_tag, "not a JSON object with assets", "the seal of the release", "the release carries a broken seal")
    if seal.get("tag") != release_tag:
        raise Refusal("seal.json of release %s" % release_tag, "tag %r" % (seal.get("tag"),), "tag %r" % release_tag, "the seal of another release was published under this tag")
    return listed, seal


def fetch(api, repo: str, release_tag: str, leg: str, directory) -> str:
    """The archive of `leg` and seal.json of the release, by API URL, into `directory`; the name of the archive."""
    if leg not in LEGS:
        raise Refusal("input leg", repr(leg), "one of %s" % ", ".join(LEGS), "give the leg of the job")
    directory = Path(directory)
    listed, seal = take_seal(api, repo, release_tag, directory)
    archive = archive_of(leg, seal["assets"])
    info = seal["assets"].get(archive)
    want = info.get("sha256") if isinstance(info, dict) else None
    if not want:
        raise Refusal("seal.json of release %s" % release_tag, "no archive of %s with a sha256" % leg, "one archive of that leg in assets", "the release carries a broken seal")
    if archive not in listed:
        raise Refusal("asset %r of release %s" % (archive, release_tag), "no such asset", "an asset of that name", "the release was published without it")
    got = download_asset(api, repo, release_tag, listed[archive], directory)
    if got != want:
        raise Refusal("asset %r of release %s" % (archive, release_tag), "sha256 %s" % got, "the seal's %s" % want, "the seal does not describe the bytes of the release")
    return archive


def plan(run_id: str, release_tag: str, series_commit: str, wrapper_commit: str, core_ref: str, assets_file, out) -> dict:
    """Write the record of a proof that held (the artifact `release-plan`): the shape the core's `validate_plan` accepts for kind 'published'."""
    if not str(run_id).isdigit() or int(run_id) <= 0:
        raise Refusal("input run-id", repr(run_id), "the id of a run (a positive integer)", "pass ${{ github.run_id }}")
    if not TAG.fullmatch(release_tag):
        raise Refusal("input release-tag", repr(release_tag), "firefox-<digits>", "pass the tag the proof ran on")
    for name, value in (("series-commit", series_commit), ("wrapper-commit", wrapper_commit)):
        if not SHA40.fullmatch(value):
            raise Refusal("input " + name, repr(value), "40 lower-case hex characters", "pass the commit the proof ran on")
    if not core_ref:
        raise Refusal("input core-ref", "''", "the core commit the proof ran on", "pass the core_ref of the run")
    try:
        assets = json.loads(Path(assets_file).read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise Refusal("input assets (%s)" % assets_file, "unreadable (%s)" % error, "a JSON object {asset name: sha256}", "pass the assets output of the job `published`")
    if not isinstance(assets, dict) or not assets or any(not isinstance(k, str) or not k or not isinstance(v, str) or not SHA256.fullmatch(v) for k, v in assets.items()):
        raise Refusal("input assets (%s)" % assets_file, "%r" % (assets,), "a non-empty object of asset name to 64 lower-case hex", "pass the assets output of the job `published`")
    record = {"run_id": int(run_id), "kind": "published", "release_tag": release_tag, "series_commit": series_commit, "wrapper_commit": wrapper_commit,
              "core_ref": core_ref, "assets": assets}
    Path(out).write_text(json.dumps(record, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    return record


def write_outputs(path, outputs: dict) -> None:
    with open(path, "a", encoding="utf-8", newline="\n") as handle:
        for key, value in outputs.items():
            handle.write("%s=%s\n" % (key, str(value).replace("\r", " ").replace("\n", " ")))


def main(argv=None, api=gh_api) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    v = sub.add_parser("verify")
    for name in ("repo", "release-tag", "core-ref", "wrapper-ref", "event", "ref", "dir"):
        v.add_argument("--" + name, required=True)
    v.add_argument("--core-repo", default=CORE_REPO)
    v.add_argument("--github-output")
    f = sub.add_parser("fetch")
    for name in ("repo", "release-tag", "leg", "dir"):
        f.add_argument("--" + name, required=True)
    f.add_argument("--github-output")
    e = sub.add_parser("seal")
    for name in ("repo", "release-tag", "dir"):
        e.add_argument("--" + name, required=True)
    p = sub.add_parser("plan")
    for name in ("run-id", "release-tag", "series-commit", "wrapper-commit", "core-ref", "assets", "out"):
        p.add_argument("--" + name, required=True)
    a = parser.parse_args(argv)
    try:
        if a.cmd == "verify":
            outputs = verify(api, a.repo, a.release_tag, a.core_ref, a.wrapper_ref, a.event, a.ref, a.dir, a.core_repo)
            if a.github_output:
                write_outputs(a.github_output, outputs)
            print("published-gate: %s is the release of run %s at series commit %s, base %s" % (a.release_tag, outputs["build_run_id"], outputs["series_commit"], outputs["base_tag"]))
        elif a.cmd == "fetch":
            archive = fetch(api, a.repo, a.release_tag, a.leg, a.dir)
            if a.github_output:
                write_outputs(a.github_output, {"archive": archive})
            print("published-gate: %s and seal.json of %s are in %s, as the digest and the seal say" % (archive, a.release_tag, a.dir))
        elif a.cmd == "seal":
            take_seal(api, a.repo, a.release_tag, Path(a.dir))
            print("published-gate: seal.json of %s is in %s, as the digest says" % (a.release_tag, a.dir))
        else:
            plan(a.run_id, a.release_tag, a.series_commit, a.wrapper_commit, a.core_ref, a.assets, a.out)
            print("published-gate: the record of the proof is %s" % a.out)
    except Refusal as refusal:
        print(refusal, file=sys.stderr)
        return 1
    except (ApiError, OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        print("FAIL could not read the proof (%s: %s). Fix: run it again; a read that cannot be made is never a pass" % (type(error).__name__, error), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
