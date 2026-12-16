# hook-01: own code first

**Rule.** The logic lives in our own files, named `Stealth*` (`.cpp`, `.h`, `.mjs`, `.rs`) and stored under a folder's `src/` (the folder that holds a file owns it). A Mozilla file carries only hooks. *Question:* where is the wrong value born (file:line of the read from the host, the library or Mozilla's code), and does our logic sit exactly there in a `Stealth*` file under the folder's `src/`, with the Mozilla file carrying only hooks? Take the first rung of the ladder that gives the same result:
1. no Mozilla file: a pref Firefox already reads, a value declared by the core, a build option;
2. our own code, with one registration line;
3. a guard or a notice at the top of a function;
4. a wrap of a function or of an expression;
5. an anchor inside a function, only for a value Mozilla computes halfway. *Question:* which rung did the hook take, and why does no earlier rung (guard, wrap) give the same result?

Mozilla's logic is never copied into our files. Where a hook wraps or extends a Mozilla expression, the conflict at a port is the signal that Mozilla changed what we alter, and it is to be looked at. *Question:* after our change does Mozilla's code run unchanged, and does any line copy, wrap or correct Mozilla's logic downstream (`hooks.patch` lines, file:line)?

**Why.** Every line in a Mozilla file can conflict at the next tag. A call into our own file is the smallest surface, and a copy of Mozilla's logic stops following Mozilla. Long comments belong in our file and in `FEATURE.md`; the hook line carries only the marker.

**Files.** `tools/layout.py` (`FEATURES`), `<folder>/MANIFEST.json` (`inventory`), `<folder>/src/`; the rung table in [STRUCTURE.md](../STRUCTURE.md); the shape of a hook: [hook-02](hook-02-shape-and-contract.md).

**Don't.**
- Put logic, a comment or a constant in a Mozilla file. *Question:* does the diff of each Mozilla file contain only hook lines, with no logic, comment or constant (`check` rules C1 to C5)?
- Copy a Mozilla function into a `Stealth*` file to change it. *Question:* does any `Stealth*` file hold a copy of a Mozilla function (name the Mozilla function it was compared with)?
- Take rung 5 when a guard or a wrap gives the same result. *Question:* did a guard or a wrap give the same result before an anchor was taken, and which test is red on the old code?
