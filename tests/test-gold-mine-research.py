#!/usr/bin/env python3
"""Regression test with generated fake materials/logs, not user files."""
import json
import io
import struct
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
        wrapper=(b"\\x1a\\xda\\x11\\x0a"+b"\\x00"*4+
                 struct.pack("<I",39)+b"RenderDragon.CompiledMaterialDefinition"+
                 struct.pack("<I",26)+b"\\x00"*4+b"ENON"+struct.pack("<I",5)+
                 b"Actor"+b"ESSL_310")
        z.writestr("test/Materials/materialbinfiles/Actor.material.bin",wrapper)
        with io.BytesIO() as nested:
            with ZipFile(nested,"w") as sub:
                sub.writestr("sample/src/hook.cpp","NT_GNU_BUILD_ID RenderLevel RenderMesh")
                sub.writestr("sample/LICENSE","MIT")
            z.writestr("test/Src_projects/native-sample.zip",nested.getvalue())
        z.writestr("test/OptLevi/latest.log","""Native draw provider: not registered; callbacks=0
Native GPU geometry census (sampled, unclassified; no block or phase guarantee):
  outerDraws=242 samples=24 groups=1 droppedGroups=0 schedule=first24+every256 cap96
  group=1 program=150 FBO=0 VAO=1 EBO=6257 mode=4 flags=219 samples=24 drawRange=1-24 countRange=114-4182 maxInstances=1 indexOffset=6144-96 EBOlast=5688
""")
    run=subprocess.run([sys.executable,str(script),str(archive)],text=True,capture_output=True)
    assert run.returncode==0,run.stderr
    report=json.loads(run.stdout)
    assert report["renderchunk_passes"]["Opaque"]["variants"]==1
    assert report["renderchunk_binary_included"] is False
    assert report["compiled_material_metadata"][0]["material_name"]=="Actor"
    assert report["compiled_material_metadata"][0]["material_format"]==26
    assert report["compiled_material_metadata"][0]["platform_markers"]["ESSL_310"]==1
    assert report["native_source_inventory"][0]["has_build_id_verifier"]
    assert report["native_source_inventory"][0]["has_render_mesh_call"]
    assert report["native_source_inventory"][0]["has_license"]
    assert report["newb_missing_includes"]==["newb/main.sh"]
    assert report["logs"]["latest.log"]["sampled_groups"][0]["flags"]==219
    with ZipFile(archive,"a") as z:z.writestr("../escape", "unsafe")
    bad=subprocess.run([sys.executable,str(script),str(archive)],text=True,capture_output=True)
    assert bad.returncode!=0
print("RenderDragon uploaded-resource forensic reader: OK")
