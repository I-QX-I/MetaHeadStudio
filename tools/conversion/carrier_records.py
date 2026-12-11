"""Skyrim light plugin records for the shared head-part carrier."""
import struct
import hashlib
from pathlib import Path

def subrecord(tag: str, payload: bytes) -> bytes:
    assert len(tag) == 4
    return tag.encode("latin1") + struct.pack("<H", len(payload)) + payload

def record(tag: str, form_id: int, sub_bytes: bytes, flags: int = 0, version: int = 44) -> bytes:
    assert len(tag) == 4
    header = (
        tag.encode("latin1")
        + struct.pack("<IIIHHHH", len(sub_bytes), flags, form_id, 0, 0, version, 0)
    )
    return header + sub_bytes

def grup(label: str, children_bytes: bytes, gtype: int = 0) -> bytes:
    assert len(label) == 4
    total_size = 24 + len(children_bytes)
    header = (
        b"GRUP"
        + struct.pack("<I4sIIHH", total_size, label.encode("latin1"), gtype, 0, 0, 0)
    )
    return header + children_bytes

def cstr(text: str) -> bytes:
    return text.encode("utf-8") + b"\x00"

def build_esl_pack_esp(out_esp: Path, author_desc: str, hdpt_defs: list[dict]) -> dict:
    """
    Builds a pure, self-contained ESL-flagged (`TES4 flags = 0x00000200`) HeadPart `.esp`
    with ONLY `Skyrim.esm` as master (`MAST`), `RNAM = 0x000A803F` (`HeadPartsAllRacesMinusBeast`),
    and local FormIDs `0x01000800..0x01000FFF`.
    """
    rnam_humanoid = struct.pack("<I", 0x000A803F)
    # Emit ALL `kIsExtraPart` (`data & 0x08`) child records FIRST so `BGSHeadPart::Load` resolves `HNAM` on first pass!
    ordered_defs = sorted(hdpt_defs, key=lambda d: (0 if (int(d["data"]) & 0x08) != 0 else 1, int(d["local_fid"])))
    recs = []
    max_local = 0x800
    for hd in ordered_defs:
        fid_full = 0x01000000 | int(hd["local_fid"])
        max_local = max(max_local, int(hd["local_fid"]) + 1)
        subs = [
            subrecord("EDID", cstr(hd["edid"])),
            subrecord("FULL", cstr(hd.get("full", hd["edid"]))),
            subrecord("MODL", cstr(hd["modl"])),
            subrecord("DATA", bytes([int(hd["data"])])),
            subrecord("PNAM", struct.pack("<I", int(hd["pnam"]))),
        ]
        for hn in hd.get("hnam", []):
            subs.append(subrecord("HNAM", struct.pack("<I", 0x01000000 | int(hn))))
        if hd.get("tri"):
            subs.append(subrecord("NAM0", struct.pack("<I", 1)))
            subs.append(subrecord("NAM1", cstr(hd["tri"])))
        subs.append(subrecord("RNAM", rnam_humanoid))
        recs.append(record("HDPT", fid_full, b"".join(subs), flags=0, version=44))

    hedr = struct.pack("<fII", 1.7, len(recs), max_local)
    tes4_subs = b"".join([
        subrecord("HEDR", hedr),
        subrecord("CNAM", cstr("MetaHead Studio Standard Pack")),
        subrecord("DNAM", cstr(author_desc)),
        subrecord("MAST", cstr("Skyrim.esm")),
        subrecord("DATA", b"\x00" * 8),
    ])
    # ESL flag = 0x00000200 -> light plugin in FE slot!
    tes4 = record("TES4", 0x00000000, tes4_subs, flags=0x00000200, version=44)
    grup_hdpt = grup("HDPT", b"".join(recs))
    raw = tes4 + grup_hdpt
    out_esp.parent.mkdir(parents=True, exist_ok=True)
    out_esp.write_bytes(raw)
    return {
        "plugin": out_esp.name,
        "esl_flagged": True,
        "masters": ["Skyrim.esm"],
        "hdpt_count": len(recs),
        "sha256": hashlib.sha256(raw).hexdigest(),
    }
