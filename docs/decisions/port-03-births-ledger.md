# port-03: the births ledger

**Rule.** Every place where the tree creates a network request (a channel, a socket transport, a UDP or TCP socket, a lookup, a speculative connection) is in `tools/birth-ledger.json` with a verdict that someone reviewed. `python tools/births.py --tree <dir>` scans a tree against the ledger; the job `rebuilds` of `checks.yml` runs it on every pull request and every push to main. A new, changed or moved site is red until reviewed by hand. *Question:* does `python tools/births.py --tree <dir>` find every network-request site in `tools/birth-ledger.json` with a reviewed verdict (last line and exit code)?

Verdicts:
- `ok`: the context (proxy, resolver) is carried; `reason` names the argument. *Question:* which argument carries the proxy or resolver context for each `ok` site, as written in `reason`?
- `hooked`: carried through a hook of ours; the `STEALTH-HOOK(<folder>)` must stay in the function, or at `hook_at`. *Question:* does the `STEALTH-HOOK(<folder>)` stay in the function or at `hook_at` (file:line)?
- `accepted`: carries no context and is either not caused by a page or the browser's own by design; `reason` says which (20+ characters). *Question:* does the `reason` (20+ characters) say that no page causes the request or that it is the browser's own by design?
- `dead`: never runs in the product; `proof` says why. *Question:* which `proof` shows the site never runs in the product?
- `fix`: a known hole; needs `open` (since, item, owner). The scan exits 2 for it, which is red by design. *Question:* which `open` entry (since, item, owner) does each `fix` site carry?

`checks.yml` runs the scan (job `rebuilds`), after `materialize`, on pull requests, on pushes to main and on every candidate ([ci-07](ci-07-every-check-runs-before-the-merge.md)); `engine.py port` runs it at the end. `--skeleton`, `--accept-changed` (after reading each diff) and `--prune` keep the ledger. *Question:* did the `rebuilds` job of `checks.yml` run the scan on this pull request and candidate, and did `engine.py port` run it at the end (run URL)?

**Why.** A request a page causes but that is made with default attributes, the system principal or a plain socket leaves outside the proxy of its context. Each such hole was once found by hand at its call site. Closing the class means a Mozilla tag that adds a birth point, or changes the context handling around one, cannot pass unseen.

**Files.** `tools/births.py` (its docstring has the key of a site and the exit codes), `tools/birth-ledger.json`, `.github/workflows/checks.yml` (job `rebuilds`).

**Don't.**
- Accept a changed site with `--accept-changed` without reading each diff. *Question:* for each site accepted with `--accept-changed`, which diff was read (file:line)?
- Mark a site `accepted` for a request a page can cause. *Question:* can a page cause the request of any `accepted` site (cite the code path)?
- Leave a `fix` open without its owner. *Question:* does every `fix` entry name its owner under `open`?
