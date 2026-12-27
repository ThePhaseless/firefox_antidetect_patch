# ci-06: artifacts are taken by name

**Rule.** An artifact of another run is downloaded by its exact name. A pattern is used only for artifacts of the same run, and then the count found is checked against the count expected. *Question:* does every download of another run's artifact name its exact artifact, and does every pattern download compare the count found with the count expected (file:line)?

**Lists.** A list of the GitHub REST API (artifacts, jobs, runs, runners, caches, releases and the like) is read whole or by exact name: the endpoint carries `name=`, or the call reads every page (`page=` in a loop, or `gh api --paginate`). A read of page one is wrong whenever the list outgrows a page, and nothing says so. A call that creates or changes is not a read. The test walks the scripts and workflows of the series (`tools/**/*.py`, `platform/ci/src/scripts/**`, both `.github/workflows` folders) and names each read of a list that does neither. *Question:* does every read of a GitHub list in a script or a workflow carry `name=` or read every page (file:line from `test_github_lists_are_whole_or_named.py`)?

**Enforced by.** The test in test_release_checks.py that refuses any download-artifact with pattern and run-id/github-token. `tools/tests/test_github_lists_are_whole_or_named.py` for the lists, in the job `rules` of `checks.yml`.
Test: platform/ci/src/scripts/ci/test_release_checks.py::no workflow downloads by

**Why.** A pattern sees one page of 100 artifacts: publish lost an archive, the hook-tests judge lost the Windows gtest reports.

**Files.** `platform/ci/src/scripts/ci/test_release_checks.py`, `tools/tests/test_github_lists_are_whole_or_named.py`, `.github/workflows/hook-tests-judge.yml`, `.github/workflows/publish.yml`.

**Don't.**
- Download an artifact of another run with `pattern:`. *Question:* does the test `no workflow downloads by` pass, with no `pattern:` beside `run-id` or `github-token` (last line)?
- Use a pattern within a run without comparing the count found with the count expected. *Question:* where is the comparison of the count found with the count expected for each pattern download (file:line)?
- Read a list of the API with `?per_page=100` alone, or with a status filter alone: it is still one page. *Question:* does each read of a list name the artifact (`?name=`) or loop over `page=` until a page is short, or use `--paginate`?
