#!/usr/bin/env python3
"""Retire unbound JSON UI coordinate hitboxes. Native SDK buttons own input."""
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
if __name__=="__main__":
    entry=(ROOT/"build/native-template/android/src/Entry.cpp").read_text()
    assert 'ButtonBuilder("optlevi.mods"' in entry and 'ButtonBuilder("optlevi.shaders"' not in entry
    assert 'unregisterButton("optlevi.shaders")' in entry
    assert "gameui::install" not in entry
    print("Coordinate touch fallback disabled; actual SDK click callbacks used")
