#!/usr/bin/env python3
"""Check what nhl24.xml does to an NHL 24 eboot.bin, the way NHL24-TallCedar-Native's MemoryPatcher applies it.

Two uses:

  python nhl24_patch_check.py --selftest OLD.xml NEW.xml
      Builds synthetic eboots (plain ELF and SELF) where the replay-compression code sits at another address than the
      one the fixed-address patch was made for, applies each XML, and says whether the je that the patch is for became a
      jmp. Exit code 0 when OLD fails and NEW passes.

  python nhl24_patch_check.py PATH\\TO\\eboot.bin [--xml PATH\\TO\\nhl24.xml] [--app-ver 01.60]
      Reads a real eboot.bin (decrypted SELF or ELF, as shadPS4 loads it) and reports, for every enabled line of the
      XML, which bytes it would overwrite and whether they are the ones the patch was made for. It also lists every place
      of the replay-compression signature 48 83 7F 08 00 74 48. Nothing is written: the eboot is only read.
      APP_VER is read from sce_sys\\param.sfo beside the eboot unless --app-ver is given.

Rules copied from src/common/memory_patcher.cpp (ApplyPatchesFromXML, PatchMemory, PatternScan):
- only <Metadata isEnabled="true" AppElf="eboot.bin">; a line that is not a mask is used only when AppVer is exactly the
  game's APP_VER; a mask line is used whatever AppVer says
- Type byte/bytes: image offset = Address - 0x400000, the value written as is (no check of what was there)
- Type mask: the image place that matches the signature (?? = any byte) + Offset (decimal, counted from the start of
  the match), used only when the signature occurs exactly once. A missing or repeated signature writes nothing; the old
  emulator wrote at 0 + Offset when the signature was not found.
"""
import argparse
import os
import struct
import sys
import xml.etree.ElementTree as ET

BASE = 0x400000
REPLAY_SIG = bytes.fromhex('48837F0800 7448'.replace(' ', ''))
REPLAY_JE = 5                    # the je opcode (0x74) in the signature

# What each fixed-address line of the shipped nhl24.xml was made to overwrite: image offset of the signature start,
# the signature (None = any byte), and where in it the line writes. From the comments of nhl24.xml and the LEVASTAK
# signatures in HajDEO/nhl24pc PR #50 (the dynamic-resolution lines are those signatures at fixed addresses).
DRS_SIGS = (
    ('C6 83 6E 01 00 00 01', 6),
    ('8A 86 6E 01 00 00 88 87 6E 01 00 00', 0),
    ('0F B6 8B 6E 01 00 00', 0),
    ('80 B8 6E 01 00 00 00 0F 85 ?? ?? ?? ??', 7),
)
KNOWN = {
    # (AppVer, Address of the first byte the entry writes) -> (name, signature text, offset of that byte in it)
    ('01.00', 0x068ACB70): ('replay', '48 83 7F 08 00 74 48', 5),
    ('01.60', 0x068E0770): ('replay', '48 83 7F 08 00 74 48', 5),
    ('01.00', 0x022C5992): ('drs1', *DRS_SIGS[0]), ('01.00', 0x05FB7734): ('drs2', *DRS_SIGS[1]),
    ('01.00', 0x0516E337): ('drs3', *DRS_SIGS[2]), ('01.00', 0x05E44C39): ('drs4', *DRS_SIGS[3]),
    ('01.60', 0x0224641B): ('drs1', *DRS_SIGS[0]), ('01.60', 0x05FDE7A4): ('drs2', *DRS_SIGS[1]),
    ('01.60', 0x0517F247): ('drs3', *DRS_SIGS[2]), ('01.60', 0x05E71A65): ('drs4', *DRS_SIGS[3]),
}


def pattern(text):
    return [None if t.startswith('?') else int(t, 16) for t in text.split()]


class Image:
    """The eboot as shadPS4 lays it out in memory: segments at base + p_vaddr, gaps between them unmapped."""

    def __init__(self, data):
        elf, places = 0, None
        if data[:4] == b'\x4f\x15\x3d\x1d':                      # SELF (core/loader/elf.h self_header)
            count = struct.unpack_from('<H', data, 24)[0]
            entries = [struct.unpack_from('<QQQQ', data, 32 + 32 * i) for i in range(count)]
            elf = 32 + 32 * count
            places = {(flags >> 20) & 0xfff: (off, size) for flags, off, size, _mem in entries if flags & 0x800}
        if data[elf:elf + 4] != b'\x7fELF':
            raise ValueError('not an ELF or SELF file')
        phoff, = struct.unpack_from('<Q', data, elf + 32)
        phnum, = struct.unpack_from('<H', data, elf + 56)
        segs = []
        for i in range(phnum):
            kind, _flags, off, vaddr, _paddr, filesz, memsz, _align = struct.unpack_from('<IIQQQQQQ', data,
                                                                                        elf + phoff + 56 * i)
            if kind not in (1, 0x61000010) or not memsz:          # PT_LOAD, PT_SCE_RELRO
                continue
            if places is not None:
                if i not in places:
                    continue
                off, filesz = places[i][0], min(filesz, places[i][1])
            segs.append((vaddr, memsz, off, filesz))
        if not segs:
            raise ValueError('no loadable segments')
        self.size = max(v + m for v, m, _o, _f in segs)
        self.mem = bytearray(self.size)
        self.mapped = []
        for vaddr, memsz, off, filesz in sorted(segs):
            self.mem[vaddr:vaddr + filesz] = data[off:off + filesz]
            end = (vaddr + memsz + 0x3fff) & ~0x3fff
            if self.mapped and self.mapped[-1][1] >= vaddr:
                self.mapped[-1][1] = max(self.mapped[-1][1], end)
            else:
                self.mapped.append([vaddr, end])
        self.orig = bytes(self.mem)

    def readable(self, start, size):
        return any(a <= start and start + size <= b for a, b in self.mapped)

    def find_all(self, pat, mem=None):
        """Every image offset where `pat` matches, in order, looking only at mapped ranges (as the fixed PatternScan).
        mem: the bytes to look in (default: the image as patched so far)."""
        mem = self.mem if mem is None else mem
        out = []
        k = next((i for i, b in enumerate(pat) if b is not None), None)
        for a, b in self.mapped:
            b = min(b, self.size)
            if k is None:
                out.extend(range(a, b - len(pat) + 1))
                continue
            needle, pos = bytes([pat[k]]), a + k
            while True:
                j = mem.find(needle, pos, b)
                if j < 0:
                    break
                s = j - k
                if s >= a and s + len(pat) <= b and all(p is None or mem[s + n] == p for n, p in enumerate(pat)):
                    out.append(s)
                pos = j + 1
        return out

    def matches_at(self, at, pat, mem=None):
        mem = self.orig if mem is None else mem
        return 0 <= at and at + len(pat) <= self.size and all(p is None or mem[at + k] == p for k, p in enumerate(pat))


def read_app_ver(eboot):
    path = os.path.join(os.path.dirname(eboot), 'sce_sys', 'param.sfo')
    with open(path, 'rb') as f:
        d = f.read()
    if d[:4] != b'\0PSF':
        raise ValueError(f'{path} is not a param.sfo')
    keys, values, count = struct.unpack_from('<III', d, 8)
    for i in range(count):
        key_off, _fmt, length, _max, data_off = struct.unpack_from('<HHIII', d, 20 + 16 * i)
        name = d[keys + key_off:d.index(b'\0', keys + key_off)].decode()
        if name == 'APP_VER':
            return d[values + data_off:values + data_off + length].split(b'\0')[0].decode()
    raise ValueError('param.sfo has no APP_VER')


def apply(image, xml_text, app_ver, fixed_patcher=True):
    """Applies the XML to image.mem. Returns [(entry, line text, image offset or None, what happened)]."""
    root = ET.fromstring(xml_text)
    out = []
    for meta in root.findall('Metadata'):
        if meta.get('isEnabled') != 'true' or meta.get('AppElf') != 'eboot.bin':
            continue
        name, matches = meta.get('Name'), meta.get('AppVer') == app_ver
        for line in meta.find('PatchList'):
            kind, addr, value = line.get('Type'), line.get('Address'), line.get('Value', '')
            text = f'{kind} {addr} = {value}' + (f' (Offset {line.get("Offset")})' if line.get('Offset') else '')
            if not matches and kind not in ('mask', 'mask_jump32'):
                continue
            if kind in ('byte', 'bytes'):
                at = int(addr, 16) - BASE
                raw = bytes([int(value, 16)]) if kind == 'byte' else bytes.fromhex(value)
                if not image.readable(at, len(raw)):
                    out.append((name, text, at, 'CRASH: writes into an unmapped part of the image'))
                    continue
                image.mem[at:at + len(raw)] = raw
                out.append((name, text, at, 'written'))
            elif kind == 'mask':
                hits = image.find_all(pattern(addr))
                if not hits:
                    out.append((name, text, None, 'not applied: signature not found' if fixed_patcher else
                                'CRASH: signature not found, the old emulator writes at address 0 + Offset'))
                    continue
                if len(hits) > 1:
                    out.append((name, text, None,
                                f'not applied: signature is in {len(hits)} places (expected one)'))
                    continue
                at = hits[0] + int(line.get('Offset') or 0)
                image.mem[at:at + len(value) // 2] = bytes.fromhex(value)
                out.append((name, text, at, 'written (one place)'))
            else:
                out.append((name, text, None, f'type {kind} is not checked by this script'))
    return out


def replay_state(image):
    """[(image offset of the signature, the je byte now)] for every place of the replay signature in the original."""
    return [(at, image.mem[at + REPLAY_JE]) for at in image.find_all(list(REPLAY_SIG), image.orig)]


def report(eboot, xml_path, app_ver):
    with open(eboot, 'rb') as f:
        image = Image(f.read())
    app_ver = app_ver or read_app_ver(eboot)
    with open(xml_path, encoding='utf-8') as f:
        xml_text = f.read()
    print(f'eboot: {eboot}\nAPP_VER: {app_ver}\nimage size: {image.size:#x}, mapped: '
          + ', '.join(f'{a:#x}-{b:#x}' for a, b in image.mapped))
    sites = image.find_all(list(REPLAY_SIG))
    print(f'replay-compression signature 48 83 7F 08 00 74 48: {len(sites)} place(s): '
          + ', '.join(f'Address {BASE + s + REPLAY_JE:#010x} (je)' for s in sites))
    bad = 0
    for name, text, at, what in apply(image, xml_text, app_ver):
        verdict = ''
        if at is not None and text.split()[0] in ('byte', 'bytes'):
            known = KNOWN.get((app_ver, int(text.split()[1], 16)))
            if known:
                tag, sig, k = known
                ok = image.matches_at(at - k, pattern(sig))
                verdict = f'  [{tag}: the bytes there are {"the ones it was made for" if ok else "NOT the ones it was made for"}]'
                bad += not ok
        print(f'- {name}: {text}: {what}' + (f' at image offset {at:#x} (was {image.orig[at]:02X})' if at is not None
                                              and at < image.size else '') + verdict)
    state = replay_state(image)
    patched = [s for s, b in state if b == 0xEB]
    print('replay compression: ' + ('patched (je -> jmp) at ' + ', '.join(f'{BASE + s + REPLAY_JE:#010x}' for s in patched)
                                    if patched else 'NOT patched: the je byte is still 74 at '
                                    + ', '.join(f'{BASE + s + REPLAY_JE:#010x}' for s, b in state if b != 0xEB)))
    return 0 if len(patched) == 1 and len(state) == 1 and not bad else 1


# --- self test ------------------------------------------------------------------------------------------------------
def synthetic(kind, replay_at, size=0x6A00000, gap=None, second_at=None):
    """An eboot of `size` bytes of 0x8B ('mov' bytes) with the replay signature at image offset replay_at. kind: 'elf' or
    'self'. gap: (start, end) image range left out of the segments, as an unmapped gap. second_at: another place for
    the same signature."""
    mem = bytearray(b'\x8b') * size
    for at in (replay_at, second_at):
        if at is not None:
            mem[at:at + len(REPLAY_SIG)] = REPLAY_SIG
    segs = [(0, size)] if gap is None else [(0, gap[0]), (gap[1], size - gap[1])]
    phdrs = b''
    body = b''
    data_off = 0x1000
    file_offsets = []
    for vaddr, length in segs:
        file_offsets.append(data_off + len(body))
        phdrs += struct.pack('<IIQQQQQQ', 1, 5, data_off + len(body), vaddr, vaddr, length, length, 0x4000)
        body += mem[vaddr:vaddr + length]
    elf_head = bytearray(64)
    elf_head[:4] = b'\x7fELF'
    struct.pack_into('<Q', elf_head, 32, 64)            # e_phoff
    struct.pack_into('<H', elf_head, 56, len(segs))     # e_phnum
    elf = bytes(elf_head) + phdrs
    if kind == 'elf':
        return elf + b'\0' * (data_off - len(elf)) + body
    # SELF: header, one entry per segment (blocked, id = phdr index), then the ELF header; segment data at its own place
    count = len(segs)
    head = bytearray(32)
    head[:4] = b'\x4f\x15\x3d\x1d'
    struct.pack_into('<H', head, 24, count)
    start = 32 + 32 * count + len(elf)
    start = (start + 0xfff) & ~0xfff
    entries = b''
    pos = start
    for i, (vaddr, length) in enumerate(segs):
        entries += struct.pack('<QQQQ', (i << 20) | 0x800, pos, length, length)
        pos += length
    return bytes(head) + entries + elf + b'\0' * (start - (32 + 32 * count + len(elf))) + body


def selftest(old_xml, new_xml):
    with open(old_xml, encoding='utf-8') as f:
        old = f.read()
    with open(new_xml, encoding='utf-8') as f:
        new = f.read()
    cases = [
        # name, eboot kind, app_ver, image offset of the signature, gap, the fixed emulator?, want the je patched
        ('01.60 dump as the patch was made for', 'self', '01.60', 0x64E076B, None, True),
        ('01.00 dump as the patch was made for', 'elf', '01.00', 0x64ACB6B, None, True),
        ('01.00 dump with the code elsewhere (PR #47: 0x68D8F70)', 'self', '01.00', 0x64D8F6B, None, True),
        ('01.60 dump with the code elsewhere', 'elf', '01.60', 0x64E1000, None, True),
        ('01.60 eboot behind a param.sfo that says 01.00', 'self', '01.00', 0x64E076B, None, True),
        ('CUSA37934 01.60 with the code elsewhere', 'self', '01.60', 0x64E2A6B, None, True),
    ]
    failed = {'old': 0, 'new': 0}
    for name, kind, ver, at, gap, want in cases:
        data = synthetic(kind, at, gap=gap)
        for label, text in (('old', old), ('new', new)):
            image = Image(data)
            log = apply(image, text, ver)
            je = image.mem[at + REPLAY_JE]
            # a fixed-address replay write that did not land on the je overwrote other code
            wrong = [o for n, _t, o, _w in log if o is not None and 'replay' in n.lower() and o != at + REPLAY_JE]
            ok = (je == 0xEB) == want and not wrong
            failed[label] += not ok
            detail = f'je at {BASE + at + REPLAY_JE:#x} is {je:02X}'
            if wrong:
                detail += '; 0xEB written into other code at ' + ', '.join(f'{BASE + o:#x}' for o in wrong)
            print(f'{"PASS" if ok else "FAIL"}  {label} xml, {name}: {detail}')
    # No signature at all: nothing must be written, and the fixed emulator skips the mask.
    for label, text in (('old', old), ('new', new)):
        image = Image(synthetic('elf', None, size=0x200000))
        log = apply(image, text, '01.20')
        crash = [w for _n, _t, _o, w in log if w.startswith('CRASH')]
        print(f'{"PASS" if not crash else "FAIL"}  {label} xml, game version without the signature: '
              + ('; '.join(w for *_x, w in log) or 'nothing applied'))
        failed[label] += bool(crash)
    image = Image(synthetic('elf', None, size=0x200000))
    log = apply(image, new, '01.60', fixed_patcher=False)
    print('note  new xml on an emulator WITHOUT the mask fix, game without the signature: '
          + '; '.join(w for *_x, w in log if 'replay' in _x[0].lower()))
    # A signature in two places is ambiguous: the new emulator must write nothing.
    image = Image(synthetic('self', 0x64E076B, second_at=0x6500000))
    log = apply(image, new, '01.60')
    sites = [s for s, _b in replay_state(image)]
    untouched = len(sites) == 2 and all(image.mem[s + REPLAY_JE] == REPLAY_SIG[REPLAY_JE] for s in sites)
    note = any('not applied' in w and '2 places' in w for _n, _t, _o, w in log)
    print(('PASS' if untouched and note else 'FAIL')
          + f'  new xml, signature in two places: je bytes are still 74 at {len(sites)} place(s); '
          + '; '.join(w for *_x, w in log if 'not applied' in w))
    failed['new'] += not (untouched and note)
    print(f"old xml: {failed['old']} failed; new xml: {failed['new']} failed")
    return 0 if failed['old'] and not failed['new'] else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('eboot', nargs='?')
    ap.add_argument('--xml', help='the nhl24.xml to check (default: release/user/patches/nhl24.xml under the repo root)')
    ap.add_argument('--app-ver')
    ap.add_argument('--selftest', nargs=2, metavar=('OLD_XML', 'NEW_XML'))
    a = ap.parse_args()
    if a.selftest:
        return selftest(*a.selftest)
    if not a.eboot:
        ap.error('give an eboot.bin or --selftest')
    xml_path = a.xml or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'release', 'user', 'patches',
                                     'nhl24.xml')
    return report(a.eboot, xml_path, a.app_ver)


if __name__ == '__main__':
    sys.exit(main())
