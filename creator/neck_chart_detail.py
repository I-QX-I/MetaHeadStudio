"""Transport posterior skin detail across the generated neck chart's physical join."""
import numpy as np
from scipy.ndimage import map_coordinates

from neck_material import smooth


def chart_edges(field):
    triangles = field["triangles"]
    extension = field["neck_triangles"]
    _, weld = np.unique(field["vertices"].round(5), axis=0, return_inverse=True)
    physical = weld.ravel()[triangles]
    boundary = np.intersect1d(physical[extension], physical[~extension])
    on_cut = np.isin(physical, boundary)
    shared = {}
    for index in np.flatnonzero(on_cut.sum(axis=1) >= 2):
        for k in range(3):
            j = (k+1) % 3
            if on_cut[index, k] and on_cut[index, j]:
                a, b = physical[index, [k, j]]
                corners = triangles[index, [k, j, (j+1) % 3]]
                if a > b:
                    a, b = b, a
                    corners = corners[[1, 0, 2]]
                shared.setdefault((a, b), {})[bool(extension[index])] = corners
    return [(sides[False], sides[True]) for sides in shared.values() if len(sides) == 2]


def extend(field, uv, frame, normal, gloss, gutter):
    """Follow the retained skin into the new atlas, respecting each chart's tangent basis."""
    if normal is None and gloss is None:
        return
    side = len(normal) if normal is not None else len(gloss)
    pixels = uv*side - .5
    edges = chart_edges(field)
    if not edges:
        return
    runs = []
    for source, generated in edges:
        p, q, inside = pixels[source]
        l, r = pixels[generated[:2], 0]
        xx = np.arange(max(0, int(np.ceil(min(l, r)))), min(side, int(np.ceil(max(l, r)))))
        if not len(xx):
            continue
        t = ((xx-l)/(r-l))[:, None]
        src = frame[source[0]] + t[:, None]*(frame[source[1]]-frame[source[0]])
        # Smoothly bridge tangent-space normal & gloss detail across ALL 360 degrees of the
        # UV chart join (full detail on rear nape; clean high-frequency micro-pores on sides/front)
        # so no vertical transition line ever appears under grazing lighting!
        rear = smooth((-src[:, 1, 2]-.15)/.55)
        dst = frame[generated[0]] + t[:, None]*(frame[generated[1]]-frame[generated[0]])
        edge = q-p
        length = max(np.linalg.norm(edge), 1e-6)
        inward = np.array([-edge[1], edge[0]]) / length
        if inward @ (inside-p) < 0:
            inward = -inward
        step = inward*np.clip(length/abs(r-l), .25, 2.)
        runs.append((xx, (p+t*edge), np.tile(step,(len(xx),1)),
                     np.linalg.pinv(dst, rcond=1e-4) @ src, rear))
    if not runs:
        return
    columns, origins, inward, rotation, rear = map(np.concatenate, zip(*runs))
    # Sort and circularly smooth per-column edge frames across the full 2048 width so
    # adjacent mesh edges along the chart cut never create vertical barcode stripes!
    from scipy.ndimage import gaussian_filter, gaussian_filter1d
    order = np.argsort(columns)
    cols_u, first_idx = np.unique(columns[order], return_index=True)
    take = order[first_idx]
    all_x = np.arange(side, dtype=np.float64)
    def fill_1d(arr):
        return np.interp(all_x, cols_u.astype(np.float64), arr[take].astype(np.float64), period=float(side))
    orig_full = np.column_stack([fill_1d(origins[:, 0]), fill_1d(origins[:, 1])])
    inw_full = np.column_stack([fill_1d(inward[:, 0]), fill_1d(inward[:, 1])])
    rear_full = fill_1d(rear)
    rot_full = np.empty((side, 3, 3), dtype=np.float64)
    for r_i in range(3):
        for c_i in range(3):
            rot_full[:, r_i, c_i] = fill_1d(rotation[:, r_i, c_i])
    orig_full = gaussian_filter1d(orig_full, 4.0, axis=0, mode="wrap")
    inw_full = gaussian_filter1d(inw_full, 6.0, axis=0, mode="wrap")
    rear_full = np.clip(gaussian_filter1d(rear_full, 6.0, axis=0, mode="wrap"), 0.0, 1.0)
    rot_full = gaussian_filter1d(rot_full, 6.0, axis=0, mode="wrap")
    # Re-orthogonalize smoothed 3x3 tangent transport frames
    u_r, _, vt_r = np.linalg.svd(rot_full)
    rot_full = u_r @ vt_r

    # The generated regular strip begins one half-texel below the retained skin.
    generated_edges = np.array([generated[:2] for _, generated in edges])
    start = int(np.rint(np.median(pixels[generated_edges, 1])+.5))
    height = min(side-start, int(np.ceil(side/33.)))
    depth = np.arange(height)[:, None]
    coords = orig_full[None, :, :] + np.maximum(0., depth-1.)[:, :, None]*inw_full[None, :, :]
    # Smooth 360-deg fade: full continuity on rear nape (`rear=1`), subtle pore-bridge on sides/front (`0.35`)
    weight = (1.-smooth(depth/max(1, height-1))) * (0.35 + 0.65 * rear_full)[None, :]

    def sample(channel):
        padded = channel.astype(np.float32)
        padded.flat[gutter["dst"]] = padded.flat[gutter["src"]]
        return map_coordinates(padded, (coords[:, :, 1], coords[:, :, 0]), order=1, mode="nearest")

    if normal is not None:
        # Separate broad slope vs micro-pore normal so non-rear columns only inherit clean pores
        raw_n = normal.astype(np.float32) * (2./255.) - 1.
        broad_n = gaussian_filter(raw_n, (3.5, 3.5, 0.))
        pore_n = raw_n - broad_n
        pore_n[..., 2] = np.sqrt(np.clip(1. - pore_n[..., 0]**2 - pore_n[..., 1]**2, 0.25, 1.))
        src_full = np.stack([sample((raw_n[..., c]*.5+.5)*255.) for c in range(3)], axis=2)*(2./255.)-1.
        src_pore = np.stack([sample((pore_n[..., c]*.5+.5)*255.) for c in range(3)], axis=2)*(2./255.)-1.
        source = rear_full[None, :, None] * src_full + (1. - rear_full[None, :, None]) * src_pore
        transported = np.einsum("nij,ynj->yni", rot_full, source)
        transported /= np.maximum(np.linalg.norm(transported, axis=2, keepdims=True), 1e-8)
        old = normal[start:start+height, :].astype(float)*(2./255.)-1.
        blended = old + weight[:, :, None]*(transported-old)
        blended /= np.maximum(np.linalg.norm(blended, axis=2, keepdims=True), 1e-8)
        normal[start:start+height, :] = np.rint((blended*.5+.5)*255).clip(0,255)
    # Gloss is already smoothly continued across the chart join by neck_material.bake() using
    # continuous 360-deg heat flow; do not stamp discontinuous per-edge stripes onto gloss!
