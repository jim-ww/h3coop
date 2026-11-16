"""Finds ZHMModSDK's pattern-located functions, hooks and globals in
HITMAN3.exe, the way the SDK does at startup, and prints them as
"address<TAB>kind<TAB>name<TAB>C type" lines for the Ghidra import.

Usage: python3 -I sdk_symbols.py <ZHMModSDK dir> <HITMAN3.exe>
"""
import re
import struct
import sys

sdk, exe = sys.argv[1], sys.argv[2]
data = open(exe, 'rb').read()

# PE sections, to search .text and map file offsets to addresses.
pe = struct.unpack_from('<I', data, 0x3C)[0]
sections_count = struct.unpack_from('<H', data, pe + 6)[0]
optional_size = struct.unpack_from('<H', data, pe + 20)[0]
image_base = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
sections = []
for i in range(sections_count):
    off = pe + 24 + optional_size + i * 40
    name = data[off:off + 8].rstrip(b'\0').decode()
    vsize, va, rsize, raw = struct.unpack_from('<IIII', data, off + 8)
    sections.append((name, va, vsize, raw, rsize))


def to_va(offset):
    for _, va, _, raw, rsize in sections:
        if raw <= offset < raw + rsize:
            return image_base + va + offset - raw
    return None


def to_offset(address):
    rva = address - image_base
    for _, va, vsize, raw, rsize in sections:
        if va <= rva < va + max(vsize, rsize):
            return raw + rva - va
    return None


text = next(s for s in sections if s[0] == '.text')


def search(pattern, mask):
    regex = b''.join(b'.' if m == '?' else re.escape(bytes([b])) for b, m in zip(pattern, mask))
    match = re.compile(regex, re.DOTALL).search(data, text[3], text[3] + text[4])
    return to_va(match.start()) if match else None


def rel32(address, at):
    return struct.unpack_from('<i', data, to_offset(address + at))[0]


def c_bytes(literal):
    # "\x40\x53..." pieces of a C string literal, possibly split over lines.
    text = ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', literal))
    return bytes(int(h, 16) for h in re.findall(r'\\x([0-9A-Fa-f]{2})', text))


def mask_of(literal):
    return ''.join(re.findall(r'"([x?]+)"', literal))


def split_args(body):
    args, depth, current = [], 0, ''
    for ch in body:
        if ch in '(<[':
            depth += 1
        elif ch in ')>]':
            depth -= 1
        if ch == ',' and depth == 0:
            args.append(current.strip())
            current = ''
        else:
            current += ch
    args.append(current.strip())
    return args


macro = re.compile(r'^(PATTERN_[A-Z_]+)\((.*?)\);', re.S | re.M)
for file in ('Src/Hooks.cpp', 'Src/Functions.cpp', 'Src/Globals.cpp'):
    for kind, body in macro.findall(open(f'{sdk}/{file}').read()):
        args = split_args(body)
        pattern, mask = c_bytes(args[0]), mask_of(args[1])
        match = search(pattern, mask)

        if kind == 'PATTERN_RELATIVE_GLOBAL':
            offset, ctype, name = int(args[2]), args[3], args[4]
            address = match and match + offset + 4 + rel32(match, offset)
        elif kind in ('PATTERN_VTABLE_HOOK', 'PATTERN_VTABLE_FUNCTION'):
            index, name, ctype = int(args[2]), args[3], args[4]
            if match:
                vtable = match + 7 + rel32(match, 3)
                address = struct.unpack_from('<Q', data, to_offset(vtable + index * 8))[0]
            else:
                address = None
        elif kind in ('PATTERN_RELATIVE_FUNCTION', 'PATTERN_RELATIVE_CALL_HOOK', 'PATTERN_CALL_HOOK'):
            name, ctype = args[2], args[3]
            address = match and match + 5 + rel32(match, 1)
        else:
            name, ctype = args[2], args[3]
            address = match

        ctype = ' '.join(ctype.split())
        if address:
            print(f'{address:#x}\t{kind}\t{name}\t{ctype}')
        else:
            print(f'not found: {kind} {name}', file=sys.stderr)
