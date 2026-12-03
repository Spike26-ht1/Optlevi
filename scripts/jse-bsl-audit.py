#!/usr/bin/env python3
"""Analyze official BSL source without redistributing the archive or shader source."""
import hashlib
import json
import posixpath
import re
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

archive, output = map(Path, sys.argv[1:3])
output.parent.mkdir(parents=True, exist_ok=True)
report = {"version": "10.1.8", "scope": "Desktop isolated source compilation and dependency audit; not Bedrock execution", "stages": []}
def fetch(url, limit):
    req = urllib.request.Request(url, headers={"User-Agent": "OptLevi-JSE/0.15.0 compatibility-test"})
    with urllib.request.urlopen(req, timeout=30) as response:
        data = response.read(limit + 1)
    if len(data) > limit:
        raise ValueError("Download exceeded size limit")
    return data

try:
    versions = json.loads(fetch("https://api.modrinth.com/v2/project/bsl-shaders/version", 16*1024*1024))
    matches = [v for v in versions if v.get("version_number", "").lower().removeprefix("v") == "10.1.8"]
    if not matches:
        raise RuntimeError("Official version 10.1.8 was not found")
    version = matches[0]
    item = next((f for f in version["files"] if f.get("primary")), version["files"][0])
    payload = fetch(item["url"], 64*1024*1024)
    actual = hashlib.sha512(payload).hexdigest()
    if actual != item["hashes"]["sha512"]:
        raise RuntimeError("Official SHA-512 verification failed")
    archive.write_bytes(payload)
    report.update({"filename": item["filename"], "version_id": version["id"], "sha512": actual, "source": "Modrinth official BSL project"})
    with zipfile.ZipFile(archive) as z:
        if len(z.infolist()) > 8192 or sum(f.file_size for f in z.infolist()) > 128*1024*1024:
            raise ValueError("Archive exceeds audit bounds")
        names = set(z.namelist())
        roots = sorted({n[:n.find("shaders/")+8] for n in names if "shaders/" in n and n.endswith(("final.vsh","final.fsh"))})
        if not roots:
            raise ValueError("No final wrappers found")
        root = roots[0]
        report["root"] = root
        stages = sorted(n for n in names if n.startswith(root) and n.endswith((".vsh",".fsh",".gsh",".csh")))
        report["stage_count"] = len(stages)
        report["dimensions"] = sorted({n[len(root):].split("/")[0] for n in stages if n[len(root):].startswith("world")})
        report["properties"] = sorted(n[len(root):] for n in names if n.startswith(root) and n.endswith(".properties"))
        include_re = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
        def expand(name, stack=(), budget=None):
            if budget is None:
                budget = [0]
            if len(stack) >= 32 or name in stack:
                raise ValueError("Include cycle/depth at " + name)
            if name not in names or not name.startswith(root):
                raise ValueError("Missing or out-of-root include: " + name)
            src = z.read(name).decode("utf-8-sig")
            budget[0] += len(src)
            if budget[0] > 8*1024*1024:
                raise ValueError("Expanded source budget exceeded")
            def sub(m):
                path = m.group(1)
                target = posixpath.normpath(root + path.lstrip("/") if path.startswith("/") else posixpath.join(posixpath.dirname(name), path))
                return expand(target, stack+(name,), budget)
            return include_re.sub(sub, src)
        # Actual named overworld stages, not substitute or synthetic shaders.
        for program in ("gbuffers_terrain","shadow","gbuffers_water","composite","composite1","final"):
            for suffix, kind in ((".vsh","vert"),(".fsh","frag")):
                choices = [root+"world0/"+program+suffix, root+program+suffix]
                name = next((n for n in choices if n in names), None)
                entry = {"program": program, "stage": kind, "path": name}
                if name is None:
                    entry["result"] = "not present"
                    report["stages"].append(entry)
                    continue
                try:
                    src = expand(name)
                    version_line = re.search(r'^\s*#\s*version\s+([^\r\n]+)', src, re.M)
                    entry["glsl"] = version_line.group(1).strip() if version_line else "unspecified"
                    entry["uniform_names"] = sorted(set(re.findall(r'\buniform\s+(?:[A-Za-z_]\w*\s+)?[A-Za-z_]\w*\s+([A-Za-z_]\w*)\s*(?:[;,\[])', src)))
                    entry["legacy_builtins"] = sorted(set(re.findall(r'\bgl_(?:Vertex|Normal|Color|MultiTexCoord\d+|ModelViewMatrix|ProjectionMatrix|TextureMatrix|FragData|FragColor|ftransform)\b', src)))
                    entry["has_render_targets"] = bool(re.search(r'DRAWBUFFERS|RENDERTARGETS', src))
                    entry["expanded_bytes"] = len(src.encode("utf-8"))
                    with tempfile.TemporaryDirectory() as tmp:
                        f = Path(tmp)/("stage."+kind)
                        f.write_text(src,encoding="utf-8")
                        result = subprocess.run(["glslangValidator","-S",kind,str(f)],capture_output=True,text=True,timeout=35)
                        entry["desktop_compile"] = "passed" if result.returncode == 0 else "failed"
                        # Do not distribute original source or compiler source excerpts.
                        entry["compiler_error_count"] = sum(line.startswith("ERROR:") for line in (result.stdout+result.stderr).splitlines())
                        entry["result"] = "compiled original stage" if result.returncode == 0 else "requires further compiler environment or source compatibility"
                except (ValueError, UnicodeError, subprocess.TimeoutExpired) as exc:
                    entry["result"] = "audit blocked"
                    entry["reason"] = type(exc).__name__
                report["stages"].append(entry)
                print("BSL",program,kind,entry.get("glsl",""),entry["result"],entry.get("compiler_error_count",""))
        report["compiled"] = sum(e.get("desktop_compile") == "passed" for e in report["stages"])
        report["attempted"] = sum("desktop_compile" in e for e in report["stages"])
        report["runtime_status"] = "Not executed in Bedrock; native geometry, shadow atlas, texture/material adapters and Iris program semantics required"
except Exception as exc:
    report["error"] = type(exc).__name__ + ": " + str(exc)
    raise
finally:
    output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")
    print("BSL audit:",report.get("compiled",0),"/",report.get("attempted",0),"isolated desktop stage compiles; no runtime claim")
