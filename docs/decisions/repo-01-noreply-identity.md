# repo-01: noreply identity

**Rule.** Every commit, annotated tag and tagger made public carries a GitHub noreply address. Commits are made as `feder-cr <85809106+feder-cr@users.noreply.github.com>` (this noreply identity is the one in use here), never with a personal email, in the author, the committer, or a tag's tagger. *Question:* which author, committer and tagger addresses do `git log` and `git tag -l --format` show for the changes, and are all of them noreply addresses?

The check is in two places and has one judge, read from `main` of the core, never from the judged branch:
- the job `noreply-identity` of `.github/workflows/checks.yml`, which `series.yml` calls on pull requests and on pushes to `main` (the job `gate` requires the call) and `release.yml` on every candidate; *Question:* did the job `noreply-identity` of `checks.yml` run on this pull request and candidate, and does the `gate` of `series.yml` require its call (run URL, file:line)?
- `.github/workflows/noreply-identity.yml` on pushes to branches other than `main` and on tags, which calls the core's reusable workflow. *Question:* did `.github/workflows/noreply-identity.yml` run on this branch push or tag and call the core's reusable workflow (run URL)?

**Why.** A commit on a public repository publishes its email, and what others have cloned cannot be taken back. The identity is checked where it can still be changed: on the branch, before the merge. The job in `checks.yml` is inline because a workflow started by a pull request may not call a workflow of another repository.

**Files.** `.github/workflows/checks.yml` (the job), `.github/workflows/series.yml` and `.github/workflows/noreply-identity.yml` (both exist only at the root: `export` does not copy them), `tools/tests/test_noreply_identity_gate.py` (the gate waits for the call of `checks.yml`, which holds the identity job, and always runs; the inline job reads the judge from `main` of the core; branches and tags `series.yml` does not see go to the core's workflow).

**Don't.**
- Commit or tag with a personal email, or leave the global git identity of a machine to decide. *Question:* does every commit and tag of the range carry a noreply email, whatever the machine's global identity says (`git log --format=%ae%n%ce` output)?
- Take the judge from the branch being judged. *Question:* does the judge file come from `main` of the core (the checkout `ref` in the workflow, file:line)?
- Remove the identity job from `checks.yml`, or the call of `checks.yml` from the `gate` of `series.yml`. *Question:* are the `noreply-identity` job in `checks.yml` and its call in the `gate` of `series.yml` still there (file:line)?
