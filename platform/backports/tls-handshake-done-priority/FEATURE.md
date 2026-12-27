# platform/backports/tls-handshake-done-priority

Category: backport
Prefs: none read directly
Test: StealthHandshakeDonePriority (netwerk/test/gtest/TestStealthHandshakeDonePriority.cpp)

## What it does

Mozilla bug 2096698, mozilla-central commit e5b9ba5e761a571d5bfccf62d5c3d6b603119edf, carried as its diff before the tag has it
(FIREFOX_163_0_RELEASE). Behind an HTTPS proxy, a tunneled connection with pending data keeps forcing reads until the TLS handshake
completion is processed. Those reads are dispatched to the socket transport service with the priority of a TRR connection, and the
service does not serve its normal queue while events of a higher priority keep coming. TlsHandshaker::HandshakeDone dispatched the
completion with NS_DispatchToCurrentThread, so it never ran: the navigation stopped and the socket thread spun forever. The fix
dispatches the completion with the same target and priority as the reads.

Not ours: the folder has no budget. BACKPORT.json names the commit and the sha256 of its diff of the file, upstream-e5b9ba5e761a.diff
is that diff, and `check` requires hooks.patch to carry it byte for byte (index lines and hunk offsets apart). Its purpose is broken-defect:
the product does not work without it behind an HTTPS proxy, and the bug is in BROKEN_DEFECTS of tools/folders.py
(docs/decisions/port-08-a-mozilla-defect-waits-for-the-port.md).
The folder goes when the Mozilla tag has the commit: `engine.py port --to <tag>` and `engine.py check --against <tag>` fail on a tag
that does, and so does `check` once `mozilla_tag` is at `fixed_in`.

## Hooks in Mozilla files

- `netwerk/protocol/http/TlsHandshaker.cpp` (TlsHandshaker::HandshakeDone, the dispatch of the completion, hard): the diff of the commit.

## Shape

chosen: hooks=0 files=1 removed=2 conflicts=0; a wrap of the dispatch with a function of ours: hooks=2 files=1 removed=1 conflicts=0; why the backport is the diff of Mozilla and leaves with the tag that has it, while the wrap would rewrite the same line and stay after it.

The numbers of the other shape are an estimate: one include and one wrapped line. At a port the upstream diff is applied again in `TlsHandshaker.cpp` until the tag has it; then the folder is removed.
