"""Transport skin measurements across the registered nasal dome in a continuous UV chart."""
from functools import lru_cache

from environment import STANDARD
import numpy as np
from scipy.ndimage import gaussian_filter
import topology
from protocol import mesh


def registered_patch(face, exterior, field):
    """Fit the correspondence only inside the nasal surface measured on the neutral carrier."""
    pos, uv = face["pos"], face["uv"]
    exterior = np.flatnonzero(exterior)
    tip = exterior[np.argmax(pos[exterior, 1])]
    reach = .115 * np.ptp(pos[exterior, 0])
    local = pos[exterior] - pos[tip]
    near = (abs(local[:, 0]) <= reach) & (abs(local[:, 2]) <= reach) & (local[:, 1] > -reach)
    centre = uv[tip]
    span = np.percentile(abs(uv[exterior[near]] - centre), 95, axis=0)
    if np.any(span < .002) or np.any(span > .20):
        raise ValueError("The exterior nose needs a contiguous, measurable face chart")
    h, w = field.shape[:2]
    radius = span * [1.45, 1.35]
    lo = np.maximum(0, np.floor((centre-radius) * [w,h]).astype(int))
    hi = np.minimum([w,h], np.ceil((centre+radius) * [w,h]).astype(int))
    x0,y0 = lo
    x1,y1 = hi
    yy,xx = np.mgrid[y0:y1,x0:x1]
    distance = np.hypot(((xx+.5)/w-centre[0])/radius[0], ((yy+.5)/h-centre[1])/radius[1])
    blend = np.clip((1.-distance)/.40, 0., 1.)
    blend *= blend * (3.-2.*blend)
    # Regularize coordinates, never the material being transported. Confidence-weighted
    # support keeps unused chart gutters out of both donor axes.
    confidence = field[...,2].astype(float)/65535.
    sigma = (span[1]*h*.30, span[0]*w*.22)
    sl = np.s_[y0:y1,x0:x1]
    weights = gaussian_filter(confidence, sigma)[sl]
    blend *= confidence[sl]
    old = field[sl][...,:2].copy()
    new = old.copy()
    for channel in range(2):
        numerator = gaussian_filter(field[...,channel]*confidence, sigma)[sl]
        fitted = numerator / np.maximum(weights, 1.e-9)
        new[...,channel] = np.rint(old[...,channel] + blend*(fitted-old[...,channel])).clip(0,65535)
    return sl, old, new


@lru_cache(maxsize=1)
def standard_patch():
    raw = (STANDARD/"materials/VanillaFaceUV_to_MetaUV.dds").read_bytes()
    field = np.frombuffer(raw, "<u2", offset=148).reshape(512,512,4)
    guide = mesh.parse_sse_skinned_nif(topology.FACE_NIF)[0]
    with np.load(topology.EYE_REGIONS_NPZ) as regions:
        return registered_patch(guide, regions["outer_face_island_mask"], field)


def effective_face_map(field):
    """Use the same registration as the player's runtime for offline advanced material baking."""
    if field.shape != (512,512,4):
        return field
    area, old, fixed = standard_patch()
    if not np.array_equal(field[area][...,:2],old):
        return field
    result = field.copy()
    result[area][...,:2] = fixed
    return result

