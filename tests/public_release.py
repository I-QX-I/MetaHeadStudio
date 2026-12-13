"""Verify the frozen public 3.5.50 distribution independently of any locally built DLL."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
from urllib.request import urlopen
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_head import check_manifest, read_one

TAG = "v1.00-3.5.50"
BASE = f"https://github.com/I-QX-I/MetaHeadStudio/releases/download/{TAG}/"
# Check the actual release list before trusting any asset names or executing any DLL.
SUMS = "88a7b62ce17613217f81cec44c8c81b1e5c866bdabb0fdac554e17282c1a6dfe"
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
    dlls = []
    packs = set()
    for name, path in packages.items():
        with ZipFile(path) as archive:
            names = archive.namelist()
            if archive.testzip() or len({n.casefold() for n in names}) != len(names):
                raise ValueError(f"Corrupt or ambiguous archive {name}")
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
