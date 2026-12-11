"""Canonical standard topology paths for MetaHead Studio 3.5.0 (V2 structured quad-ring neck)."""
from environment import STANDARD

NECK_V2_DIR = STANDARD / "topology/neck_v2"
HEAD_NPZ = NECK_V2_DIR / "head_v2.npz"
BINDS_NPZ = NECK_V2_DIR / "binds_v2.npz"
EYE_REGIONS_NPZ = NECK_V2_DIR / "eye_regions_v2.npz"
UV_FIELD_NPZ = NECK_V2_DIR / "uv-field-v2.npz"
FACE_LOOKUP_NPZ = NECK_V2_DIR / "face-lookup-v2.npz"
NECK_QUAT_BIN = NECK_V2_DIR / "neck-quaternion-v2.bin"
FACE_NIF = NECK_V2_DIR / "DCF85_MetaHead_v2.nif"
FACE_TRI = NECK_V2_DIR / "DCF85_MetaHead_v2.tri"

# Legacy V1 paths kept strictly for backward-compatible validation of existing pack/6 and pack/7 heads
LEGACY_HEAD_NPZ = STANDARD / "topology/head.npz"
LEGACY_BINDS_NPZ = STANDARD / "topology/binds.npz"
LEGACY_UV_FIELD_NPZ = STANDARD / "topology/uv-field.npz"
LEGACY_FACE_LOOKUP_NPZ = STANDARD / "materials/face-lookup.npz"
LEGACY_NECK_QUAT_BIN = STANDARD / "materials/neck-quaternion.bin"
LEGACY_FACE_NIF = STANDARD / "carrier/DiaoChanForkV106/DCF85_MetaHead.nif"


def carrier_for(nv: int | None = None):
    if nv == 22676 or not FACE_NIF.is_file():
        return LEGACY_FACE_NIF
    return FACE_NIF


def uv_field_for(neck_y_start: int | None = None):
    if neck_y_start == 1848 or not UV_FIELD_NPZ.is_file():
        return LEGACY_UV_FIELD_NPZ
    return UV_FIELD_NPZ


def face_lookup_for(neck_y_start: int | None = None):
    if neck_y_start == 1848 or not FACE_LOOKUP_NPZ.is_file():
        return LEGACY_FACE_LOOKUP_NPZ
    return FACE_LOOKUP_NPZ
