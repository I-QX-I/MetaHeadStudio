"""Exercise F10 records with and without actual vertex samples."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from read_flight_recording import inspect


def actor(fid, points=()):
    return dict(form_id=fid, pack_id="foreign", sex="male", meta_enabled=True,
                head={"ok": True}, spn2={"ok": True}, head_to_spn2_dist=3, neck_samples=points)


def frame(i, actors):
    return dict(f=i, studio_open=False, actors=actors)


if __name__ == "__main__":
    frames = [frame(0, [actor("1", [[7,1,2,3,0.2,0.4,0]]), actor("2")]),
              frame(1, [actor("1", [[7,4,6,3,0.1,0.9,0], [3,999,0,0,0,99,1]])]),
              frame(3, [actor("1", [[7,-300,0,0,None,None,0]])])]
    report = inspect(dict(schema="metahead-flight-recorder/1", frame_count=3, frames=frames))
    assert "visibility" not in report
    first, second = report["actors"]
    assert first["consecutive_collar_pairs"] == 1 and first["peak_collar_local_step"] == 5
    assert first["peak_collar_draw_to_fitted"] == 0.9 and first["peak_collar_neutral_to_fitted"] == 0.2
    assert second["peak_collar_local_step"] is None and first["morph_sample_frames"] == 0
    print("PASS: separate roles, missing samples, fixed collar vs free neck, discontinuous frames")
    history=[dict(frame(i,[]),camera_ready=True,camera_state=0,body_present=True,body_culled=True)
             for i in range(6)]
    history[1].update(camera_state=9,body_leased=True)
    history[2].update(camera_ready=False,body_present=False,sprinting=True)
    history[3].update(studio_open=True,camera_state=9,body_leased=True)
    history[4].update(studio_open=True,preserve_camera=True,body_leased=True)
    history[5].update(sprinting=True)
    observations=inspect(dict(schema="metahead-flight-recorder/1",frame_count=len(history),frames=history))["visibility"]
    counts=observations["counts"]
    assert counts==dict(sampled=6,third_person_body_culled=1,lease_outside_studio=1,camera_unavailable=1,
                        missing_body=1,sprinting=2,missing_body_or_camera_while_sprinting=1,lease_in_preserve_mode=1)
    assert observations["first_frame"]["camera_unavailable"]==2
    print("PASS: sprint, missing camera, third person culling, preserve mode and legacy recording")
