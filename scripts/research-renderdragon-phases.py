#!/usr/bin/env python3
"""Read-only ELF64 AArch64 RenderDragon callback inventory.

Requires ordinary section-backed RELA relocations. It reports candidates,
not hook addresses verified for another build, callable ABIs, or draw order.
No game binary or game code is written to the report.
"""
import argparse
import collections
import hashlib
import json
import mmap
import re
import struct
from pathlib import Path

PREFIX = b'NSt6__ndk110__function6__funcI'
EXTRACT = b'9drawutils27extractAndDrawWithExclusionIJ'
BATCHED = b'9drawutils33declareExtractAndDrawBatchedTasks'
PRODUCERS = {
    b'framebuilderInsertTerrainCommandsForChunks': 'terrain command construction',
    b'17_insertChunkLayer': 'chunk layer construction',
    b'IZL12_renderLayer': 'chunk layer rendering',
    b'BgfxFrameBuilder8endFrame': 'end-frame callback',
    b'CommandListQueue13generateAsync': 'asynchronous queue wrapper',
}

def check(condition, reason):
    if not condition:
        raise ValueError(reason)

class Elf:
    def __init__(self, data):
        self.data = data
        check(data[:6] == b'\x7fELF\x02\x01', 'Expected little-endian ELF64')
        h = struct.unpack_from('<16sHHIQQQIHHHHHH', data)
        check(h[2] == 183 and h[1] == 3, 'Expected AArch64 shared object')
        self.loads = []
        self.build_id = None
        for i in range(h[10]):
            p = struct.unpack_from('<IIQQQQQQ', data, h[5] + i*h[9])
            typ, flags, off, va, _, size, _, _ = p
            check(off <= len(data) and size <= len(data)-off, 'Invalid program segment')
            if typ == 1:
                self.loads.append((va, off, size, flags))
            if typ == 4:
                j = off
                while j+12 <= off+size:
                    n, d, t = struct.unpack_from('<III', data, j); j += 12
                    check(n <= off+size-j, 'Invalid ELF note')
                    name = data[j:j+n]; j += (n+3)&~3
                    check(d <= off+size-j, 'Invalid ELF descriptor')
                    desc = data[j:j+d]; j += (d+3)&~3
                    if t == 3 and name.rstrip(b'\0') == b'GNU':
                        self.build_id = desc.hex()
        check(bool(self.build_id), 'GNU build ID unavailable')
        check(h[12] and h[13] < h[12] and h[11] >= 64, 'ELF section table required')
        sections = [struct.unpack_from('<IIQQQQIIQQ', data, h[6]+i*h[11]) for i in range(h[12])]
        st = sections[h[13]]; names = data[st[4]:st[4]+st[5]]
        self.sections = {}
        for s in sections:
            end = names.find(b'\0', s[0]); check(end >= 0, 'Malformed section name')
            self.sections[names[s[0]:end].decode('ascii')] = s
        check('.rela.dyn' in self.sections and '.rodata' in self.sections and '.text' in self.sections,
              'This audit requires ordinary .rela.dyn, .rodata and .text; packed RELR/APS2-only images unsupported')
    def executable(self, addr):
        s = self.sections['.text']
        return addr % 4 == 0 and s[3] <= addr and addr+4 <= s[3]+s[5]
    def raw(self, addr, length):
        for va, off, size, _ in self.loads:
            if va <= addr and addr+length <= va+size:
                return self.data[off+addr-va:off+addr-va+length]
        raise ValueError('Unmapped file address')
    def relative_relocations(self):
        s = self.sections['.rela.dyn']
        check(s[9] == 24 and s[5] % 24 == 0, 'Unexpected RELA entry size')
        # AArch64 R_AARCH64_RELATIVE, with no dynamic symbol.
        for off, info, val in struct.iter_unpack('<QQq', self.data[s[4]:s[4]+s[5]]):
            if info == 1027:
                yield off, val

def classify(name):
    for key, label in PRODUCERS.items():
        if key in name:
            return 'producer', label, None
    if BATCHED in name:
        tail = name.split(BATCHED, 1)[1]
        # The explicit pass group follows the complete Frame type. Stop
        # before RenderContext and the registry's inventory of all passes.
        m = re.search(rb'EEEEJ(NS\d+_10components.*?)ENS\d+_13RenderContext', tail)
        if not m or len(m.group(1)) > 350:
            return None
        head = m.group(1)
        passes = [p for p in (b'Opaque', b'AlphaTest', b'Transparent', b'StencilWrite')
                  if re.search(rb'defaultpasses\d+'+p, head)]
        return 'batched-task', passes[0].decode() if len(passes) == 1 else 'special', head.decode('ascii')
    if EXTRACT not in name:
        return None
    tail = name.split(EXTRACT, 1)[1]
    # Only look at the first explicit template argument group, not the
    # later registry inventory (which lists ALL component types).
    if tail.startswith(b'NS6_8registry'):
        return None
    end = tail.find(b'EEJ')
    if end < 0 or end > 350:
        return None
    head = tail[:end]
    passes = [p for p in (b'Opaque', b'AlphaTest', b'Transparent', b'StencilWrite')
              if re.search(rb'defaultpasses\d+'+p, head)]
    phase = passes[0].decode() if len(passes) == 1 else 'special'
    return 'extraction-predicate', phase, head.decode('ascii')

def forwarding_target(elf, address):
    # The observed stateless callable wrapper forwards its two references
    # in x0/x1, then uses an unconditional B to a common implementation.
    a, b, branch = struct.unpack('<III', elf.raw(address, 12))
    if (a, b) != (0xaa0103e0, 0xaa0203e1) or branch & 0xfc000000 != 0x14000000:
        return None
    imm = branch & 0x03ffffff
    if imm & 0x02000000:
        imm -= 0x04000000
    target = address+8+imm*4
    return target if elf.executable(target) else None


def audit(data):
    elf = Elf(data)
    ro = elf.sections['.rodata']; raw = data[ro[4]:ro[4]+ro[5]]
    names = {}
    for match in re.finditer(re.escape(PREFIX)+rb'[^\x00]+\x00', raw):
        name = match.group()[:-1]
        if len(name) > 65536 or not name.isascii():
            continue
        kind = classify(name)
        if kind:
            names[ro[3]+match.start()] = (kind, hashlib.sha256(name).hexdigest())
    # Itanium RTTI typeinfo+8 points to the NUL-terminated type name.
    refs = collections.defaultdict(list)
    rel = dict(elf.relative_relocations())
    for off, val in rel.items():
        if val in names:
            refs[val].append(off-8)
    info_to_name = {ti: name for name, infos in refs.items() for ti in infos}
    rows = []
    for off, val in rel.items():
        if val not in info_to_name:
            continue
        # Primary vtable: zero offset-to-top, typeinfo, then 9 executable
        # libc++ __function:: __func virtual slots. Invocation is slot 6
        # in this layout. Verify all 9; don't apply it to arbitrary RTTI.
        point = off+8
        if elf.raw(off-8, 8) != bytes(8):
            continue
        slots = [rel.get(point+8*i, 0) for i in range(9)]
        if not all(elf.executable(x) for x in slots):
            continue
        name = info_to_name[val]
        (family, category, explicit_args), digest = names[name]
        target = forwarding_target(elf, slots[6])
        rows.append({'forwarding_target_rva':hex(target) if target is not None else None, 'family':family, 'category':category, 'explicit_template_args':explicit_args,
                     'type_name_sha256':digest,'type_name_rva':hex(name),'typeinfo_rva':hex(val),
                     'vtable_address_point_rva':hex(point),'invoke_candidate_rva':hex(slots[6]),
                     'verification':'RTTI/name + primary vtable + 9 executable RELA targets; slot 6 candidate, ABI unverified'})
    rows.sort(key=lambda x: int(x['type_name_rva'],16))
    return {'build_id':elf.build_id,'classification':'offline evidence only; no native hooks enabled',
            'name_candidates':len(names),'relocation_backed_candidates':len(rows),
            'by_family':dict(collections.Counter(r['family'] for r in rows)),
            'batched_forwarding_targets':dict(collections.Counter(r['forwarding_target_rva'] for r in rows if r['family']=='batched-task' and r['forwarding_target_rva'])),
            'by_category':dict(collections.Counter(r['category'] for r in rows)), 'callbacks':rows}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('elf',type=Path);p.add_argument('-o','--output',type=Path)
    a=p.parse_args()
    try:
        with a.elf.open('rb') as f, mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as m:
            result=audit(m)
        output=json.dumps(result,indent=2)+'\n'
        if a.output: a.output.write_text(output)
        else: print(output,end='')
    except (ValueError, OSError, struct.error) as e:
        p.exit(2,f'ELF audit failed: {e}\n')
if __name__=='__main__': main()
