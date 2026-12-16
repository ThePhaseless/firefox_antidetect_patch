# ci-10: the closed-source key stays in one step on a GitHub runner

**Rule.** The key that reads the private repository of a closed directory ([series-01](series-01-export-is-the-only-writer.md), "Closed directories") appears only in the step that downloads the files, in a job that runs on a GitHub-hosted runner. It never reaches the build node: not as a secret of the node's environment, not in a file copied there, not in a command sent to it. *Question:* which step of which job receives the key (workflow file:line), does that job run on a GitHub-hosted runner, and does a grep of the workflows and of the node scripts find the key's name in that step only?
- The key is a deploy key of that one repository, read-only. *Question:* is the key a read-only deploy key of that repository alone (`gh api repos/<owner>/<name>/keys`, the `read_only` field)?
- The download step prints the commit and the `tree_sha256` of what it fetched, never a file or a part of one; the directory is then checked against the pin of `CLOSED.json` by the command that takes it (`--closed <dest>=<dir>`). *Question:* which lines did the download step print (run URL, job), and do they hold only the `dest`, the commit and the hash?
- A run that has no key (a pull request from a fork has no secret) gives the tools no directory: they build and compare the tree without the closed directory and print `<dest> not verified: no closed source given`. *Question:* did a run without the key print the `not verified` line for every closed `dest`, instead of failing or passing in silence?

**Why.** The build node runs the whole build of the tree, so a key present there is readable by every script the build runs, and the node is a rented machine. One step of one job on a GitHub-hosted runner holds the key for the length of one download, and no code but the download runs beside it.

**Files.** `tools/closed.py` (`CLOSED.json`: `repo`, `path`, `commit`, `tree_sha256`; `problems`, the check of a directory against its pin), `tools/engine.py` (`--closed`, `--require-closed`), the workflows in `platform/ci/src/.github/workflows/` (a download step is written there and exported, as every workflow change is).

**Don't.**
- Pass the key to the build node, or add it to the environment `latitude-builder`. *Question:* does the node's environment, or any step that talks to the node, name the key (grep of the workflows, the list of the environment's secrets)?
- Give the key to a whole job (`env:` at the job or workflow level) instead of the one step. *Question:* is the key named under `env:` or `with:` of the download step only (workflow file:line)?
- Print, upload as an artifact or save in a cache a file of a closed directory. *Question:* does any step upload, cache or print a path under a closed `dest` (grep of the workflows for the `dest`)?
