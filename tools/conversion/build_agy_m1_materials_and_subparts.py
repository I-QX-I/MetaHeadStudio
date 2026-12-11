"""MetaHead Studio authoring kernels, adapted from the project production sources."""
from __future__ import annotations
from pathlib import Path
import hashlib
import io
import shutil
import tempfile
import struct
import subprocess
import numpy as np
from PIL import Image
from nif_skin_layout_v15 import layout as nif_layout

PROJECT = Path(__file__).resolve().parents[2]
KIT = Path(__import__("os").environ.get("MHS_STANDARD",PROJECT / "assets/standard"))
TEXCONV = Path(__import__("os").environ.get("TEXCONV",PROJECT / "tools/vendor/texconv.exe"))


def sha256_file(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def srgb_to_linear(u8_or_f: np.ndarray) -> np.ndarray:
    x = np.asarray(u8_or_f, dtype=np.float32)
    if x.dtype != np.float32 or x.max() > 1.001:
        x = x / 255.0
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, np.power((x + 0.055) / 1.055, 2.4))


def linear_to_srgb_u8(lin: np.ndarray) -> np.ndarray:
    y = np.clip(lin, 0.0, 1.0)
    s = np.where(y <= 0.0031308, y * 12.92, 1.055 * np.power(np.maximum(y, 1e-12), 1.0 / 2.4) - 0.055)
    return np.rint(np.clip(s, 0.0, 1.0) * 255.0).astype(np.uint8)


def reduce_box(a: np.ndarray) -> np.ndarray:
    h, w = a.shape[:2]
    assert h % 2 == 0 and w % 2 == 0
    return a.reshape(h // 2, 2, w // 2, 2, *a.shape[2:]).mean(axis=(1, 3))


def write_rgba8_dds(path: Path, levels: list[np.ndarray]) -> None:
    """Write an uncompressed DX10 DXGI_FORMAT_R8G8B8A8_UNORM (28) DDS with explicit mip levels."""
    h, w = levels[0].shape[:2]
    assert h > 0 and w > 0
    hdr = bytearray(148)
    hdr[:4] = b"DDS "
    struct.pack_into("<I", hdr, 4, 124)
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | (0x20000 if len(levels) > 1 else 0) | 0x8
    struct.pack_into("<I", hdr, 8, flags)
    struct.pack_into("<II", hdr, 12, h, w)
    struct.pack_into("<I", hdr, 20, w * 4)
    struct.pack_into("<I", hdr, 28, len(levels))
    struct.pack_into("<II", hdr, 76, 32, 4)
    hdr[84:88] = b"DX10"
    caps1 = 0x1000 | (0x400008 if len(levels) > 1 else 0)
    struct.pack_into("<I", hdr, 108, caps1)
    struct.pack_into("<IIIII", hdr, 128, 28, 3, 0, 1, 0)
    payload = []
    cw, ch = w, h
    for im in levels:
        assert im.dtype == np.uint8 and im.shape == (ch, cw, 4), (im.shape, ch, cw)
        payload.append(im.tobytes())
        cw = max(1, cw // 2)
        ch = max(1, ch // 2)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(hdr) + b"".join(payload))


def decode_dds_2d(path: Path) -> tuple[dict, list[np.ndarray]]:
    """Decode all mip levels of a 2D DX10 RGBA8 (28) or BC7_UNORM (98) DDS."""
    raw = path.read_bytes()
    assert raw[:4] == b"DDS "
    h, w = struct.unpack_from("<II", raw, 12)
    count = struct.unpack_from("<I", raw, 28)[0] or 1
    fourcc = raw[84:88]
    assert fourcc == b"DX10", f"Expected DX10 DDS for {path}, got {fourcc}"
    fmt, dim, misc, arr_sz, misc2 = struct.unpack_from("<IIIII", raw, 128)
    meta = {"width": w, "height": h, "mips": count, "dxgi_format": fmt, "dimension": dim, "array_size": arr_sz, "bytes": len(raw)}
    offset = 148
    levels = []
    cw, ch = w, h
    for _ in range(count):
        if fmt in (28, 29):
            sz = cw * ch * 4
            im = np.frombuffer(raw, dtype=np.uint8, count=sz, offset=offset).reshape(ch, cw, 4).copy()
        elif fmt in (98, 99):
            sz = max(1, (cw + 3) // 4) * max(1, (ch + 3) // 4) * 16
            hdr = bytearray(raw[:148])
            struct.pack_into("<II", hdr, 12, ch, cw)
            struct.pack_into("<I", hdr, 20, sz)
            struct.pack_into("<I", hdr, 28, 1)
            struct.pack_into("<I", hdr, 108, 0x1000)
            im = np.asarray(Image.open(io.BytesIO(bytes(hdr) + raw[offset : offset + sz])).convert("RGBA"))
        else:
            raise ValueError(f"Unsupported DXGI format {fmt} in {path}")
        levels.append(im)
        offset += sz
        cw = max(1, cw // 2)
        ch = max(1, ch // 2)
    assert offset == len(raw), f"Trailing bytes in {path}: {offset} != {len(raw)}"
    return meta, levels


def compress_bc7_from_levels(levels: list[np.ndarray], out_dds: Path, alpha_weight: float = 1.0) -> dict:
    """Write explicit RGBA8 mip chain and compress to DXGI_FORMAT_BC7_UNORM (dxgi=98) preserving exact mip count."""
    tmp = tempfile.TemporaryDirectory(prefix="metahead-texture-")
    tmp_dir = Path(tmp.name)
    src_rgba = tmp_dir / f"{out_dds.stem}_rgba.dds"
    write_rgba8_dds(src_rgba, levels)
    args = [
        str(TEXCONV),
        "-nologo",
        "-y",
        "-f",
        "BC7_UNORM",
        "-m",
        str(len(levels)),
    ]
    if alpha_weight != 1.0:
        args += ["-aw", str(alpha_weight)]
    args += ["-o", str(tmp_dir), str(src_rgba)]
    r = subprocess.run(args, capture_output=True, text=True, errors="replace", timeout=240)
    built = tmp_dir / src_rgba.name
    if r.returncode != 0 or not built.exists():
        raise RuntimeError(f"texconv failed for {out_dds}: rc={r.returncode}\n{r.stdout}\n{r.stderr}")
    out_dds.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, out_dds)
    meta, dec = decode_dds_2d(out_dds)
    assert meta["dxgi_format"] == 98, f"CRITICAL: {out_dds} must be BC7_UNORM (98), got {meta['dxgi_format']}"
    assert meta["mips"] == len(levels), f"Expected {len(levels)} mips in {out_dds}, got {meta['mips']}"
    tmp.cleanup()
    return {"meta": meta, "decoded": dec}


def patch_nif_materials(
    src_nif: Path,
    dst_nif: Path,
    shape_patches: dict[str, dict],
) -> dict:
    """
    Surgically patch ONLY `BSLightingShaderProperty` (`spec_strength`) and `BSShaderTextureSet` slot strings
    for named shapes in an SSE 20.2.0.7 / 12 / 100 NIF.
    Recomputes block sizes in the NIF header and asserts 100.000% byte-identity of ALL other blocks!
    """
    raw = src_nif.read_bytes()
    info = nif_layout(src_nif)

    # Walk header explicitly to capture exact byte slices before blocks, block size table offset, and footer
    nl = raw.index(b"\n") + 1
    at = nl
    version, endian, user, count, bs = struct.unpack_from("<IBIII", raw, at)
    assert (version, endian, user, bs) == (0x14020007, 1, 12, 100)
    at += 17
    for _ in range(3):
        ln = raw[at]
        at += 1 + ln
    ntypes = struct.unpack_from("<H", raw, at)[0]
    at += 2
    for _ in range(ntypes):
        ln = struct.unpack_from("<I", raw, at)[0]
        at += 4 + ln
    at += 2 * count  # type indices
    sizes_table_offset = at
    orig_sizes = list(struct.unpack_from(f"<{count}I", raw, sizes_table_offset))
    at += 4 * count
    ns, _ = struct.unpack_from("<II", raw, at)
    at += 8
    for _ in range(ns):
        ln = struct.unpack_from("<I", raw, at)[0]
        at += 4 + ln
    ngroups = struct.unpack_from("<I", raw, at)[0]
    at += 4 + 4 * ngroups
    blocks_start_offset = at

    block_bytes = [raw[b["offset"] : b["offset"] + b["size"]] for b in info["blocks"]]
    footer_bytes = raw[info["blocks"][-1]["offset"] + info["blocks"][-1]["size"] :]

    # Map BSDynamicTriShape / BSTriShape name -> (shader_block_id, texset_block_id)
    shape_map = {}
    for b in info["blocks"]:
        if b["type"] in ("BSDynamicTriShape", "BSTriShape"):
            braw = block_bytes[b["id"]]
            nm_idx = struct.unpack_from("<i", braw, 0)[0]
            nm = info["strings"][nm_idx] if 0 <= nm_idx < len(info["strings"]) else ""
            num_extra = struct.unpack_from("<I", braw, 4)[0]
            # Wait: in SSE BSDynamicTriShape:
            # name(4) + num_extra(4) + extra(4*num_extra) + controller(4) + flags(4) + trans(12) + rot(36) + scale(4)
            # + collision_ref(4) + bound_center(12) + bound_rad(4) + skin_ref(4) + shader_ref(4) + alpha_ref(4)!
            off_refs = 8 + 4 * num_extra + 4 + 4 + 12 + 36 + 4 + 4 + 16
            skin_ref, shader_ref, alpha_ref = struct.unpack_from("<iii", braw, off_refs)
            assert 0 <= shader_ref < count and info["blocks"][shader_ref]["type"] == "BSLightingShaderProperty"
            sraw = block_bytes[shader_ref]
            s_extra = struct.unpack_from("<I", sraw, 8)[0]
            texset_ref = struct.unpack_from("<i", sraw, 40 + 4 * s_extra)[0]
            assert 0 <= texset_ref < count and info["blocks"][texset_ref]["type"] == "BSShaderTextureSet"
            shape_map[nm] = (shader_ref, texset_ref)

    modified_blocks = set()
    applied = {}
    for sname, spec in shape_patches.items():
        if sname not in shape_map:
            continue
        sh_id, ts_id = shape_map[sname]
        if any(k in spec for k in ("spec_strength", "eye_cubemap_scale", "eye_reflect_centers")):
            sba = bytearray(block_bytes[sh_id])
            sh_type = struct.unpack_from("<I", sba, 0)[0]
            s_extra = struct.unpack_from("<I", sba, 8)[0]
            assert s_extra == 0
            if "spec_strength" in spec:
                struct.pack_into("<f", sba, 88, float(spec["spec_strength"]))
            if "eye_cubemap_scale" in spec and sh_type == 16 and len(sba) >= 104:
                struct.pack_into("<f", sba, 100, float(spec["eye_cubemap_scale"]))
            if "eye_reflect_centers" in spec and sh_type == 16 and len(sba) >= 128:
                struct.pack_into("<6f", sba, 104, *[float(v) for v in spec["eye_reflect_centers"]])
            block_bytes[sh_id] = bytes(sba)
            modified_blocks.add(sh_id)
        if "slots" in spec:
            ts_raw = block_bytes[ts_id]
            ntex = struct.unpack_from("<I", ts_raw, 0)[0]
            pos = 4
            slots = []
            for _ in range(ntex):
                ln = struct.unpack_from("<I", ts_raw, pos)[0]
                slots.append(ts_raw[pos + 4 : pos + 4 + ln].decode("utf8"))
                pos += 4 + ln
            assert pos == len(ts_raw)
            for idx_s, new_path in spec["slots"].items():
                slots[int(idx_s)] = new_path
            out_ts = [struct.pack("<I", ntex)]
            for s in slots:
                sb = s.encode("utf8")
                out_ts.append(struct.pack("<I", len(sb)) + sb)
            block_bytes[ts_id] = b"".join(out_ts)
            modified_blocks.add(ts_id)
        applied[sname] = {"shader_block": sh_id, "texset_block": ts_id}

    assert len(applied) > 0, f"No matching shapes patched in {src_nif}"

    # Rebuild header with updated block sizes
    new_sizes = [len(b) for b in block_bytes]
    header_ba = bytearray(raw[:blocks_start_offset])
    struct.pack_into(f"<{count}I", header_ba, sizes_table_offset, *new_sizes)
    out_bytes = bytes(header_ba) + b"".join(block_bytes) + footer_bytes

    dst_nif.parent.mkdir(parents=True, exist_ok=True)
    dst_nif.write_bytes(out_bytes)

    # Re-parse with independent nif_skin_layout_v15 and assert 100% byte-identity of ALL non-shader/texset blocks!
    new_info = nif_layout(dst_nif)
    assert len(new_info["blocks"]) == len(info["blocks"])
    unchanged_verified = 0
    for b_old, b_new in zip(info["blocks"], new_info["blocks"]):
        assert b_old["type"] == b_new["type"]
        if b_old["id"] not in modified_blocks:
            old_slice = raw[b_old["offset"] : b_old["offset"] + b_old["size"]]
            new_slice = out_bytes[b_new["offset"] : b_new["offset"] + b_new["size"]]
            assert old_slice == new_slice, f"Block {b_old['id']} ({b_old['type']}) mutated unexpectedly!"
            unchanged_verified += 1

    return {
        "file": dst_nif.name,
        "sha256": sha256_file(dst_nif),
        "total_blocks": count,
        "modified_shader_texset_blocks": sorted(modified_blocks),
        "unchanged_geometry_skin_blocks_byte_identical": unchanged_verified,
        "patched_shapes": applied,
    }

