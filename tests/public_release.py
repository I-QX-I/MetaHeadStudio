"""Verify the frozen public 1.01 distribution independently of any locally built DLL."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
from urllib.request import urlopen
from xml.etree import ElementTree as ET
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_head import check_manifest, read_one

TAG = "v1.01"
PRODUCT = (ROOT / "VERSION").read_text(encoding="ascii").strip()
FRAMEWORK = (ROOT / "include/MetaHeadStudio/FrameworkVersion.txt").read_text(encoding="ascii").strip()
FULL = f"MetaHeadStudio-{PRODUCT}-Framework-{FRAMEWORK}.zip"
KIT = f"MetaHeadStudio-{PRODUCT}-Developer-Kit-{FRAMEWORK}.zip"
OVERLAY = f"MetaHeadStudio-{PRODUCT}-{FRAMEWORK}-DLL-only.zip"
BASE = f"https://github.com/I-QX-I/MetaHeadStudio/releases/download/{TAG}/"
# Check the actual release list before trusting any asset names or executing any DLL.
SUMS = "7a911873e50800c49502237d5bd529fb55bc4af7617fd88966387f90ef65bc66"
DLL = "SKSE/Plugins/MetaHeadFramework.dll"


def obtain(folder, name, digest, download):
    path = folder / name
    if download:
        for attempt in range(3):
            try:
                with urlopen(BASE + name, timeout=60) as response, path.open("wb") as target:
                    while chunk := response.read(1024 * 1024):
                        target.write(chunk)
                break
            except OSError:
                if attempt == 2:
                    raise
                time.sleep(2 ** attempt)
    with path.open("rb") as source:
        actual = sha256()
        while chunk := source.read(1024 * 1024):
            actual.update(chunk)
    if actual.hexdigest() != digest:
        raise ValueError(f"SHA-256 mismatch for {name}")
    print("Verified", name, flush=True)
    return path


def verify(folder, download, client, scratch):
    sums = obtain(folder, "SHA256SUMS.txt", SUMS, download)
    packages = {}
    for entry in sums.read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([a-f0-9]{64})  ([a-zA-Z0-9._-]+\.zip)", entry)
        if not match or match[2] in packages:
            raise ValueError("Invalid asset list")
        packages[match[2]] = obtain(folder, match[2], match[1], download)
    if TAG != "v" + PRODUCT or not {FULL, OVERLAY, KIT}.issubset(packages):
        raise ValueError("Product tag or required Studio packages do not match")
    dlls = []
    packs = set()
    for name, path in packages.items():
        with ZipFile(path) as archive:
            names = archive.namelist()
            if archive.testzip() or len({n.casefold() for n in names}) != len(names):
                raise ValueError(f"Corrupt or ambiguous archive {name}")
            if name == FULL:
                info = ET.fromstring(archive.read("fomod/info.xml"))
                config = ET.fromstring(archive.read("fomod/ModuleConfig.xml"))
                title = "MetaHead Studio " + PRODUCT
                if (info.findtext("Version") != PRODUCT or info.findtext("Name") != title
                        or config.findtext("moduleName") != title):
                    raise ValueError("MO2 installer lists the wrong product version")
                if f"docs/MetaHeadStudio/Studio-{FRAMEWORK}.md" not in names:
                    raise ValueError("Missing current game guide")
            if name == OVERLAY and names != [DLL]:
                raise ValueError("Upgrade package must contain only the framework DLL")
            if name == KIT:
                required = {
                    "VERSION", "include/MetaHeadStudio/FrameworkVersion.txt",
                    "creator/protocol.py", "tools/check_head.py", "requirements-dev.txt",
                    "include/MetaHeadStudio/API.h", "examples/sdk/studio_inspector.cpp",
                    "tests/public/CMakeLists.txt", "tests/extension_client.c", "tests/extension_client_cpp.cpp",
                    "src/agy-dna-compiler/agy_dna_compiler.cpp", "src/common/sha256.h",
                    "build/native/bin/agy_dna_compiler.exe", "docs/Extensions-v4.md", "docs/Validation.md",
                }
                missing = sorted(required.difference(names))
                if missing:
                    raise ValueError(f"Incomplete developer kit: {missing}")
                version = archive.read("include/MetaHeadStudio/FrameworkVersion.txt").decode("ascii").strip()
                if (version != FRAMEWORK or archive.read("VERSION").decode("ascii").strip() != PRODUCT
                        or b"MHS_ABI_V4" not in archive.read("include/MetaHeadStudio/API.h")):
                    raise ValueError("Developer kit does not match the framework or API version")
            if DLL in names:
                dlls.append(archive.read(DLL))
            if name.startswith("MetaHead-"):
                manifest = check_manifest(*read_one(path))
                packs.add((manifest["pack_id"], manifest["version"]))
            if name.startswith("Optional-") and names != ["SKSE/Plugins/MetaHeadStudioCompatibility.ini"]:
                raise ValueError(f"Unexpected overlay contents in {name}")
    if packs != {("diao-chan", "1.0.11"), ("default-male", "1.0.14")}:
        raise ValueError("Pack versions do not match the release")
    if len(dlls) != 2 or dlls[0] != dlls[1]:
        raise ValueError("The full framework and DLL overlay differ")
    if ("MetaHead Studio " + PRODUCT).encode() not in dlls[0] or b"NoWndProc-T1" in dlls[0]:
        raise ValueError("Wrong product or test DLL in the public release")
    # Guard the regression in the shipped binary, including linked dependencies.
    for export in (b"SetWindowLongPtrA", b"SetWindowLongPtrW", b"SetWindowSubclass"):
        if export + b"\x00" in dlls[0]:
            raise ValueError(f"Unexpected window subclassing API {export!r}")
    target = scratch / "MetaHeadFramework.dll"
    target.write_bytes(dlls[0])
    subprocess.run([sys.executable, ROOT / "tests/extension_abi.py", target], check=True)
    subprocess.run([client.resolve(strict=True), target], check=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    source = cli.add_mutually_exclusive_group(required=True)
    source.add_argument("--download", action="store_true", help="Download the pinned public assets")
    source.add_argument("--assets", type=Path, help="Local copy of the complete public release")
    cli.add_argument("--client", type=Path, required=True, help="Built sdk_client_acceptance.exe")
    args = cli.parse_args()
    with tempfile.TemporaryDirectory() as work:
        scratch = Path(work).resolve()
        verify(args.assets or scratch, args.download, args.client, scratch)
