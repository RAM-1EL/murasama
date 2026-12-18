#!/usr/bin/env python3
"""MGR save converter, both ways: the PC (Steam) MGR.sav and the Xbox 360 save files this port reads (GameData_00..02).

  mgr_save.py to-console MGR.sav <output folder> [--slot N] [--out-slot N]
      a PC slot (0-2) as <output folder>/GameData_NN (NN = --out-slot)
  mgr_save.py to-pc GameData_NN <PC MGR.sav> <new MGR.sav> [--slot N]
      the console save in slot N (0-2) of a copy of an existing PC MGR.sav, written as a new file: what only the PC
      keeps (its 8 more chapters' records and clear flags, the keyboard bindings) and the other slots come from it

Neither format is encrypted or checksummed. PC: 3 slots of 36576 bytes, little-endian, no header.
Xbox 360: one file a slot, 16-byte header + 28640 bytes, big-endian. Same body, except that the PC has 8 more
chapters (40 rank records of 192 bytes, 40 clear flags) and 96 bytes of keyboard bindings at the end.
Offsets read in the game's own code (title update 0.0.4.4: sub_82C6F618 clears the body, sub_82C6C040 makes the
header). Never overwrites a file.
"""
import argparse
import os
import struct
import sys

PC_SLOT, BODY, HEADER = 36576, 28640, 16
# (first byte in the 360 body, one past the last, shift to the PC offset)
BLOCKS = [(0, 10704, 0),            # flags, 10 chapters x 5 difficulties x 192, statistics
          (10704, 21932, 7680),     # play time, trophies, items, progress, 10 x 5 clear flags
          (21932, 28640, 7840)]     # checkpoint, options
BYTES = [(10880, 19104),            # 257 items of 32 bytes, every field a byte
         (22004, 22048), (28552, 28592)]  # checkpoint names
NAMES = (22004, 28552)


def header(b):
    word = lambda o: struct.unpack_from(">I", b, o)[0]

    def chapter():  # sub_82C69650
        mode = word(28548) & 0xF00
        if mode == 0xC00: return 8
        if mode == 0xD00: return 9
        return {0x000: 0, 0xA00: 0, 0x100: 1, 0x200: 2, 0x300: 3, 0x400: 4, 0x500: 5, 0x600: 6,
                0x700: 7}.get(word(22000) & 0xF00, 0xFFFFFFFF)
    minutes = int(struct.unpack_from(">f", b, 10704)[0] / 60)
    first = sum(b[o] >= 3 for o in range(11776, 11873, 32)) + word(19136)
    second = sum(b[o] >= 3 for o in range(11904, 12033, 32)) + word(19140)
    return struct.pack(">IIBBHI", chapter(), minutes, first & 255, second & 255, 0, word(21584))


def swap(body):
    """Each 4-byte word reversed (the two byte orders), but for the byte fields."""
    raw = bytes(body)
    out = bytearray(raw)
    for o in range(0, BODY, 4):
        if not any(a <= o < z for a, z in BYTES):
            out[o:o + 4] = raw[o:o + 4][::-1]
    return out


def pad_names(body):
    for a in NAMES:  # the PC leaves uninitialised bytes after the name's end
        name = bytes(body[a:a + 32]).split(b"\0")[0]
        body[a:a + 32] = name.ljust(32, b"\0")


def to_console(pc):
    body = bytearray()
    for a, z, shift in BLOCKS:
        body += pc[a + shift:z + shift]
    assert len(body) == BODY
    body = swap(body)
    pad_names(body)
    return header(body) + bytes(body)


def to_pc(console, template):
    body = swap(console[HEADER:])
    pc = bytearray(template)
    for a, z, shift in BLOCKS:
        pc[a + shift:z + shift] = body[a:z]
    return bytes(pc)


def read(path, size, what):
    data = open(path, "rb").read()
    if len(data) != size:
        sys.exit(f"{path}: not {what} ({len(data)} bytes, {size} expected)")
    return data


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="way", required=True)
    c = sub.add_parser("to-console", help="PC slot -> GameData_NN")
    c.add_argument("sav"); c.add_argument("out")
    c.add_argument("--slot", type=int, default=0, choices=range(3))
    c.add_argument("--out-slot", type=int, default=2, choices=range(3))
    q = sub.add_parser("to-pc", help="GameData_NN -> a slot of a new MGR.sav")
    q.add_argument("gamedata"); q.add_argument("template"); q.add_argument("out")
    q.add_argument("--slot", type=int, default=0, choices=range(3))
    a = p.parse_args()
    if a.way == "to-console":
        data = read(a.sav, 3 * PC_SLOT, "a PC save")
        pc = data[a.slot * PC_SLOT:][:PC_SLOT]
        if not any(pc):
            sys.exit(f"PC slot {a.slot} is empty")
        os.makedirs(a.out, exist_ok=True)
        name = os.path.join(a.out, f"GameData_{a.out_slot:02d}")
        with open(name, "xb") as f:
            f.write(to_console(pc))
        print(f"PC slot {a.slot} -> {name}")
    else:
        console = read(a.gamedata, HEADER + BODY, "an Xbox 360 save")
        if not any(console[HEADER:]):
            sys.exit(f"{a.gamedata} is empty")
        data = bytearray(read(a.template, 3 * PC_SLOT, "a PC save"))
        start = a.slot * PC_SLOT
        slot = bytearray(data[start:start + PC_SLOT])
        if not any(slot):  # an empty slot has no keyboard bindings: those of a used one
            used = [data[i * PC_SLOT:(i + 1) * PC_SLOT] for i in range(3) if any(data[i * PC_SLOT:(i + 1) * PC_SLOT])]
            if used:
                slot[-96:] = used[0][-96:]
        data[start:start + PC_SLOT] = to_pc(console, slot)
        with open(a.out, "xb") as f:
            f.write(data)
        print(f"{a.gamedata} -> slot {a.slot} of {a.out} (the rest from {a.template})")


if __name__ == "__main__":
    main()
