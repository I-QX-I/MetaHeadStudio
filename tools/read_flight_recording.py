"""Summarize opt-in local recording samples per actor without mixing packs, actors or discontinuous frames."""
import argparse
import hashlib
import json
import math
from collections import Counter
from pathlib import Path


def checked_frames(record):
    if record.get("schema") != "metahead-flight-recorder/1":
        raise ValueError("Unrecognized flight recording")
    frames = record["frames"]
    if record.get("frame_count") != len(frames):
        raise ValueError("Incomplete recording")
    return frames


def inspect_frames(frames):
    actors = {}
    previous = {}
    studio = total = 0
    # Old recordings omit these fields. Missing observations are never
    # interpreted as "no player" or counted as a visibility problem.
    visibility=Counter()
    first_observation={}
    def observe(name, frame):
        visibility[name]+=1
        first_observation.setdefault(name,frame["f"])
    for frame in frames:
        total += 1
        studio += bool(frame["studio_open"])
        if "camera_ready" in frame and "body_present" in frame:
            observe("sampled",frame)
            if not frame["camera_ready"]:
                observe("camera_unavailable",frame)
            if not frame["body_present"]:
                observe("missing_body",frame)
            if frame.get("sprinting"):
                observe("sprinting",frame)
                if not frame["body_present"] or not frame["camera_ready"]:
                    observe("missing_body_or_camera_while_sprinting",frame)
            if not frame["studio_open"]:
                if frame.get("body_leased"):
                    observe("lease_outside_studio",frame)
                # First-person intentionally hides the third-person model.
                if (frame["camera_ready"] and frame.get("camera_state")==9 and
                        frame["body_present"] and frame.get("body_culled")):
                    observe("third_person_body_culled",frame)
            elif frame.get("preserve_camera") and frame.get("body_leased"):
                observe("lease_in_preserve_mode",frame)
        for actor in frame["actors"]:
            key = (actor["form_id"], actor["pack_id"], actor["sex"], actor["meta_enabled"])
            row = actors.setdefault(key, dict(actor=key[0], pack=key[1], sex=key[2], meta_enabled=key[3],
                frames=0, outfits=Counter(), collar_sources=Counter(), morph_sample_frames=0,
                neck_sample_frames=0, consecutive_bone_pairs=0, consecutive_collar_pairs=0,
                peak_head_chest_distance_step=None, peak_collar_local_step=None,
                peak_collar_neutral_to_fitted=None, peak_collar_draw_to_fitted=None))
            row["frames"] += 1
            row["outfits"][actor.get("worn_body", "")] += 1
            row["morph_sample_frames"] += "morphs" in actor
            if actor.get("collar_source"):
                row["collar_sources"][actor["collar_source"]] += 1
            samples = actor.get("neck_samples", [])
            row["neck_sample_frames"] += bool(samples)
            collar = {}
            def peak(name, value):
                if value is not None and math.isfinite(value):
                    row[name] = value if row[name] is None else max(row[name], value)
            for vertex, x, y, z, neutral_error, draw_error, region in samples:
                if region == 0:
                    collar[vertex] = (x, y, z)
                    peak("peak_collar_neutral_to_fitted", neutral_error)
                    peak("peak_collar_draw_to_fitted", draw_error)
            dist = actor.get("head_to_spn2_dist") if actor.get("head") and actor.get("spn2") else None
            last = previous.get(key)
            if last is not None and last[0] + 1 == frame["f"]:
                if dist is not None and last[1] is not None:
                    row["consecutive_bone_pairs"] += 1
                    peak("peak_head_chest_distance_step", abs(dist - last[1]))
                shared = collar.keys() & last[2].keys()
                if shared:
                    row["consecutive_collar_pairs"] += 1
                    peak("peak_collar_local_step", max(math.dist(collar[i], last[2][i]) for i in shared))
            previous[key] = (frame["f"], dist, collar)
    for row in actors.values():
        for key, value in row.items():
            if isinstance(value, float):
                row[key] = round(value, 5)
    result=dict(frames=total,studio_open_frames=studio,actors=list(actors.values()))
    if visibility:
        result["visibility"]={"counts":dict(visibility),"first_frame":first_observation}
    return result


def inspect(record):
    return {**inspect_frames(checked_frames(record)), "framework_version": record.get("framework_version")}


def inspect_file(path):
    if path.suffix.lower() != ".jsonl":
        raw = path.read_bytes()
        return {"sha256": hashlib.sha256(raw).hexdigest(), **inspect(json.loads(raw))}
    digest = hashlib.sha256()
    metadata = {"framework_version": None, "chunks": 0, "incomplete_last_chunk": False}
    def frames():
        with path.open("rb") as stream:
            for line in stream:
                digest.update(line)
                try:
                    record = json.loads(line)
                except (UnicodeDecodeError, json.JSONDecodeError):
                    if line.endswith(b"\n"):
                        raise
                    metadata["incomplete_last_chunk"] = True
                    break
                version = record.get("framework_version")
                if metadata["chunks"] and metadata["framework_version"] != version:
                    raise ValueError("Mixed framework versions in one recording")
                metadata["framework_version"] = version
                metadata["chunks"] += 1
                yield from checked_frames(record)
    result = inspect_frames(frames())
    return {**result, **metadata, "sha256": digest.hexdigest()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    results = []
    for path in args.files:
        results.append({"file": path.name, **inspect_file(path)})
    output = json.dumps(results, ensure_ascii=False, indent=2) + "\n"
    if args.out:
        args.out.write_text(output, encoding="utf8")
    else:
        print(output, end="")
