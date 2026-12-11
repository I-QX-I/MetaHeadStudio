"""Gently rotate the author's free pinna around its anterior attachment in the neutral pose."""
import math
import warnings

import numpy as np
from scipy.spatial import cKDTree


def settle_pinna(points, ear_triangles, other_triangles, degrees):
    """Work on welded topology so UV seams move together. Return model-space deltas."""
    angle = float(degrees)
    if not math.isfinite(angle) or not 0 <= angle <= 11:
        raise ValueError("ear_tuck_degrees must be between 0 and 11")
    displacement = np.zeros_like(points)
    if angle == 0:
        return displacement

    ears = np.unique(ear_triangles)
    rim = np.intersect1d(ears, other_triangles)
    # Leave two rows at the partition edge untouched so the temple, jaw and nape
    # keep both their shape and their original tangent frames at the attachment.
    fixed = rim
    for _ in range(2):
        fixed = np.unique(ear_triangles[np.isin(ear_triangles, fixed).any(axis=1)])
    inside = np.setdiff1d(ears, fixed)
    for side in (-1, 1):
        ids = inside[points[inside, 0] * side > 0]
        edge = points[rim[points[rim, 0] * side > 0]]
        fixed_points = points[fixed[points[fixed, 0] * side > 0]]
        # A sculpt can have a missing ear or an unlabelled accessory. Adjust
        # only sides with a joined, measurable attachment; retain all others.
        if not len(ids) or len(edge) < 3:
            warnings.warn(f"ear_tuck_degrees: keeping authored ear at X side {side:+d}; no joined free ear region", stacklevel=2)
            continue
        height = np.ptp(edge[:, 2])
        if height <= 1e-6:
            warnings.warn(f"ear_tuck_degrees: keeping authored ear at X side {side:+d}; attachment has no height", stacklevel=2)
            continue
        front = edge[edge[:, 1] >= np.quantile(edge[:, 1], .65)]
        pivot = np.median(front[:, :2], axis=0)
        distance = cKDTree(fixed_points).query(points[ids])[0]
        t = np.clip(distance / (.30 * height), 0., 1.)
        # Quintic falloff has zero first and second derivatives at both ends.
        fade = t**3 * (10. - 15.*t + 6.*t*t)
        theta = -side * np.deg2rad(angle) * fade
        x, y = (points[ids, :2] - pivot).T
        c, s = np.cos(theta), np.sin(theta)
        displacement[ids, 0] = (c - 1.) * x - s * y
        displacement[ids, 1] = s * x + (c - 1.) * y
    return displacement
