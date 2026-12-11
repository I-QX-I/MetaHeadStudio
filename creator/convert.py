"""Convert a completed DCC export into an independent Skyrim head pack."""
import argparse
import re
import tempfile
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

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
    from environment import STANDARD, dna_compiler
    if not dna_compiler().is_file() or not (STANDARD / "topology/dna-binding.npz").is_file():
        parser.error("Check METAHEAD_NATIVE_BIN and MHS_STANDARD as described in README.md")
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
        source, origin = geometry.load_source(spec, dcc.parent, scratch)
        geo, collar = geometry.build_core(source, out, args.id, args.prefix, args.gender, ear_tuck_degrees=11)
        origin["ear_position"] = geo["ear_position"]
        materials.build(spec, dcc.parent, out, geo)
        sculpt.write(out, args.id, args.prefix, args.gender, geo, collar, {}, scratch=scratch, origin=origin)
        manifest.emit(spec, out, prefit_hashes={})
        rt = out / "SKSE/Plugins/MetaHeadPacks" / args.id
        materials.write(rt/"preview_thumb.dds", materials.rgba(portrait), "color")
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

