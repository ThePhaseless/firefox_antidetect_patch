# product-03: Windows retail is the reference

**Rule.** The reference is retail Firefox on Windows. On Windows the series stays on the retail path, made fixed. Linux converges to Windows, never the reverse. Making the hosts uniform with something that no Windows produces (for example FreeType or llvmpipe on Windows) is forbidden. *Question:* is the value a formula from retail Windows (REA, CSS, Firefox code or the seed), and does the change move Linux toward Windows (name the Linux path that changed)?

The wrapper's host gate measures this rule together with [product-01](product-01-no-value-from-the-host.md) and [product-02](product-02-same-seed-same-bytes.md): every difference between hosts is a leak, and so is every difference from retail. The only exceptions are noise, network inputs and known defects, each with the work that closes it. *Question:* what does the host gate print for this change, and is every difference from retail listed as noise, a network input or a known defect, each with the work that closes it?

**Why.** The aim is to be indistinguishable from any retail Firefox on any plausible Windows, installed on any possible machine. A value that no Windows produces is distinguishable from every real user, even if it is the same on all our hosts: uniformity through a third implementation trades a difference between hosts for a difference from the retail.

**Files.** The folders under `fingerprint/` and `platform/`; values pinned to the retail are measured again at each port ([port-02](port-02-stable-retail-of-the-target.md)).

**Don't.**
- Bring a Linux library to Windows to make the two agree. *Question:* does the diff bring no Linux library to Windows (`git diff` file list for the Windows path)?
- Take a value from the Windows host of one development machine as if it were the reference. *Question:* for each value, is the source a retail build and not the Windows host of one development machine (build and sha256)?
- Accept a difference from retail as "noise" without the work that closes it. *Question:* for each difference called noise, which work closes it (file:line or issue)?
