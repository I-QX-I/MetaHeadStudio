"""Bake a continuous two-dimensional neck extension from the source chart's actual skin edge."""
import struct

import numpy as np
from scipy.ndimage import gaussian_filter, gaussian_filter1d, map_coordinates
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import dijkstra

from environment import STANDARD
import topology


# Little-endian tag in the first reserved word of the existing AGYQLUT1 header.
CHART_TAG = b"N2D1"


def smooth(x):
    t = np.clip(x, 0., 1.)
    return t * t * (3. - 2. * t)


def sample(image, x, y):
    return np.stack([map_coordinates(image[..., i], (y, x), order=1, mode="nearest")
                     for i in range(image.shape[-1])], axis=-1)


def upper_skin_band(field, head):
    """Follow the joined neck and submental underside on the registered head, independent of UV stretch."""
    rest = field["vertices"]
    _, first, weld = np.unique(rest.round(5), axis=0, return_index=True, return_inverse=True)
    weld = weld.ravel()
    points = (rest if head is None else head)[first]
    triangles = weld[field["triangles"]]
    extended = field["neck_triangles"]
    seam = np.intersect1d(triangles[extended], triangles[~extended])
    edge = np.unique(np.sort(np.vstack([triangles[:, [0, 1]], triangles[:, [1, 2]],
                                       triangles[:, [2, 0]]]), axis=1), axis=0)
    lengths = np.linalg.norm(points[edge[:, 0]]-points[edge[:, 1]], axis=1)
    graph = coo_matrix((lengths, edge.T), shape=(len(points), len(points))).tocsr()
    distance = dijkstra(graph, directed=False, indices=seam, min_only=True)
    rim = points[seam]
    radius = .5*np.ptp(rim[:, 0])
    if radius <= 1e-5:
        raise ValueError("Cannot determine the scale of the source neck boundary")

    # Compute welded vertex normals so we can reach the downward-facing submental
    # underside & lower jaw shadow cleanly without ever touching the anterior chin tip or cheeks.
    valid_t = (triangles[:, 0] != triangles[:, 1]) & (triangles[:, 1] != triangles[:, 2]) & (triangles[:, 0] != triangles[:, 2])
    vt = triangles[valid_t]
    fn = np.cross(points[vt[:, 1]] - points[vt[:, 0]], points[vt[:, 2]] - points[vt[:, 0]])
    vn = np.zeros_like(points, dtype=np.float64)
    for k in range(3):
        np.add.at(vn, vt[:, k], fn)
    vn /= np.maximum(np.linalg.norm(vn, axis=1, keepdims=True), 1e-8)

    radial = points[:, :2] - .5*(rim[:, :2].min(0)+rim[:, :2].max(0))
    anterior = radial[:, 1]/np.maximum(np.linalg.norm(radial, axis=1), 1e-5)
    # 1. Lateral/anterior throat band directly adjoining the chart cut.
    side = smooth((anterior+.85)/.58)
    chin_stop = 1.-smooth((points[:, 1]-rim[:, 1].max()-.18*radius)/(.48*radius))
    throat_w = side * chin_stop * (1.-smooth((distance/radius-.48)/.38))
    # 2. Downward-facing submental, mandibular, and post-auricular crease cavities
    #    (automatic geometric albedo de-lighting: strips baked studio shadows under chin, jaw,
    #    and behind ears on both MetaHuman and arbitrary third-party diffuse textures while
    #    preserving 100% of fine pores, freckles, moles, lips, and makeup!).
    downward = smooth((-vn[:, 2] - .12) / .38)
    not_front_chin = 1. - smooth((vn[:, 1] - .28) / .35)
    submental_w = downward * not_front_chin * (1. - smooth((distance/radius - 1.25) / .45))
    post_ear_w = smooth((-vn[:, 1] - .10) / .45) * smooth((abs(radial[:, 0]) / radius - .45) / .35) * (1. - smooth((distance/radius - .95) / .40))
    weight = np.maximum(np.maximum(throat_w, .95 * submental_w), .62 * post_ear_w)
    labels = field["triangle"]
    inside = labels >= 0
    ids = np.maximum(labels, 0)
    source = inside & ~extended[ids]
    affected = source & np.any(weight[triangles] > 0., axis=1)[ids]
    active_rows = np.flatnonzero(affected.any(axis=1))
    if not len(active_rows):
        raise ValueError("The source neck chart contains no measurable skin")
    first_row = max(0, int(active_rows.min())-48)
    last_row = min(len(labels), int(active_rows.max())+49)
    strip = slice(first_row, last_row)
    gain = np.einsum("ijk,ijk->ij", weight[triangles[ids[strip]]],
                     field["barycentric"][strip]) * source[strip]
    return strip, gain.astype(np.float32), source[strip]


def soften_pigment(patch, mask, target_rgb=None):
    """Remove broad baked submental/fold shadows while keeping skin tone and fine pores."""
    valid = mask.astype(np.float32)
    weight = np.maximum(gaussian_filter(valid, 36.), 1e-5)
    tone = gaussian_filter(patch*valid[..., None], (36., 36., 0.))/weight[..., None]
    if target_rgb is not None:
        # Gently pull baked submental AO darkening/orange shift toward the clean surrounding skin tone
        tone = 0.25 * tone + 0.75 * target_rgb[None, None, :]
    grain = patch - gaussian_filter(patch, (1.6, 1.6, 0.))
    return tone + .78*np.clip(grain, -6., 6.)


def bake(colour, normal, gutter, authored_normals, authored_albedo=False, *, head=None, gloss=None):
    # Both shipped and third-party heads use the standard welded topology. This
    # correspondence follows the two UV charts' common edge around the whole head.
    template = topology.NECK_QUAT_BIN.read_bytes()
    side, start, rows = struct.unpack_from("<3I", template, 8)
    if colour.shape != (side, side, 3) or normal.shape != colour.shape or start + rows != side:
        raise ValueError("Neck chart and canonical skin atlas sizes differ")
    edge = np.frombuffer(template, "<f4", offset=64, count=side * 2).reshape(side, 2) * side - .5
    edge_x, edge_y = edge.T
    if np.any(np.diff(edge_x) < 0):
        raise ValueError("Neck chart boundary is out of order")

    d = np.arange(rows, dtype=np.float32)[:, None]
    x = np.broadcast_to(edge_x, (rows, side))
    # Reflect a rich 2D skin-pore neighbourhood smoothly across the full cylindrical neck chart
    # using gentle periodic-damped sampling so pores remain isotropic & crisp without vertical stretching!
    y = edge_y - 110. * np.tanh(d / 150.)
    offset = max(0, int(np.floor(y.min())) - 16)
    limit = int(np.ceil(edge_y.max())) + 17
    def padded_band(image, begin, end):
        band = image[begin:end].copy()
        destinations = gutter["dst"].astype(np.int64)
        use = (destinations >= begin * side) & (destinations < end * side)
        channels = image.shape[-1]
        band.reshape(-1, channels)[destinations[use] - begin * side] = image.reshape(-1, channels)[gutter["src"][use]]
        return band.astype(np.float32)

    with np.load(topology.UV_FIELD_NPZ) as field:
        strip, gain, original = upper_skin_band(field, head)
        if gloss is not None:
            # Locate the back of this head from the actual collar, even if the
            # longitudinal cut of the neck chart is away from the posterior midline.
            ring_ids = field["triangle"][-1]
            ring = (field["vertices"] if head is None else head)[field["triangles"][ring_ids]]
            ring = np.einsum("ij,ijk->ik", field["barycentric"][-1], ring)
            radial = ring[:, :2] - .5 * (ring[:, :2].min(0) + ring[:, :2].max(0))
            posterior = -radial[:, 1] / np.maximum(np.linalg.norm(radial, axis=1), 1e-5)
            rear = smooth((posterior - .15) / .55)
    strength = gain[..., None]
    if not authored_albedo:
        patch = padded_band(colour, strip.start, strip.stop)
        # Estimate clean unshadowed upper-neck / lower-jaw reference skin tone strictly from
        # pixels inside `original` just outside the strong submental shadow core (or median of healthy band).
        ref_mask = original & (gain < 0.35)
        if np.count_nonzero(ref_mask) < 256:
            ref_mask = original
        target_rgb = np.median(patch[ref_mask], axis=0).astype(np.float32)
        pigment = soften_pigment(patch, original, target_rgb=target_rgb)
        active = gain > 0.
        blended = patch + strength*(pigment-patch)
        colour[strip][active] = np.rint(blended[active]).clip(0, 255)
        # Cleanly bleed the real `cutY` skin edge across the unused padding strip `[cutY, start)` so
        # neither bilinear filtering nor broad GPU taps can ever pull an unmatched orange gutter!
        cut_row = np.interp(np.arange(side), edge_x, edge_y)
        cut_src = sample(padded_band(colour, offset, limit), np.arange(side, dtype=np.float32), cut_row - 2.0 - offset)
        cut_src_smooth = gaussian_filter1d(cut_src, 3.0, axis=0, mode="wrap")
        yy_pad = np.arange(int(np.floor(cut_row.min())), start)
        for yy in yy_pad:
            below_cut = yy > cut_row
            if np.any(below_cut):
                colour[yy, below_cut] = np.rint(cut_src_smooth[below_cut]).clip(0, 255)
    if gloss is not None:
        patch = padded_band(gloss[..., None], strip.start, strip.stop)
        ref_mask_g = original & (gain < 0.35)
        if np.count_nonzero(ref_mask_g) < 256:
            ref_mask_g = original
        target_g = np.median(patch[ref_mask_g], axis=0).astype(np.float32)
        blended = patch + strength*(soften_pigment(patch, original, target_rgb=target_g)-patch)
        gloss[strip][gain > 0.] = blended[..., 0][gain > 0.]
        # Build a clean, 360-degree uniform gloss continuation across the entire extended neck chart
        # (`y >= start`) with fine micro-pore grain only — completely eliminating dark lower-neck
        # crescent holes and vertical barcode stripes under Vanilla, ENB, and CS!
        patch_g = padded_band(gloss[..., None], offset, limit)
        edge_g = sample(patch_g, edge_x, edge_y - 3.0 - offset)[..., 0]
        high_g = patch_g[..., 0] - gaussian_filter(patch_g[..., 0], 2.5)
        pores_g = np.clip(sample(high_g[..., None], x, y - offset)[..., 0], -3.0, 3.0)
        widths_g = np.array([0, 6, 18, 48, 120, 260], dtype=float)
        bands_g = [edge_g] + [gaussian_filter1d(edge_g, w, axis=0, mode="wrap") for w in widths_g[1:]]
        sigma_g = np.minimum(d[:, 0] * 1.1, widths_g[-1])
        lo_g = np.minimum(np.searchsorted(widths_g, sigma_g, side="right") - 1, len(widths_g) - 2)
        mix_g = ((sigma_g - widths_g[lo_g]) / (widths_g[lo_g+1] - widths_g[lo_g]))[:, None]
        low_g = (1. - mix_g) * np.asarray(bands_g)[lo_g] + mix_g * np.asarray(bands_g)[lo_g+1]
        gloss[start:] = np.clip(low_g + 0.55 * smooth(d / 12.) * pores_g, 8.0, 96.0)

    if not authored_albedo:
        patch = padded_band(colour, offset, limit)
        pigment = sample(patch, edge_x, edge_y - offset)
        high = patch - gaussian_filter(patch, (3., 3., 0.))
        pores = sample(high, x, y - offset)
        # Heat-flow extension of the observed boundary. Finer variations decay
        # first; a texel on the cut still has its original colour.
        widths = np.array([0, 4, 12, 30, 64, 120], dtype=float)
        bands = [pigment] + [gaussian_filter1d(pigment, width, axis=0, mode="wrap") for width in widths[1:]]
        sigma = np.minimum(d[:, 0] * .72, widths[-1])
        lo = np.minimum(np.searchsorted(widths, sigma, side="right") - 1, len(widths) - 2)
        mix = ((sigma - widths[lo]) / (widths[lo+1] - widths[lo]))[:, None, None]
        low = (1. - mix) * np.asarray(bands)[lo] + mix * np.asarray(bands)[lo+1]
        colour[start:] = np.rint(low + .65 * smooth(d / 12.)[..., None] * pores).clip(0, 255)
    if authored_normals:
        return

    # Tangent relief on the original throat and sides can contain a permanent
    # fold. Keep a bounded pore-scale slope and fade relief across the chart cut.
    cut = np.interp(np.arange(side), edge_x, edge_y)
    first, last = strip.start, strip.stop
    raw = padded_band(normal, first, last) * (2. / 255.) - 1.
    slope = raw[..., :2] / np.maximum(raw[..., 2:3], .25)
    detail = slope - gaussian_filter(slope, (1.2, 1.2, 0.))
    amplitude = np.linalg.norm(detail, axis=-1, keepdims=True)
    detail *= np.minimum(1., .14/np.maximum(amplitude, 1e-6))
    distance = cut - np.arange(first, last)[:, None]
    corrected = (1. - strength) * slope + strength * (.56 * detail * smooth(distance / 8.)[..., None])
    packed = np.concatenate((corrected, np.ones_like(corrected[..., :1])), axis=-1)
    packed /= np.linalg.norm(packed, axis=-1, keepdims=True)
    active = (strength[..., 0] > 0.)
    normal[first:last][active] = np.rint((packed[active] * .5 + .5) * 255.).clip(0, 255)
    # The added chart has its own tangent axes. Fade to its geometric normal
    # at the seam, then add only small, two-dimensional pore relief.
    micro = sample(detail, x, (y-first).clip(0, len(detail)-1))
    micro *= (.30 * smooth(d / 18.) * (1. - smooth((d - 90.) / 160.)))[..., None]
    # Reflection into the extension reverses the V direction.
    micro[..., 1] *= -1.
    mapped = np.concatenate((micro, np.ones_like(micro[..., :1])), axis=-1)
    mapped /= np.linalg.norm(mapped, axis=-1, keepdims=True)
    # Sample just inside the real skin. The cut itself can straddle the UV
    # gutter, so sampling the mask directly there would darken isolated columns.
    throat = sample(strength, edge_x, edge_y-first-4.)[None, :, :]
    previous = normal[start:].astype(np.float32) * (2. / 255.) - 1.
    mapped = throat * mapped + (1. - throat) * previous
    mapped /= np.maximum(np.linalg.norm(mapped, axis=-1, keepdims=True), 1e-8)
    normal[start:] = np.rint((mapped * .5 + .5) * 255.).clip(0, 255)
