"""The zip archives of the tests that read published_gate.py's artifacts: `zipped(members)` is the bytes of an archive of {name: bytes}.

    zipped({"a.txt": b"x"})    -> the bytes of a zip with one member, a.txt
    zipped(members, zipfile.ZIP_DEFLATED)    -> the same, compressed
"""
from __future__ import annotations

import io
import zipfile


def zipped(members: dict, compression: int = zipfile.ZIP_STORED) -> bytes:
    """The same bytes at every call: `writestr(name, data)` with a str name stamps the member with the time of the moment (zipfile.py, `date_time=time.localtime(time.time())[:6]`, two
    seconds a step), so two worlds built either side of a step held archives of the same length and other bytes. Each member has a fixed date; the rest is what writestr does with a str
    name (the compression of the ZipFile, the attributes rw-------)."""
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", compression) as z:
        for name, data in members.items():
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = z.compression
            info.external_attr = 0o600 << 16
            z.writestr(info, data)
    return out.getvalue()
