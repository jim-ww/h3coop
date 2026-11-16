"""Turns clang -fdump-record-layouts output, and the enums of the given
headers, into JSON for ImportTypes.java: {records: [{name, size, align,
members: [{offset, kind, type, name, bits}]}], enums: [{name, size, values}]},
keeping direct members only (nested ones belong to their own records).

Usage: python3 -I layouts.py dump.layout... --enums header.h... > types.json
"""
import json
import re
import sys

SKIP = re.compile(r'^(std::|fmt::|spdlog::|simdjson::|ImGui|ImVec|ImFont|ImDraw|Im[A-Z]|tagRECT|_|<anonymous)')
line_re = re.compile(r'^\s*(?:(0x[0-9a-f]+|\d+)(?::(\d+)-(\d+))?)?\s*\|(\s*)(.*)$')
records = {}


def normal(name):
    # Clang writes "TArray<class ZString>" in some places and "TArray<ZString>"
    # in others, and C's _Bool for bool.
    name = re.sub(r'\b(class|struct|union|enum) ', '', name)
    name = re.sub(r'\s+>', '>', name).replace('_Bool', 'bool')
    return ' '.join(name.split())


arguments = sys.argv[1:]
split = arguments.index('--enums') if '--enums' in arguments else len(arguments)
dumps, headers = arguments[:split], arguments[split + 1:]

for path in dumps:
    blocks = open(path, errors='replace').read().split('*** Dumping AST Record Layout')

    for block in blocks[1:]:
        lines = [l for l in block.splitlines() if '|' in l]
        if not lines:
            continue

        head = line_re.match(lines[0])
        name = normal(head.group(5))
        is_union = head.group(5).startswith('union')
        if name in records or SKIP.match(name) or '(anonymous' in name:
            continue

        size_match = re.search(r'sizeof=(\d+), (?:dsize=\d+, )?align=(\d+)', block)
        if not size_match:
            continue

        members = []
        for line in lines[1:]:
            m = line_re.match(line)
            if not m or m.group(1) is None:
                continue

            indent = len(m.group(4)) - 1
            if indent != 2:  # direct members only
                continue

            offset = int(m.group(1), 0)
            text = m.group(5).strip()
            bits = None
            if m.group(2) is not None:
                bits = [int(m.group(2)), int(m.group(3))]

            base = re.match(r'^(?:class|struct) (.+) \((?:primary |virtual )?base\)$', text)
            vfptr = re.match(r'^\((.+) vftable pointer\)$', text)

            if base:
                members.append({'offset': offset, 'kind': 'base', 'type': normal(base.group(1)), 'name': 'base_' + re.sub(r'\W', '_', base.group(1))})
            elif vfptr:
                members.append({'offset': offset, 'kind': 'vfptr', 'type': vfptr.group(1), 'name': 'vftable'})
            elif text.startswith('(') and 'vbtable' in text:
                members.append({'offset': offset, 'kind': 'vbptr', 'type': '', 'name': 'vbtable'})
            else:
                field = re.match(r'^(.*?)\s*(\w+)$', text)
                if not field:
                    continue
                ctype = normal(field.group(1))
                members.append({'offset': offset, 'kind': 'field', 'type': ctype, 'name': field.group(2), 'bits': bits})

        records[name] = {
            'name': name,
            'union': is_union,
            'size': int(size_match.group(1)),
            'align': int(size_match.group(2)),
            'members': members,
        }

SIZES = {'char': 1, 'int8_t': 1, 'uint8_t': 1, 'unsigned char': 1, 'short': 2, 'int16_t': 2, 'uint16_t': 2,
         'unsigned short': 2, 'int64_t': 8, 'uint64_t': 8, 'long long': 8, 'unsigned long long': 8}
enums = {}

for header in headers:
    text = open(header, errors='replace').read()

    for m in re.finditer(r'\benum\s+(?:class\s+)?(\w+)\s*(?::\s*([\w ]+?))?\s*\{([^}]*)\}', text):
        name, base, body = m.group(1), (m.group(2) or 'int').strip(), m.group(3)
        if name in enums:
            continue

        values, current = {}, -1
        for entry in re.sub(r'//[^\n]*', '', body).split(','):
            entry = entry.strip()
            if not entry:
                continue
            key, _, value = entry.partition('=')
            try:
                current = int(value.strip(), 0) if value.strip() else current + 1
            except ValueError:
                current += 1
            values[key.strip()] = current

        enums[name] = {'name': name, 'size': SIZES.get(base, 4), 'values': values}

json.dump({'records': list(records.values()), 'enums': list(enums.values())}, sys.stdout, indent=0)
