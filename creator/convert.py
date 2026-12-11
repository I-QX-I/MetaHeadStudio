"""Convert a completed DCC export into an independent Skyrim head pack."""
import argparse
import re
import tempfile
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED
import hashlib
import json
import os

MAPS = ("Head_Basecolor", "Head_Normal", "Head_SRMF", "Eyes_Color", "Eyes_Normal",
        "Eyelashes_Color", "Teeth_Color", "Teeth_Normal")

def check_standard(root):
    inventory = root / "standard-files.json"
    if not inventory.exists():
        if (root / "topology/collar-female.npz").exists():
            raise ValueError("Missing standard-files.json")
        return  # Legacy local data kit
    for name, digest in json.loads(inventory.read_text(encoding="utf8")).items():
        path = root / name
        if not path.resolve().is_relative_to(root.resolve()) or not path.is_file():
            raise ValueError(f"Missing standard file: {name}")
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Standard file failed verification: {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dcc", type=Path, help="DCC folder containing head.dna and Maps")
    parser.add_argument("archive", type=Path, help="New MO2 ZIP file")
    parser.add_argument("--id", required=True, help="Unique pack identifier")
    parser.add_argument("--prefix", required=True, help="Unique mesh prefix")
    parser.add_argument("--gender", required=True, choices=("male", "female"))
    parser.add_argument("--name", required=True)
    parser.add_argument("--author", required=True)
    parser.add_argument("--portrait", required=True, type=Path, help="Square portrait PNG")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]{1,39}", args.id) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{1,11}", args.prefix):
        parser.error("Use a 2–40 character lowercase ASCII pack ID and a 2–12 character ASCII node prefix.")
    if args.archive.suffix.lower() != ".zip" or args.archive.exists():
        parser.error("Choose a new .zip path")
    dcc = args.dcc.resolve()
    if not (dcc / "head.dna").is_file() or not (dcc / "Maps").is_dir():
        parser.error("Expected head.dna and Maps in the DCC directory")
    missing = [name + ".png" for name in MAPS if not (dcc / "Maps" / (name + ".png")).is_file()]
    if missing:
        parser.error("Missing DCC/Maps files: " + ", ".join(missing))
    if not args.portrait.is_file():
        parser.error("Portrait PNG not found")
    if not args.name.strip() or not args.author.strip():
        parser.error("Name and author must not be empty")
    print("[1/5] Checking inputs / 检查输入", flush=True)
    from environment import STANDARD, dna_compiler, PROJECT
    if not Path(os.environ.get("TEXCONV", PROJECT / "tools/vendor/texconv.exe")).is_file():
        parser.error("Missing texconv.exe. Extract the portable package or set TEXCONV.")
    if not dna_compiler().is_file() or not (STANDARD / "topology/dna-binding.npz").is_file():
        parser.error("Check METAHEAD_NATIVE_BIN and MHS_STANDARD as described in README.md")
    try:
        check_standard(STANDARD)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    import geometry, materials, sculpt, manifest, protocol
    import numpy as np
    from PIL import Image
    if protocol.is_windows_reserved(args.id):
        parser.error("Reserved Windows pack ID")
    with Image.open(args.portrait) as image:
        if image.width != image.height or image.format != "PNG":
            parser.error("Expected a square PNG portrait")
        portrait = np.asarray(image.convert("RGB").resize((512,512), Image.Resampling.LANCZOS))
    spec = dict(id=args.id, node_prefix=args.prefix, dcc=dcc.name, gender=args.gender,
                character=args.name, display_name_en=args.name, author=args.author, ear_tuck_degrees=11)
    with tempfile.TemporaryDirectory() as td:
        scratch = Path(td)
        out = scratch / "Data"
        print("[2/5] Converting head geometry / 转换头部几何", flush=True)
        source, origin = geometry.load_source(spec, dcc.parent, scratch)
        geo, collar = geometry.build_core(source, out, args.id, args.prefix, args.gender, ear_tuck_degrees=11)
        origin["ear_position"] = geo["ear_position"]
        print("[3/5] Processing textures / 处理贴图", flush=True)
        materials.build(spec, dcc.parent, out, geo)
        print("[4/5] Building expressions / 写入表情", flush=True)
        sculpt.write(out, args.id, args.prefix, args.gender, geo, collar, {}, scratch=scratch, origin=origin)
        manifest.emit(spec, out, prefit_hashes={})
        rt = out / "SKSE/Plugins/MetaHeadPacks" / args.id
        materials.write(rt/"preview_thumb.dds", materials.rgba(portrait), "color")
        print("[5/5] Validating and packing / 校验并打包", flush=True)
        protocol.verify_pack(out)
        files = sorted(p for p in out.rglob("*") if p.is_file())
        if not {".nif", ".tri", ".dds", ".json"} <= {p.suffix.lower() for p in files}:
            raise RuntimeError("Incomplete conversion")
        if any(p.suffix.lower() in {".dna", ".exe", ".dll", ".py"} for p in files):
            raise RuntimeError("Unexpected file in output")
        args.archive.parent.mkdir(parents=True, exist_ok=True)
        with ZipFile(args.archive, "x", compression=ZIP_DEFLATED) as z:
            for p in files:
                z.write(p, p.relative_to(out).as_posix())
        print(args.archive, len(files), "files")

if __name__ == "__main__":
    main()

