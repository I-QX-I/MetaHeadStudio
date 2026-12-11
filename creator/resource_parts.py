"""Independent resource head descriptors and the framework's fixed Skyrim carrier records."""
import re
import struct

import environment
import carrier_records as parts

SCHEMA = "metahead-pack/7"
CARRIER = "MetaHeadStudioParts.esp"
FIRST = 0x800
CAPACITY = 0x800
MAX_PACK_PARTS = 256
WINDOWS_RESERVED = frozenset({"con", "prn", "aux", "nul",
                              *(f"com{i}" for i in range(1, 10)),
                              *(f"lpt{i}" for i in range(1, 10))})


def is_windows_reserved(name):
    return isinstance(name, str) and name.lower() in WINDOWS_RESERVED


def _legacy_namespaces():
    source = environment.PROJECT / "include/MetaHeadStudio/LegacyNodeNamespaces.inc"
    rows = []
    for line in source.read_text("ascii").splitlines():
        match = re.fullmatch(r'\{"([a-z0-9_]+)", "([a-z0-9_-]+)"\},', line)
        if not match:
            raise ValueError(f"Invalid historical namespace entry: {line}")
        rows.append(match.groups())
    return tuple(rows)


LEGACY_NAMESPACES = _legacy_namespaces()


def foreign_namespace(node, pack_id):
    return next((owner for prefix, owner in LEGACY_NAMESPACES
                 if node.lower().startswith(prefix) and owner != pack_id), None)


def build_carrier(folder):
    rows = [dict(local_fid=i, edid=f"MHS_Reserved_{i:03X}", modl="", data=8, pnam=0)
            for i in range(FIRST, FIRST + CAPACITY)]
    return parts.build_esl_pack_esp(folder / CARRIER, "MetaHead Studio runtime carriers", rows)


def resource_records(manifest):
    """Adapt the source-of-truth resource definitions to the common asset graph verifier."""
    rows = manifest.get("resource_parts")
    if not isinstance(rows, list) or not 1 <= len(rows) <= MAX_PACK_PARTS:
        raise ValueError("Invalid resource part count")
    keys = set()
    names = set()
    children = set()
    for row in rows:
        if not isinstance(row,dict):
            raise ValueError("A resource part must be an object")
        key, node, kind = row.get("key"), row.get("node"), row.get("kind")
        extra = row.get("extra")
        if (type(key) is not int or not 1 <= key <= 0xffffff or key in keys
                or not isinstance(node, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,63}", node)
                or is_windows_reserved(node)
                or node.lower() in names or type(kind) is not int or not 0 <= kind <= 6
                or type(row.get("morph")) is not bool or not isinstance(extra, list)
                or any(type(k) is not int for k in extra) or len(set(extra)) != len(extra)):
            raise ValueError(f"Invalid or duplicate resource part {key!r} {node!r}")
        owner = foreign_namespace(node, manifest["pack_id"])
        if owner:
            raise ValueError(f"Shape {node} uses the historical namespace of {owner}")
        keys.add(key)
        names.add(node.lower())
        children.update(extra)
    if children - keys:
        raise ValueError("Unknown resource part child")
    records = {}
    for row in rows:
        key, node = row["key"], row["node"]
        path = f'MetaHeadPacks\\{manifest["pack_id"]}\\{node}'
        flags = (2 if manifest["gender"] == "male" else 4) | (8 if key in children else 0)
        fields = {"EDID": [(node+"\0").encode()], "MODL": [(path+".nif\0").encode()],
                  "DATA": [bytes([flags])], "PNAM": [struct.pack("<I",row["kind"])],
                  "HNAM": [struct.pack("<I",0x01000000|k) for k in row["extra"]],
                  "RNAM": [struct.pack("<I",0x000a803f)]}
        if row["morph"]:
            fields["NAM1"] = [(path+".tri\0").encode()]
        records[0x01000000|key] = (b"HDPT", 0, fields)
    return records
