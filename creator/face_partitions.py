"""Keep ear triangles belonging to the face visible under Skyrim's ear-slot equipment."""
from pathlib import Path
import struct

from nif_skin_layout_v15 import layout


def face_partition_rows(data, skin):
    if skin["type"] != "BSDismemberSkinInstance":
        return []
    start = skin["offset"] + 16 + 4 * len(skin["bones"])
    count, = struct.unpack_from("<I", data, start)
    if start + 4 + 4 * count != skin["offset"] + skin["size"]:
        raise ValueError("Invalid BSDismemberSkinInstance body-part table")
    return [(start + 6 + 4*i, struct.unpack_from("<H",data,start+6+4*i)[0]) for i in range(count)]


def bind_face_ear_visibility(face: Path):
    # Keep all bone palettes, partition triangle data, skin weights, vertex IDs
    # and facial morphs. Only the equipment visibility group changes.
    data = bytearray(face.read_bytes())
    changed = False
    for skin in layout(face)["blocks"]:
        rows = face_partition_rows(data, skin)
        slots = {slot for _,slot in rows}
        face_slot = 130 if 130 in slots else 30 if 30 in slots else None
        if face_slot is None:
            continue
        for offset,slot in rows:
            if slot in (43,143):
                struct.pack_into("<H",data,offset,face_slot)
                changed = True
    if changed:
        face.write_bytes(data)
