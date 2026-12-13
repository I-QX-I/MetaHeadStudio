"""Check a resource pack /7 manifest or use the converter's full asset reader."""
import argparse
from pathlib import Path
import re
import sys
from zipfile import BadZipFile, ZipFile

import jsonschema
from lxml import etree

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "creator"))
from protocol import load_json_strict, require, verify_pack
from resource_parts import is_windows_reserved

MAX_MANIFEST = 4 * 1024 * 1024
MANIFEST = "SKSE/Plugins/MetaHeadPacks/*/pack.json"


def read_one(path):
    if path.is_dir():
        matches = list(path.glob(MANIFEST))
        require(len(matches) == 1, "Expected one " + MANIFEST + " below the supplied folder")
        return read_one(matches[0])
    if path.suffix.lower() == ".zip":
        with ZipFile(path) as archive:
            members = [item for item in archive.infolist()
                       if re.fullmatch(r"SKSE/Plugins/MetaHeadPacks/[^/]+/pack\.json",
                                       item.filename, re.IGNORECASE)]
            require(len(members) == 1, "Expected one " + MANIFEST + " at the ZIP root")
            member = members[0]
            require(member.file_size <= MAX_MANIFEST, "Manifest exceeds 4 MiB")
            with archive.open(member) as stream:
                return member.filename.split("/")[-2], stream.read(MAX_MANIFEST + 1)
    require(path.name.lower() == "pack.json", "Supply a pack ZIP, its unpacked root or pack.json")
    with path.open("rb") as stream:
        return path.parent.name, stream.read(MAX_MANIFEST + 1)


def check_manifest(folder, raw):
    require(len(raw) <= MAX_MANIFEST, "Manifest exceeds 4 MiB")
    obj = load_json_strict(raw.decode("utf-8-sig"))
    schema = load_json_strict((ROOT / "tools/schemas/metahead-pack-7.schema.json").read_text("utf8"))
    error = next(jsonschema.Draft202012Validator(schema).iter_errors(obj), None)
    if error is not None:
        raise ValueError(f"{error.json_path}: {error.message[:250]}")
    require(obj["pack_id"] == obj["folder"] == folder and not is_windows_reserved(folder),
            "pack_id, folder and the manifest parent directory must match a valid pack ID")
    required = obj.get("requires", {}).get("framework", "0.0.0")
    current = (ROOT / "include/MetaHeadStudio/FrameworkVersion.txt").read_text("ascii").strip()
    require(tuple(map(int, required.split("."))) <= tuple(map(int, current.split("."))),
            f"Pack requires framework {required}. This checkout targets {current}")
    return obj


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pack", type=Path, help="MO2 ZIP, its unpacked root or a pack.json inside its ID folder")
    parser.add_argument("--full", action="store_true", help="Also check the assets of one unpacked pack")
    parser.add_argument("--fsmp-schema", type=Path, help="Local hdtSMP64.xsd for physics XML in full mode")
    args = parser.parse_args()
    if args.full and not args.pack.is_dir():
        parser.error("--full needs an unpacked directory with SKSE and meshes at its root")
    if args.fsmp_schema and not args.full:
        parser.error("--fsmp-schema requires --full")
    try:
        obj = check_manifest(*read_one(args.pack))
        print(f"PASS manifest /7  {obj['pack_id']}  {obj.get('version', '')}")
        if args.full:
            report = verify_pack(args.pack, fsmp_schema=args.fsmp_schema)
            print(f"PASS assets  {report['headparts']} head parts, {report['dds_count']} textures, "
                  f"{len(report['physics_xml'])} physics files")
        else:
            print("Manifest only. Asset content and in-game behavior remain unchecked.")
    except (OSError, ValueError, TypeError, KeyError, IndexError, BadZipFile, etree.LxmlError, RuntimeError) as error:
        parser.exit(1, f"FAIL {error}\n")


if __name__ == "__main__":
    main()
