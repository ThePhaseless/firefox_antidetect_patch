# ci-01: builds from main or latitude branches

**Rule.** The engine is compiled only on the Latitude.sh build node, for the two legs (Linux and Windows x86_64), by `release.yml`; gates and tests run on GitHub. The secrets of the node are in the environment `latitude-builder`, limited to `main` and `latitude/*`, so a trial build is dispatched from one of those: `gh workflow run release.yml --ref latitude/<name> -f kind=candidate`. *Question:* which run of `release.yml` compiled the engine on the build node, and was it dispatched from `main` or a `latitude/*` branch (run URL, ref)?
- The compile cache belongs to a branch. A run reads its own branch's cache and `main`'s; a branch born from `main` starts with `main`'s, a branch that does not compiles cold. *Question:* which branch caches did the run read (cite the cache lines of its log), and does the branch descend from `main`?
- A release runs only from `main`, never from a tag: `release_plan.py` refuses a tag as the ref, and `kind=release` from any ref but `main`. *Question:* does `release_plan.py` refuse a tag as the ref and `kind=release` from any ref but `main` (test name, file:line)?
- `stop_after=objects` (compile the touched directories and stop, no link and no gate) is only for a candidate on a `latitude/*` branch; the plan refuses it elsewhere and for `kind=release`. *Question:* was `stop_after=objects` used only by a candidate on a `latitude/*` branch, and does the plan refuse it elsewhere (run URL, test)?
- A push to `main` and a weekly timer run a candidate by themselves, with the gtests, to keep `main`'s cache warm. A candidate publishes nothing. *Question:* which run is the last candidate triggered by a push or the weekly timer on `main`, did it run the gtests, and did it publish nothing?

**Why.** An Actions cache entry is saved for the ref that made it, and a later run reads only its own ref's and the default branch's. A run from a tag saves entries nothing can read, and a branch apart from `main` pays a cold build, which is hours. Limiting the environment keeps the node's secrets away from arbitrary branches.

**Files.** `platform/ci/src/scripts/release_plan.py` (`plan`, `RELEASE_BRANCH`, `STOP_AFTER_BRANCH_PREFIX`), `.github/workflows/release.yml` (inputs `kind`, `release_tag`, `compile_cache`, `wrapper_ref`, `core_ref`, `stop_after`, `gtests`, `gtest_filter`; the jobs with `environment: latitude-builder`), `platform/ci/src/scripts/ci/latitude_node.py`.

**Don't.**
- Dispatch a build from a tag, or from a branch that does not descend from `main`. *Question:* does every build run name `main` or a branch descended from `main` as its ref (`git merge-base --is-ancestor`, run list)?
- Dispatch a release from any ref but `main`. *Question:* does every `kind=release` run have the ref `main` (run list)?
- Compile the engine anywhere but the build node. *Question:* does every compile job run on the build node, and on no other runner label (workflow file:line)?
