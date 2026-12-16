"""Builds TogetherTrade.esp: three chests in a small interior cell nobody can reach, which
the DLL opens remotely:

    TogetherTrade.esp|804  Send box     you put items in to send them
    TogetherTrade.esp|805  Parcel       shows one parcel while you look through it
    TogetherTrade.esp|806  Trade inbox  what you kept from parcels

The plugin is ESL-flagged, so it doesn't use a load order slot. Record layouts follow
xEdit's definitions (wbDefinitionsTES5.pas).

Usage: python make_esp.py <output path>
"""

import os
import struct
import sys

MASTERS = ["Skyrim.esm"]
SELF = len(MASTERS) << 24            # our own forms use the index after our masters
FORM_VERSION = 44                    # Skyrim SE records

CHESTS = [
    # base ID, ref ID, editor ID, name shown in the container menu
    (0x800, 0x804, "TogetherTrade_SendBox", "Send"),
    (0x801, 0x805, "TogetherTrade_Parcel", "Parcel"),
    (0x802, 0x806, "TogetherTrade_Inbox", "Trade Inbox"),
]
CELL_ID = SELF | 0x803


def zstring(text):
    return text.encode("cp1252") + b"\0"


def subrecord(sig, data):
    assert len(sig) == 4 and len(data) < 0x10000
    return sig.encode("ascii") + struct.pack("<H", len(data)) + data


def record(sig, form_id, payload, flags=0):
    return sig.encode("ascii") + struct.pack("<IIIHHHH", len(payload), flags, form_id, 0, 0, FORM_VERSION, 0) + payload


def group(label, records):
    body = b"".join(records)
    return b"GRUP" + struct.pack("<I", 24 + len(body)) + label.encode("ascii") + struct.pack("<iHHI", 0, 0, 0, 0) + body


def typed_group(label_bytes, group_type, records):
    body = b"".join(records)
    return b"GRUP" + struct.pack("<I", 24 + len(body)) + label_bytes + struct.pack("<iHHI", group_type, 0, 0, 0) + body


def container(base_id, edid, name):
    return record("CONT", SELF | base_id, b"".join([
        subrecord("EDID", zstring(edid)),
        subrecord("OBND", struct.pack("<6h", -40, -25, 0, 40, 25, 50)),
        subrecord("FULL", zstring(name)),
        subrecord("COCT", struct.pack("<I", 0)),
        subrecord("DATA", struct.pack("<Bf", 0, 0.0)),      # never respawns, weight 0
    ]))


def reference(ref_id, base_id, edid, x):
    return record("REFR", SELF | ref_id, b"".join([
        subrecord("EDID", zstring(edid + "Ref")),
        subrecord("NAME", struct.pack("<I", SELF | base_id)),
        subrecord("DATA", struct.pack("<6f", x, 0, 0, 0, 0, 0)),
    ]), flags=0x400)                                         # persistent, so it always exists


def cell_tree():
    cell = record("CELL", CELL_ID, b"".join([
        subrecord("EDID", zstring("TogetherTrade_Cell")),
        subrecord("FULL", zstring("Trading")),
        subrecord("DATA", struct.pack("<H", 0x0001)),       # interior
    ]))
    refs = [reference(ref, base, edid, i * 120.0) for i, (base, ref, edid, _) in enumerate(CHESTS)]
    obj = CELL_ID & 0xFFFFFF
    persistent = typed_group(struct.pack("<I", CELL_ID), 8, refs)
    children = typed_group(struct.pack("<I", CELL_ID), 6, [persistent])
    subblock = typed_group(struct.pack("<i", (obj // 10) % 10), 3, [cell, children])
    block = typed_group(struct.pack("<i", obj % 10), 2, [subblock])
    return typed_group(b"CELL", 0, [block])


def header(num_records):
    payload = subrecord("HEDR", struct.pack("<fII", 1.71, num_records, 0x807))
    payload += subrecord("CNAM", zstring("Eoinknd16"))
    payload += subrecord("SNAM", zstring("TogetherTrade: chests used for player trading"))
    for master in MASTERS:
        payload += subrecord("MAST", zstring(master)) + subrecord("DATA", b"\0" * 8)
    payload += subrecord("INTV", struct.pack("<I", 1))
    return record("TES4", 0, payload, flags=0x200)     # 0x200 = light (ESL)


def build():
    containers = group("CONT", [container(base, edid, name) for base, _, edid, name in CHESTS])
    # groups + records: CONT group, 3 CONT, CELL group, block, sub-block, CELL, children, persistent, 3 REFR
    return header(num_records=13) + containers + cell_tree()


if __name__ == "__main__":
    os.makedirs(os.path.dirname(os.path.abspath(sys.argv[1])), exist_ok=True)
    with open(sys.argv[1], "wb") as f:
        f.write(build())
