"""Find both chart edges of the same continuous exterior scalp surface."""
import numpy as np
from scipy.ndimage import map_coordinates
from scipy.spatial import cKDTree


def paired_edges(triangles, weld, scalp, exterior, uv, position):
    """Return render edges in matching physical endpoint order, one pair per cut."""
    in_chart = np.isin(weld, weld[scalp]) & exterior
    edges = np.concatenate([triangles[:, [i, (i+1)%3]] for i in range(3)])
    owners = np.tile(np.arange(len(triangles)), 3)
    allowed = in_chart[edges].all(axis=1)
    edges, first, count = np.unique(np.sort(edges[allowed], axis=1), axis=0,
                                    return_index=True, return_counts=True)
    boundary = edges[count == 1]
    owners = owners[allowed][first[count == 1]]
    normal = np.cross(position[triangles[:,1]]-position[triangles[:,0]],
                      position[triangles[:,2]]-position[triangles[:,0]])
    normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-10)
    by_physical = {}
    for edge, face in zip(boundary, owners):
        edge = edge[np.argsort(weld[edge])]
        key = tuple(weld[edge])
        if key[0] != key[1]:
            by_physical.setdefault(key, []).append((edge, face))
    pairs = []
    for sides in by_physical.values():
        if len(sides) == 2:
            (a, fa), (b, fb) = sides
            # Keep intentional creases and non-UV splits. A true exterior skin
            # seam has two incident triangles and a smooth underlying surface.
            if np.max(np.abs(uv[a]-uv[b])) > 1e-5 and normal[fa] @ normal[fb] > .866:
                pairs.append([a, b])
    return np.array(pairs, dtype=np.int32).reshape(-1, 2, 2)


def match_material(edges, uv, frame, base, normal, gloss, field, gutter):
    """Match the two traces in object space, then feather into each chart."""
    if not len(edges):
        return
    size = base.shape[0]
    side_points, side_frames = [], []
    for edge in edges:
        xy = uv[edge]*size-.5
        length = np.linalg.norm(xy[:,1]-xy[:,0], axis=1).max()
        t = np.linspace(0., 1., max(2, int(np.ceil(2*length))+1))
        side_points.append(xy[:, :1] + t[None, :, None]*(xy[:, 1:]-xy[:, :1]))
        rot = frame[edge]
        side_frames.append(rot[:, :1]+t[None,:,None,None]*(rot[:, 1:]-rot[:, :1]))
    xy = np.concatenate(side_points, axis=1)
    rot = np.concatenate(side_frames, axis=1)
    # Read eventual edge padding now; authored BC7 input can have black outside
    # a chart, while the output DDS always uses nearest valid skin there.
    def sample(image):
        if image.ndim == 2:
            image = image[..., None]
        result = []
        for channel in np.moveaxis(image, -1, 0):
            padded = channel.astype(np.float32)
            padded.flat[gutter["dst"]] = padded.flat[gutter["src"]]
            result.append(map_coordinates(padded, (xy[...,1],xy[...,0]), order=1, mode="nearest"))
        return np.stack(result,axis=-1)

    def unit(v):
        return v/np.maximum(np.linalg.norm(v,axis=-1,keepdims=True), 1e-7)

    rgb, detail, shine = sample(base), sample(normal), sample(gloss)
    world = unit(np.einsum("...ij,...j->...i",rot,detail*(2./255.)-1.))
    target = np.broadcast_to(unit(world.mean(axis=0)), world.shape)
    # At the shared tip of a UV cut the interpolated tangent can degenerate.
    # A pseudoinverse also handles that endpoint without creating a NaN.
    local = unit(np.einsum("...ij,...j->...i", np.linalg.pinv(rot,rcond=1e-4),target))
    goal_rgb = np.broadcast_to(rgb.mean(axis=0),rgb.shape)
    goal_gloss = np.broadcast_to(shine.mean(axis=0),shine.shape)
    # Only touch skin triangles incident on this cut. This isolates nearby
    # facial features even on tightly packed UV layouts.
    tri = field["triangle"]
    adjacent = np.isin(field["triangles"], np.unique(edges)).any(axis=1)
    y,x = np.where((tri>=0) & adjacent[tri.clip(min=0)])
    distance, nearest = cKDTree(xy.reshape(-1,2)).query(np.column_stack([x,y]))
    radius = size/192.
    keep = distance < radius
    y,x,nearest,distance = y[keep],x[keep],nearest[keep],distance[keep]
    w = np.clip((radius-distance)/(radius-1.5),0.,1.)
    w = w*w*(3.-2.*w)
    for image, values in ((base,goal_rgb),(normal,(local*.5+.5)*255.),(gloss,goal_gloss)):
        if image.ndim == 2:
            image = image[..., None]
        target_values = values.reshape(-1,values.shape[-1])[nearest]
        merged = image[y,x]*(1.-w[:,None])+w[:,None]*target_values
        image[y,x] = np.clip(merged,0.,255.).round() if image.dtype == np.uint8 else merged
