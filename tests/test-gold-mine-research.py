#!/usr/bin/env python3
"""Regression test with generated fake materials/logs, not user files."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from zipfile import ZipFile

script=Path(__file__).resolve().parents[1]/"scripts"/"research-gold-mine.py"
with tempfile.TemporaryDirectory() as d:
    archive=Path(d)/"fixture.zip"
    with ZipFile(archive,"w") as z:
        z.writestr("test/Materials/RenderChunk/material.json",'{"name":"RenderChunk","version":26}')
        z.writestr("test/Materials/RenderChunk/passes/Opaque.json",
                   '{"variants":[{"flags":{"Instancing":"Off"},"shaders":[]}]}')
        z.writestr("test/Materials/Newb/materials/RenderChunk/vertex.sc",
                   "#include <newb/main.sh>\nmat4 m=u_model[0];nlWave(a);nlWater(b);\n")
        z.writestr("test/OptLevi/latest.log","""Native draw provider: not registered; callbacks=0
Native GPU geometry census (sampled, unclassified; no block or phase guarantee):
  outerDraws=242 samples=24 groups=1 droppedGroups=0 schedule=first24+every256 cap96
  group=1 program=150 FBO=0 VAO=1 EBO=6257 mode=4 flags=219 samples=24 drawRange=1-24 countRange=114-4182 maxInstances=1 indexOffset=6144-96 EBOlast=5688
""")
    run=subprocess.run([sys.executable,str(script),str(archive)],text=True,capture_output=True)
    assert run.returncode==0,run.stderr
    report=json.loads(run.stdout)
    assert report["renderchunk_passes"]["Opaque"]["variants"]==1
    assert report["newb_missing_includes"]==["newb/main.sh"]
    assert report["logs"]["latest.log"]["sampled_groups"][0]["flags"]==219
    with ZipFile(archive,"a") as z:z.writestr("../escape", "unsafe")
    bad=subprocess.run([sys.executable,str(script),str(archive)],text=True,capture_output=True)
    assert bad.returncode!=0
print("RenderDragon uploaded-resource forensic reader: OK")
