#!/usr/bin/env python3
"""Build optional NativeWorld development shader for GLES fixture only."""
from pathlib import Path
from zipfile import ZipFile,ZipInfo,ZIP_DEFLATED
root=Path(__file__).resolve().parents[1]
pack=root/"src/shaders/nativeworld"
target=root/"build/nativeworld/OptLevi-NativeWorld-Dev-0.1.zip"
target.parent.mkdir(parents=True,exist_ok=True)
with ZipFile(target,"w") as z:
    for path in sorted((pack/"shaders").rglob("*")):
        if path.is_file():
            entry=ZipInfo(path.relative_to(pack).as_posix(),(2026,11,29,0,0,0))
            entry.compress_type=ZIP_DEFLATED
            z.writestr(entry,path.read_bytes())
with ZipFile(target) as z:
    assert z.testzip() is None
    assert {"shaders/gbuffers_terrain.vsh","shaders/gbuffers_water.vsh","shaders/shadow.vsh",
            "shaders/deferred.fsh","shaders/final.fsh"} <= set(z.namelist())
print(target)
