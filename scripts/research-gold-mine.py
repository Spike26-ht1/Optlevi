#!/usr/bin/env python3
"""Read-only audit of uploaded RenderDragon materials and OptLevi device logs.

This never extracts archive paths, runs bundled Python wheels, or executes
third-party native-mod binaries. Output excludes raw user logs/source.
"""
import argparse
import io
import json
import re
import struct
import zipfile
from collections import Counter
from pathlib import Path, PurePosixPath

PASSES = ("Opaque","AlphaTest","Transparent","DepthOnlyOpaque","DepthOnlyAlphaTest")
MAX_ARCHIVE = 256*1024*1024
MAX_FILES = 4096

def verified_names(archive):
    files = archive.infolist()
    if len(files)>MAX_FILES or sum(item.file_size for item in files)>MAX_ARCHIVE:
        raise ValueError("Archive audit size limit exceeded")
    names = set()
    for item in files:
        name = item.filename
        path = PurePosixPath(name)
        if path.is_absolute() or ".." in path.parts or "\\" in name:
            raise ValueError("Unsafe ZIP path")
        names.add(name)
    return names

def read_utf8(archive, path):
    info = archive.getinfo(path)
    if info.file_size>4*1024*1024:
        raise ValueError("Input text file too large")
    return archive.read(path).decode("utf-8","replace")

def compiled_material_metadata(blob, label):
    """Only validate the known RenderDragon wrapper; never run binary shaders."""
    magic=b"\\x1a\\xda\\x11\\x0a"
    if len(blob)<68 or blob[:4]!=magic:
        return {"file":label,"valid_wrapper":False}
    sig_len=struct.unpack_from("<I",blob,8)[0]
    if sig_len!=39 or blob[12:51]!=b"RenderDragon.CompiledMaterialDefinition":
        return {"file":label,"valid_wrapper":False}
    fmt=struct.unpack_from("<I",blob,51)[0]
    token_len=struct.unpack_from("<I",blob,63)[0]
    if token_len>96 or 67+token_len>len(blob):
        return {"file":label,"valid_wrapper":False}
    name=blob[67:67+token_len].decode("ascii","replace")
    return {"file":label,"valid_wrapper":True,
        "material_name":name,"material_format":fmt,"size_bytes":len(blob),
        "platform_markers":{
            kind:blob.count(kind.encode("ascii"))
            for kind in ("ESSL_310","SPIRV","DXIL") if kind.encode("ascii") in blob
        },
        "has_renderchunk_name":b"RenderChunk" in blob}


def native_source_inventory(blob, label):
    """Read nested Levi source ZIPs without extracting or executing code."""
    with zipfile.ZipFile(io.BytesIO(blob)) as sub:
        names=verified_names(sub)
        code=[]
        for name in sorted(names):
            if "/src/" in name and name.endswith((".cpp",".hpp",".h")):
                code.append(read_utf8(sub,name))
        source="\\n".join(code)
        return {"archive":label,"files":len(names),
            "source_units":len(code),
            "has_license":any(re.search(r"/(?:LICENSE|COPYING)(?:\\.[^/]*)?$",n,re.I) for n in names),
            "has_build_id_verifier":bool(re.search(r"(BuildId|NT_GNU_BUILD_ID|noteMatches)",source)),
            "has_render_level_hook":"RenderLevel" in source,
            "has_render_stage_hook":"RenderStage" in source or "renderSignature" in source,
            "has_render_mesh_call":"RenderMesh" in source,
            "has_egl_hook":"eglSwapBuffers" in source,
            "uses_levis_hook":"pl::memory::hook" in source or "hooks.at(" in source,
            "has_gles_framebuffer_logic":"glBindFramebuffer" in source or "glBlitFramebuffer" in source}


def inspect(path):
    with zipfile.ZipFile(path) as archive:
        files = verified_names(archive)
        roots = [n[:-len("/Materials/RenderChunk/material.json")]
                 for n in files if n.endswith("/Materials/RenderChunk/material.json")]
        if len(roots)!=1: raise ValueError("Expected exactly one unpacked RenderChunk")
        root = roots[0]
        base = root+"/Materials/RenderChunk"
        material = json.loads(read_utf8(archive,base+"/material.json"))
        passes = {}
        for name in PASSES:
            item = base+"/passes/"+name+".json"
            if item not in files: continue
            variants = json.loads(read_utf8(archive,item)).get("variants",[])
            features = Counter(f"{key}={value}" for v in variants
                for key,value in v.get("flags",{}).items())
            passes[name]={"variants":len(variants),"flags":dict(sorted(features.items()))}
        newb = root+"/Materials/Newb/materials/RenderChunk/vertex.sc"
        src = read_utf8(archive,newb) if newb in files else ""
        includes = re.findall(r"#include\s*<([^>]+)>",src)
        missing = [name for name in includes
                   if not any(f.endswith("/"+name) for f in files)]
        common = root+"/Materials/Newb/common/material.json"
        builtins = json.loads(read_utf8(archive,common)).get("uniform_overrides",{}) if common in files else {}
        logs = {}
        for name in ("latest.log","previous.log"):
            filename = root+"/OptLevi/"+name
            if filename not in files: continue
            log = read_utf8(archive,filename)
            frames = [{"draws":int(d),"samples":int(s),"groups":int(g)}
                for d,s,g in re.findall(
                    r"Native GPU geometry census[^\n]*\n\s*outerDraws=(\d+)\s+samples=(\d+)\s+groups=(\d+)",log)]
            groups = []
            for pr,fbo,flags,count in re.findall(
                r"group=\d+\s+program=(\d+)\s+FBO=(\d+)\s+VAO=\d+\s+EBO=\d+\s+mode=\d+\s+flags=(\d+)\s+samples=(\d+)",log):
                group={"program":int(pr),"fbo":int(fbo),"flags":int(flags),"samples":int(count)}
                if group not in groups: groups.append(group)
            signals = sorted(set(re.findall(
                r"Native draw provider:\s*([^\n]+)",log)))
            layouts = sorted(set((int(t),int(st)) for t,st in re.findall(
                r"a_position[^\n]*storageType=(\d+)[^\n]*stride=(\d+)",log)))
            logs[name]={"census_frames":frames,"sampled_groups":groups[:30],
                        "provider_states":signals,"position_type_and_stride":layouts}
        nested = sorted(PurePosixPath(n).name for n in files
                        if n.startswith(root+"/Src_projects/") and n.endswith(".zip"))
        binaries = sorted(PurePosixPath(n).name for n in files
                          if n.startswith(root+"/Materials/materialbinfiles/") and n.endswith(".material.bin"))
        material_meta=[compiled_material_metadata(archive.read(root+"/Materials/materialbinfiles/"+file),file)
            for file in binaries]
        source_meta=[native_source_inventory(
            archive.read(root+"/Src_projects/"+file),file) for file in nested]
        return {"source":Path(path).name,"format_version":material.get("version"),
                "renderchunk_passes":passes,
                "renderchunk_binary_included":any(n.endswith("/RenderChunk.material.bin") for n in files),
                "other_material_bins":binaries,
                "compiled_material_metadata":material_meta,
                "native_source_inventory":source_meta,
                "newb_missing_includes":missing,
                "newb_camera_builtin":builtins.get("CameraPosition"),
                "newb_uses_native_model":"u_model[0]" in src,
                "newb_has_plant_wave":"nlWave(" in src,
                "newb_has_water_effect":"nlWater(" in src,
                "newb_has_canonical_block_id":"mc_Entity" in src,
                "nested_source_archives":nested,"logs":logs,
                "warning":"GLES program IDs, draw states and material names do not establish verified Minecraft phases or block identities. Nested source hook RVAs must be gated on exact executable build ID."}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("archive",type=Path)
    p.add_argument("--output",type=Path,help="Write metadata-only JSON to a local file")
    args=p.parse_args()
    try: result=inspect(args.archive)
    except (OSError,ValueError,KeyError,zipfile.BadZipFile,json.JSONDecodeError) as e:
        p.error(str(e))
    report=json.dumps(result,indent=2,ensure_ascii=False)+"\n"
    if args.output: args.output.write_text(report,encoding="utf-8")
    print(report,end="")

if __name__=="__main__": main()
