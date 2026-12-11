"""Locate the portable converter and the optional vendored Python 3.12 wheels."""
from pathlib import Path
import os
import sys

PROJECT = Path(__file__).resolve().parents[1]
# A portable installation always uses its own tested files.
if (PROJECT / "runtime/python314._pth").is_file():
    for key in ("MHS_STANDARD", "TEXCONV", "METAHEAD_NATIVE_BIN"):
        os.environ.pop(key, None)
STANDARD = Path(os.environ.get("MHS_STANDARD") or PROJECT / "assets/standard")

def native_tool(name):
    directory = os.environ.get("METAHEAD_NATIVE_BIN")
    return (Path(directory).resolve() if directory else PROJECT/"build/native/bin") / name


def dna_compiler():
    return native_tool("agy_dna_compiler.exe")

if sys.version_info[:2] == (3, 12):
    vendor = PROJECT / "tools/vendor/site-packages"
    if vendor.is_dir():
        sys.path.insert(0, str(vendor))
sys.path.insert(0, str(PROJECT / "tools/conversion"))
