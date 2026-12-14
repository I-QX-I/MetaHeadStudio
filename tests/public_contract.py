"""Public documentation, author tools and source compatibility checks. No game files."""
import json
from pathlib import Path
import re
import sys
import tempfile
import unittest
from urllib.parse import unquote
from zipfile import ZipFile

import jsonschema
import yaml

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from check_head import MAX_MANIFEST, check_manifest, read_one
from protocol import KNOWN_PACK_FEATURES, load_json_strict


def read(name):
    return (ROOT / name).read_text(encoding="utf-8-sig")


def sample(**values):
    # A manifest fixture, with no claim about the presence of the referenced assets.
    return json.dumps({
        "schema": "metahead-pack/7", "pack_id": "river", "folder": "river", "gender": "female",
        "core_headparts": {
            "face_local_form_id": 1, "eyes_local_form_id": 2,
            "face_geometry_node": "Face", "eyes_geometry_node": "Eyes",
            "core_geometry_nodes": ["Face", "Eyes", "Shell", "Edge", "Ear", "Teeth", "Mouth"],
            "static_face_diffuse": "Color", "static_face_normal": "Normal", "static_eyes_diffuse": "Iris"
        },
        "resource_parts": [{"key": 1, "node": "Face", "kind": 0, "extra": [], "morph": True}],
        **values
    }).encode("utf-8")


class PublicContract(unittest.TestCase):
    def test_feature_parity(self):
        pack = load_json_strict(read("tools/schemas/metahead-pack-7.schema.json"))
        channels = load_json_strict(read("tools/schemas/metahead-channels-1.json"))
        jsonschema.Draft202012Validator.check_schema(pack)
        self.assertEqual(channels["pack_schema"], pack["properties"]["schema"]["const"])
        features = pack["properties"]["requires"]["properties"]["features"]
        self.assertSetEqual(set(features["items"]["enum"]), set(KNOWN_PACK_FEATURES))

    def test_boundaries(self):
        version = read("include/MetaHeadStudio/FrameworkVersion.txt").strip()
        good = sample(requires={"framework": version, "features": ["resource-parts"]}, author_notes={})
        self.assertEqual(check_manifest("river", b"\xef\xbb\xbf" + good)["pack_id"], "river")
        for bad in (b'{"x":0,"x":1}', b'{"a":"\\u0000"}', b'{"x": 1e9999}', b'{"a":"\xff"}',
                    b"[" * 65 + b"1" + b"]" * 65, b"0" * (MAX_MANIFEST + 1),
                    sample(requires={"framework": "9999.0.0"}), sample(requires={"unknown": True}),
                    sample(requires={"features": ["unknown"]}), sample(folder="other"),
                    sample(requires={"features": ["resource-parts", "resource-parts"]})):
            with self.subTest(case=bad[:80]), self.assertRaises(ValueError):
                check_manifest("river", bad)
        with self.assertRaises(ValueError):
            check_manifest("con", sample(folder="con", pack_id="con"))

    def test_zip_reader(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "中文 pack.zip"
            with ZipFile(path, "w") as archive:
                archive.writestr("SKSE/Plugins/MetaHeadPacks/river/pack.json", sample())
            self.assertEqual(check_manifest(*read_one(path))["pack_id"], "river")
            with ZipFile(path, "a") as archive:
                archive.writestr("SKSE/Plugins/MetaHeadPacks/second/pack.json", sample())
            with self.assertRaises(ValueError):
                read_one(path)

    def test_versions_and_downloads(self):
        version = read("include/MetaHeadStudio/FrameworkVersion.txt").strip()
        cpp = read("src/metahead-framework/framework_state.h")
        numbers = re.search(r"kFrameworkReleaseVersion\s*\{([\d,\s]+)\}", cpp)
        self.assertEqual(".".join(numbers[1].replace(" ", "").split(",")), version)
        release_tag = re.search(r'^TAG = "([^"]+)"', read("tests/public_release.py"), re.MULTILINE)[1]
        product = read("VERSION").strip()
        self.assertEqual(release_tag, f"v{product}")
        urls = []
        for page in ("README.md", "README.zh-CN.md"):
            body = read(page)
            self.assertIn("**" + version + "**", body)
            self.assertIn("**" + read("VERSION").strip() + "**", body)
            downloads = set(re.findall(r'/releases/download/[^")\s]+', body))
            self.assertTrue(any(f"MetaHeadStudio-{product}-Framework-{version}.zip" in link for link in downloads))
            self.assertTrue(any(f"MetaHeadStudio-{product}-{version}-DLL-only.zip" in link for link in downloads))
            self.assertIn(f"/releases/tag/{release_tag}", body)
            self.assertIn(f"/releases/download/{release_tag}/MetaHeadStudio-{product}-Developer-Kit-{version}.zip", downloads)
            for link in downloads:
                if "/converter-" not in link:
                    self.assertTrue(link.startswith(f"/releases/download/{release_tag}/"), link)
            urls.append(downloads)
        self.assertEqual(*urls)

    def test_local_links(self):
        for f in [*ROOT.glob("*.md"), *(ROOT / "docs").rglob("*.md"), *(ROOT / ".github").rglob("*.md")]:
            body = f.read_text(encoding="utf-8-sig")
            links = re.findall(r'\]\(([^)]+)\)', body) + re.findall(r'(?:href|src)="([^"]+)"', body)
            for url in links:
                if url.startswith(("https://", "http://", "#")):
                    continue
                path = (f.parent / unquote(url.split("#", 1)[0].strip("<>"))).resolve()
                self.assertTrue(path.is_relative_to(ROOT) and path.exists(), f"{f.name} -> {url}")
                self.assertEqual(path.name, unquote(url.split("#", 1)[0].strip("<>")).rstrip("/").split("/")[-1])

    def test_feedback_forms(self):
        forms = ROOT / ".github/ISSUE_TEMPLATE"
        names = set()
        for path in forms.glob("*.md"):
            front = path.read_text(encoding="utf-8").split("---", 2)[1]
            template = yaml.safe_load(front)
            self.assertTrue(template["name"] and template["about"])
            self.assertNotIn(template["name"], names)
            names.add(template["name"])
        for path in forms.glob("*.yml"):
            doc = yaml.safe_load(path.read_text(encoding="utf-8"))
            if path.stem == "config":
                self.assertTrue(doc["contact_links"])
                continue
            self.assertTrue(doc["name"] and doc["description"] and doc["body"])
            self.assertNotIn(doc["name"], names)
            names.add(doc["name"])
            ids = [row["id"] for row in doc["body"] if row["type"] != "markdown"]
            self.assertEqual(len(ids), len(set(ids)))
            self.assertTrue(any(row.get("validations", {}).get("required") for row in doc["body"]))


if __name__ == "__main__":
    unittest.main(verbosity=2)
