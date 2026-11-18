#!/usr/bin/env python3
"""Reads MSVC RTTI for vtables straight from HITMAN3.exe: the class, the
offset of the subobject the vtable belongs to, the base classes at that
offset (the interface the vtable implements) and its first slots.

Usage: rtti.py [--slots N] 0x141dd83c8 ...  (vtable addresses, e.g. from
query.sh symbols ZHitman5)
"""
import argparse
import pathlib
import struct

EXE = pathlib.Path(__file__).resolve().parent.parent.parent / "Retail" / "HITMAN3.exe"


class Image:
    def __init__(self, path):
        self.data = path.read_bytes()
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        sections, optional = struct.unpack_from("<H", self.data, pe + 6)[0], struct.unpack_from("<H", self.data, pe + 20)[0]
        self.base = struct.unpack_from("<Q", self.data, pe + 48)[0]
        self.sections = []
        for i in range(sections):
            _, size, rva, raw_size, raw = struct.unpack_from("<8sIIII", self.data, pe + 24 + optional + 40 * i)
            self.sections.append((rva, max(size, raw_size), raw))

    def offset(self, address):
        rva = address - self.base
        for start, size, raw in self.sections:
            if start <= rva < start + size:
                return raw + rva - start
        raise ValueError(f"{address:#x} is not in the image")

    def u32(self, address):
        return struct.unpack_from("<I", self.data, self.offset(address))[0]

    def i32(self, address):
        return struct.unpack_from("<i", self.data, self.offset(address))[0]

    def u64(self, address):
        return struct.unpack_from("<Q", self.data, self.offset(address))[0]

    def name(self, type_descriptor):
        start = self.offset(type_descriptor + 16)
        return self.data[start:self.data.index(b"\0", start)].decode("latin1")


def describe(image, vtable, slots):
    locator = image.u64(vtable - 8)
    offset = image.i32(locator + 4)
    hierarchy = image.base + image.u32(locator + 16)
    count, bases = image.u32(hierarchy + 8), image.base + image.u32(hierarchy + 12)
    here = []
    for i in range(count):
        base = image.base + image.u32(bases + 4 * i)
        if image.i32(base + 8) == offset:
            here.append(image.name(image.base + image.u32(base)))
    print(f"{vtable:#x} {image.name(image.base + image.u32(locator + 12))} +{offset:#x}: {', '.join(here)}")
    for slot in range(slots):
        print(f"  vf{slot} +{slot * 8:#x} {image.u64(vtable + slot * 8):#x}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--slots", type=int, default=0, help="also list this many slots")
    parser.add_argument("vtables", nargs="+", type=lambda text: int(text, 16))
    arguments = parser.parse_args()
    image = Image(EXE)
    for vtable in arguments.vtables:
        describe(image, vtable, arguments.slots)


if __name__ == "__main__":
    main()
