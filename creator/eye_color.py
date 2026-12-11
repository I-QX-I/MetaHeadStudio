from pathlib import Path
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter
import math

def srgb_to_linear(x: np.ndarray) -> np.ndarray:
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, np.power((x + 0.055) / 1.055, 2.4))

def linear_to_srgb(x: np.ndarray) -> np.ndarray:
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(np.maximum(x, 1e-12), 1.0 / 2.4) - 0.055)

def smoothstep(e0: float | np.ndarray, e1: float | np.ndarray, x: np.ndarray) -> np.ndarray:
    t = np.clip((x - e0) / np.maximum(e1 - e0, 1e-8), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)

def auto_detect_eye_profile(raw_eyes_png: Path, pack_id: str) -> dict:
    """Calibrated natural-bright human iris color analyzer for turnkey `--dcc-dir` users."""
    arr = np.asarray(Image.open(raw_eyes_png).convert("RGB"), dtype=np.float32)
    yy, xx = np.mgrid[0:arr.shape[0], 0:arr.shape[1]].astype(np.float32)
    cx, cy = arr.shape[1] * 0.5, arr.shape[0] * 0.5
    scale = arr.shape[0] / 2048.0
    r = np.hypot(xx - cx, yy - cy) / max(scale, 1e-4)
    mid_m = (r >= 165.0) & (r <= 255.0)
    col_m = (r >= 120.0) & (r < 165.0)
    out_m = (r > 255.0) & (r <= 300.0)
    c_mid = np.clip(np.median(arr[mid_m], axis=0) * 1.16, 52.0, 158.0)
    c_col = np.clip(np.median(arr[col_m], axis=0) * 1.28, 68.0, 174.0)
    c_out = np.clip(np.median(arr[out_m], axis=0) * 0.86, 36.0, 130.0)
    c_lim = np.clip(c_out * 0.30, 12.0, 42.0)
    seed = sum(ord(ch) for ch in pack_id) + 101
    return {
        "sclera_exposure_scale": 0.38,
        "sclera_ivory_srgb": [238.0, 232.0, 226.0],
        "iris_exposure_scale": 0.90,
        "iris_outer_srgb": [round(float(v), 1) for v in c_out],
        "iris_mid_srgb": [round(float(v), 1) for v in c_mid],
        "iris_collarette_srgb": [round(float(v), 1) for v in c_col],
        "iris_limbus_srgb": [round(float(v), 1) for v in c_lim],
        "pupil_radius_px": 100.0,
        "collarette_radius_px": 184.0,
        "iris_radius_px": 348.0,
        "seed": seed,
    }

def build_photoreal_eye_color(raw_eyes_png: Path, eye_cfg: dict) -> np.ndarray:
    """
    Bake direction-independent scleral tissue, capillaries and iris pigment in a 2048-square RGBA image.
    The seated shell supplies lid contact and the eye shader handles reflections and directional light.
    """
    src_srgb = np.asarray(Image.open(raw_eyes_png).convert("RGB"), dtype=np.float32) / 255.0
    if src_srgb.shape[0] != 2048 or src_srgb.shape[1] != 2048:
        src_srgb = np.asarray(Image.open(raw_eyes_png).convert("RGB").resize((2048, 2048), Image.Resampling.BILINEAR), dtype=np.float32) / 255.0

    yy, xx = np.mgrid[0:2048, 0:2048].astype(np.float32)
    dx = xx - 1024.0
    dy = yy - 1024.0
    r = np.hypot(dx, dy)
    theta = np.arctan2(dy, dx)

    r_pupil = float(eye_cfg.get("pupil_radius_px", 100.0))
    r_collarette = float(eye_cfg.get("collarette_radius_px", 184.0))
    r_iris = float(eye_cfg.get("iris_radius_px", 348.0))

    sclera_exp = float(eye_cfg.get("sclera_exposure_scale", 0.45))
    src_lin_raw = srgb_to_linear(src_srgb)
    src_lin = src_lin_raw * sclera_exp
    vessel_detail = src_lin - gaussian_filter(src_lin, sigma=(18.0, 18.0, 0.0))

    # Clean, clear warm pearl-ivory sclera center transitioning softly to rose-ivory toward canthus/fornix
    ivory_base_srgb = np.array(eye_cfg.get("sclera_ivory_srgb", [238.0, 232.0, 226.0]), dtype=np.float32) / 255.0
    outer_pink_srgb = np.array([214.0, 174.0, 165.0], dtype=np.float32) / 255.0
    canthus_deep_srgb = np.array([186.0, 132.0, 124.0], dtype=np.float32) / 255.0
    ivory_lin = srgb_to_linear(ivory_base_srgb) * sclera_exp
    pink_lin = srgb_to_linear(outer_pink_srgb) * (sclera_exp * 0.90)
    canthus_lin = srgb_to_linear(canthus_deep_srgb) * (sclera_exp * 0.84)

    w_periph = smoothstep(r_iris + 55.0, r_iris + 390.0, r)[:, :, None]
    w_canthus = (smoothstep(430.0, 720.0, np.abs(dx)) * (0.40 + 0.60 * np.exp(-((dy / 220.0) ** 2))))[:, :, None]
    sclera_lin = ivory_lin[None, None, :] * (1.0 - 0.48 * w_periph) + pink_lin[None, None, :] * (0.48 * w_periph)
    sclera_lin = sclera_lin * (1.0 - 0.36 * w_canthus) + canthus_lin[None, None, :] * (0.36 * w_canthus)
    sclera_lin = sclera_lin + 0.20 * vessel_detail * smoothstep(r_iris + 30.0, r_iris + 170.0, r)[:, :, None]

    # Ultra-clean, subtle organic moist conjunctival micro-variation (`±2.2%` — keeps sclera clear & alive, NEVER muddy!)
    rng_s = np.random.default_rng(int(eye_cfg.get("seed", 108)) + 9001)
    turb_b = gaussian_filter(rng_s.normal(0.0, 1.0, (512, 512)).astype(np.float32), sigma=2.4)
    turb_b /= max(float(np.std(turb_b)), 1e-5)
    turb_full = np.repeat(np.repeat(turb_b, 4, axis=0), 4, axis=1)
    sclera_lin *= (1.0 + 0.022 * turb_full)[:, :, None]

    # Delicate physiological outer-zone capillaries (clean & restrained around the limbus so gaze looks fresh and clear!)
    n_vang = 1024
    vang = np.linspace(-math.pi, math.pi, n_vang, endpoint=False)
    v_prof1 = np.zeros(n_vang, dtype=np.float32)
    v_prof2 = np.zeros(n_vang, dtype=np.float32)
    for vf in range(18, 64):
        v_prof1 += float(rng_s.normal(0.0, 1.0)) * np.cos(vf * vang + float(rng_s.uniform(0.0, 2.0 * math.pi)))
    for vf in range(68, 165):
        v_prof2 += float(rng_s.normal(0.0, 1.0)) * np.cos(vf * vang + float(rng_s.uniform(0.0, 2.0 * math.pi)))
    v_prof1 /= max(float(np.std(v_prof1)), 1e-5)
    v_prof2 /= max(float(np.std(v_prof2)), 1e-5)
    th_meander = theta + 0.045 * np.sin(r / 33.0 + 2.5 * np.sin(theta * 4.0)) + 0.020 * np.cos(r / 15.0 - theta * 9.0)
    th_fork = th_meander + 0.030 * smoothstep(r_iris + 50.0, r_iris + 290.0, r) * np.sin(r / 20.0 + theta * 7.0)
    vi1 = (np.floor(((th_meander + math.pi) / (2.0 * math.pi)) * n_vang).astype(np.int32)) % n_vang
    vi2 = (np.floor(((th_fork + math.pi) / (2.0 * math.pi)) * n_vang).astype(np.int32)) % n_vang
    cap_main = np.clip((v_prof1[vi1] - 1.58) / 0.86, 0.0, 1.0)
    cap_fine = np.clip((v_prof2[vi2] - 1.72) / 0.85, 0.0, 1.0) * 0.62
    horiz_bias = 0.36 + 0.64 * (np.cos(theta) ** 2)
    radial_env = smoothstep(r_iris + 26.0, r_iris + 115.0, r) * (0.45 + 0.55 * smoothstep(r_iris + 115.0, r_iris + 340.0, r))
    cap_mask = np.clip(gaussian_filter((cap_main + cap_fine) * horiz_bias * radial_env, sigma=0.80), 0.0, 1.0)
    vessel_col_lin = srgb_to_linear(np.array([182.0, 92.0, 86.0], dtype=np.float32) / 255.0) * sclera_exp
    sclera_lin = sclera_lin * (1.0 - 0.25 * cap_mask[:, :, None]) + vessel_col_lin[None, None, :] * (0.25 * cap_mask[:, :, None])

    # Eyeball albedo follows the gaze. Lid contact stays on the independently seated eyeshell.
    limbal_halo = 1.0 - 0.10 * np.exp(-(((r - (r_iris + 6.0)) / 20.0) ** 2))
    sclera_lin = np.clip(sclera_lin * limbal_halo[:, :, None], 0.012, 0.44)

    t_iris = np.clip((r - r_pupil) / max(r_iris - r_pupil, 1.0), 0.0, 1.0)
    rng = np.random.default_rng(int(eye_cfg.get("seed", 108)))

    n_ang = 2048
    ang_grid = np.linspace(-math.pi, math.pi, n_ang, endpoint=False)
    f1 = np.zeros(n_ang, dtype=np.float32)
    f2 = np.zeros(n_ang, dtype=np.float32)
    fcrypt = np.zeros(n_ang, dtype=np.float32)
    for freq in range(28, 95):
        ph = float(rng.uniform(0, 2 * math.pi))
        amp = float(rng.normal(0.0, 1.0)) / (freq ** 0.45)
        f1 += amp * np.cos(freq * ang_grid + ph)
    for freq in range(110, 320):
        ph = float(rng.uniform(0, 2 * math.pi))
        amp = float(rng.normal(0.0, 1.0)) / (freq ** 0.55)
        f2 += amp * np.cos(freq * ang_grid + ph)
    for freq in range(10, 28):
        ph = float(rng.uniform(0, 2 * math.pi))
        amp = float(rng.normal(0.0, 1.0)) / (freq ** 0.35)
        fcrypt += amp * np.cos(freq * ang_grid + ph)
    f1 /= max(float(np.std(f1)), 1e-5)
    f2 /= max(float(np.std(f2)), 1e-5)
    fcrypt /= max(float(np.std(fcrypt)), 1e-5)

    theta_wavy = theta + 0.030 * np.sin(t_iris * 9.0 + 3.0 * np.sin(theta * 5.0))
    idx_f = ((theta_wavy + math.pi) / (2.0 * math.pi) * n_ang) % n_ang
    i0 = np.floor(idx_f).astype(int) % n_ang
    i1 = (i0 + 1) % n_ang
    wf = idx_f - np.floor(idx_f)
    fib_coarse = f1[i0] * (1.0 - wf) + f1[i1] * wf
    fib_fine = f2[i0] * (1.0 - wf) + f2[i1] * wf
    crypt_ang = fcrypt[i0] * (1.0 - wf) + fcrypt[i1] * wf

    col_pos = (r_collarette - r_pupil) / (r_iris - r_pupil)
    col_r_norm = col_pos + 0.050 * crypt_ang
    collarette_ring = np.exp(-(((t_iris - col_r_norm) / 0.095) ** 2))
    inner_zone = 1.0 - smoothstep(col_r_norm - 0.04, col_r_norm + 0.08, t_iris)
    crypt_pit = np.clip(-crypt_ang - 0.30, 0.0, 1.55) * np.exp(-(((t_iris - (col_r_norm + 0.14)) / 0.19) ** 2))

    iris_exp = float(eye_cfg.get("iris_exposure_scale", 0.88))
    c_outer = srgb_to_linear(np.array(eye_cfg["iris_outer_srgb"], dtype=np.float32) / 255.0) * iris_exp
    c_mid = srgb_to_linear(np.array(eye_cfg["iris_mid_srgb"], dtype=np.float32) / 255.0) * iris_exp
    c_col = srgb_to_linear(np.array(eye_cfg["iris_collarette_srgb"], dtype=np.float32) / 255.0) * iris_exp
    c_limbus = srgb_to_linear(np.array(eye_cfg["iris_limbus_srgb"], dtype=np.float32) / 255.0) * iris_exp

    stroma_lin = c_mid[None, None, :] * (1.0 - smoothstep(0.44, 0.91, t_iris)[:, :, None]) + c_outer[None, None, :] * smoothstep(0.44, 0.91, t_iris)[:, :, None]
    stroma_lin = 0.80 * stroma_lin + 0.20 * (src_lin_raw * iris_exp * 0.90)
    fiber_mod = 1.0 + 0.25 * fib_coarse * (0.40 + 0.60 * np.sin(math.pi * t_iris)) + 0.14 * fib_fine - 0.32 * crypt_pit
    stroma_lin = stroma_lin * np.clip(fiber_mod, 0.42, 1.72)[:, :, None]
    stroma_lin = stroma_lin * (1.0 - 0.60 * collarette_ring[:, :, None]) + c_col[None, None, :] * (0.60 * collarette_ring[:, :, None])
    stroma_lin = stroma_lin * (1.0 - 0.26 * inner_zone[:, :, None]) + (c_col * 0.76)[None, None, :] * (0.26 * inner_zone[:, :, None])

    # Blend peripheral stroma into the limbus without painting illumination onto the iris.
    w_limbus = smoothstep(0.68, 0.99, t_iris)[:, :, None]
    iris_lin = stroma_lin * (1.0 - 0.86 * w_limbus) + c_limbus[None, None, :] * (0.86 * w_limbus)

    ruff = np.exp(-(((r - r_pupil) / 5.8) ** 2))
    pupil_lin = np.full_like(iris_lin, 0.0005) + np.array([0.014, 0.008, 0.004], dtype=np.float32)[None, None, :] * ruff[:, :, None]
    w_pupil = 1.0 - smoothstep(r_pupil - 3.8, r_pupil + 4.8, r)[:, :, None]
    eye_inner_lin = iris_lin * (1.0 - w_pupil) + pupil_lin * w_pupil

    w_iris_mask = 1.0 - smoothstep(r_iris - 22.0, r_iris + 26.0, r)[:, :, None]
    final_lin = sclera_lin * (1.0 - w_iris_mask) + eye_inner_lin * w_iris_mask
    rgb_u8 = np.rint(linear_to_srgb(final_lin) * 255).astype(np.uint8)
    return np.dstack([rgb_u8, np.full((2048, 2048), 255, dtype=np.uint8)])
