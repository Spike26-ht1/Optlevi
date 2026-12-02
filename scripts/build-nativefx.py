#!/usr/bin/env python3
"""Build the single deterministic OptLevi NativeFX mobile shader ZIP."""
from pathlib import Path
from zipfile import ZipFile,ZipInfo,ZIP_DEFLATED
root=Path(__file__).resolve().parents[1]
pack=root/"shaderpacks/OptLevi-NativeFX"
out=root/"build/nativefx/OptLevi-NativeFX-1.1.zip"
out.parent.mkdir(parents=True,exist_ok=True)
with ZipFile(out,"w") as z:
    for path in sorted((pack/"shaders").rglob("*")):
        if path.is_file():
            entry=ZipInfo(path.relative_to(pack).as_posix(),(2026,11,29,0,0,0))
            entry.compress_type=ZIP_DEFLATED
            z.writestr(entry,path.read_bytes())
with ZipFile(out) as z:
    assert z.testzip() is None
    assert {"shaders/final.fsh","shaders/composite.fsh",
            "shaders/composite1.fsh","shaders/shaders.properties"} <= set(z.namelist())
print(out)
