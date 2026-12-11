"""Build the actual skinned head parts from a character's DNA in Skyrim model units."""
from pathlib import Path
import json
import subprocess
from environment import STANDARD, dna_compiler
import numpy as np
import build_agy_m3_neck_and_sculpt_basis as mesh
import head_parts as parts
import nif_sections as nif
import metahead_compiler as dna
from face_partitions import bind_face_ear_visibility


def from_dna(dna_file, cache):
    cache.mkdir(parents=True, exist_ok=True)
    native = dna_compiler()
    if not native.is_file():
        raise FileNotFoundError("Build the native targets first with tools/build-native.ps1")
    subprocess.run([str(native), "--dna", str(dna_file), "--out-dir", str(cache)], check=True)
    with np.load(STANDARD / "topology/dna-binding.npz") as profile:
        result, shift = dna.load_compiled_dna_skyrim_meshes(cache, binding=profile)
    inventory = json.loads((cache/"inventory.json").read_text(encoding="utf8"))
    return result, {"dna_sha256":inventory["dna_sha256"], "rig_shift":shift,
                    "joints":inventory["joint_count"],"blend_channels":inventory["blend_channel_count"]}


def load_source(spec, source, scratch):
    meshes, origin = from_dna(source/spec["dcc"]/"head.dna",scratch/"dna")
    from head_frame import register
    origin["head_frame"] = register(meshes, spec["gender"])
    return meshes, origin


def solve_core(source, gender, neck_profile="standard", ear_tuck_degrees=0, ear_position_profile="authored"):
    male = gender == "male"
    scale = .868 if male else .960
    dz = .52 if male else 0
    body = parts.HIMBO_W100_NIF if male else parts.FEMALE_W100_NIF
    collar, inward, normals = parts.extract_ordered_26_collar_with_normals(body)
    if isinstance(neck_profile, str):
        from neck_contour import standard_surface
        if neck_profile != "standard":
            raise ValueError(f"Unknown neck surface profile: {neck_profile}")
        neck_profile = standard_surface(gender)
    with np.load(STANDARD/"topology/dna-binding.npz") as profile:
        geometry = parts.solve_welded_head_and_subparts_v2(source, profile["anchor_ids"], scale, collar,
                                                           inward, normals, dz_extra=dz,
                                                           lash_curl_boost=-.02 if male else .035, reference_gender=gender,
                                                           neck_profile=neck_profile, ear_tuck_degrees=ear_tuck_degrees,
                                                           ear_position_profile=ear_position_profile)
    return geometry, (collar,inward,normals)


def build_core(source, out, pack_id, prefix, gender, neck_profile="standard", ear_tuck_degrees=0, ear_position_profile="authored"):
    male = gender == "male"
    scale = .868 if male else .960
    geometry, collar_data = solve_core(source,gender,neck_profile,ear_tuck_degrees,ear_position_profile)
    mesh_dir = out/"meshes/MetaHeadPacks"/pack_id
    parts.build_pack_core_and_lash_nifs(pack_id, prefix, geometry, scale/.960, mesh_dir,
                                       prefix+"_Lash", lash_curl_boost=-.02 if male else .035)
    bind_face_ear_visibility(mesh_dir/(prefix+"_Face.nif"))
    scalp = STANDARD/"carrier/DiaoChanForkV129/DCF129_Scalp.nif"
    tex = "textures\\MetaHeadPacks\\" + pack_id + "\\"
    name = prefix+"_Scalp"
    nif.build_standalone_scalp_nif_and_tri(scalp, scalp.with_suffix(".tri"), mesh_dir/(name+".nif"),
                                           mesh_dir/(name+".tri"), name+"_Root", name, geometry["scalp"],
                                           tex+"ScalpDiffuse.dds", tex+"ScalpNormal.dds",
                                           (.16,.12,.09), scale/.960)
    from face_contact import build as build_face_contact
    build_face_contact(out,pack_id,prefix)
    return geometry, collar_data
