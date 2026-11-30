#!/usr/bin/env python3
"""Regression for Test02 startup SIGABRT: every hook has a typed inventory slot."""
from pathlib import Path
import re

source = (Path(__file__).resolve().parents[1] / "src/android/ShaderRenderBridge.cpp").read_text()
inventory = source.split("#define OPTLEVI_GLES_COVERAGE(X)",1)[1].split("#define OPTLEVI_DEFINE_COVERAGE",1)[0]
entries = re.findall(r'X\((\w+), "(gl\w+)"\)', inventory)
assert len(entries) == len(set(entries)) == len({n for n, _ in entries})
assert len(entries) == len({api for _, api in entries})
calls = re.findall(r'hookEntry\((library|glesLibrary),coverage(\w+),(\w+)Direct,(\w+)Resolved,(\w+)Original\)', source)
assert calls
assert set(n for _, n, *_ in calls) == {n for n, _ in entries}, (entries, calls)
for lib, slot, direct, resolved, original in calls:
    assert slot == direct == resolved == original
    if slot in ("ClearBufferFv", "ClearBufferFi"):
        assert lib == "glesLibrary", "Optional clear entrypoint must wait for context"
assert "coverageFor(" not in source
assert "std::abort()" not in source
assert 'EntryCoverage& coverage,Fn direct' in source
assert 'const char* name=coverage.name;' in source
assert ("ClearBufferFv", "glClearBufferfv") in entries
assert ("ClearBufferFi", "glClearBufferfi") in entries
print(f"Startup hook inventory: {len(entries)} typed slots, {len(calls)} registration sites verified")
