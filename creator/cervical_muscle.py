"""Restore the paired oblique neck bellies on the welded authoring surface."""
import numpy as np
from scipy.spatial import cKDTree

from equipment_anatomy import smooth


def section_radius(triangles, angle, height):
    """Intersect the physical skin with a horizontal ray from the collar axis."""
    direction = np.array([np.sin(angle), np.cos(angle)])
    across = triangles[:, :, :2] @ np.array([direction[1], -direction[0]])
    above = triangles[:, :, 2] - height
    areas = np.roll(across, 1, axis=1)*np.roll(above, -1, axis=1) - np.roll(across, -1, axis=1)*np.roll(above, 1, axis=1)
    total = areas.sum(axis=1)
    inside = (abs(total)>1e-8) & ((areas*np.sign(total)[:, None]).min(axis=1)>=-1e-8)
    depth = triangles[inside, :, :2] @ direction
    hits = (areas[inside]*depth).sum(axis=1)/total[inside]
    hits = hits[hits>0.]
    return hits.min() if len(hits) else np.nan


def muscle_tracks(height, mastoid):
    # At the torso opening the sternal head lies medial to the wider clavicular
    # head. They merge on ascent into one belly below the posterior ear root.
    progress = np.clip(height/.82, 0., 1.)
    medial = np.deg2rad(32.) + progress*(mastoid - np.deg2rad(32.))
    lateral = medial + np.deg2rad(23.)*(1.-smooth(height/.62))
    return medial, lateral


def restore_muscle_volume(position, triangles, free, collar, ear, anchors, scalp, gender):
    """Fit only a missing broad relief. Leave authored, already prominent flanks alone."""
    center = position[collar].mean(axis=0)
    points = position - center
    ring = points[collar]
    scale = .5*np.ptp(ring[:, 0])
    theta = np.arctan2(points[:, 0], points[:, 1])
    def floor(angle):
        return np.interp(angle, theta[collar], ring[:, 2], period=2*np.pi)

    # Pin both the body edge and its first slope sample. The free shell ends
    # under the jaw and around the ear; distance to the real anchors protects it.
    rim_faces = triangles[np.any(np.isin(triangles, collar),axis=1)]
    fixed = np.unique(np.r_[anchors, list(ear), scalp, rim_faces.ravel()]).astype(int)
    distance = cKDTree(points[fixed]).query(points[free])[0]
    movable = smooth(distance/(.29*scale))
    on_shell = triangles[np.any(np.isin(triangles, free),axis=1)]
    shell = points[on_shell]
    ears = points[np.asarray(sorted(ear),dtype=int)]
    for sign in (-1., 1.):
        side_ear = ears[sign*ears[:, 0]>0.]
        if not len(side_ear):
            continue
        # Posteroinferior quarter of this pinna locates the mastoid region.
        attachment = np.array([np.median(abs(side_ear[:, 0])), np.quantile(side_ear[:, 1], .17)])
        mastoid = np.arctan2(*attachment)
        top = np.quantile(side_ear[:, 2], .15)
        def level(angle, fraction):
            base = floor(angle)
            return base + fraction*(top-base)

        # Inspect the surface through a 40-degree aperture across the line of
        # action. A single artist's dense jaw cannot outweigh a coarse neck.
        bulges = []
        aperture = np.deg2rad(20.)
        for fraction in (.23, .31, .39, .47):
            medial, lateral = muscle_tracks(fraction, mastoid)
            axis = sign*(.62*medial + .38*lateral)
            angles = axis + np.array([-aperture, 0., aperture])
            samples = [section_radius(shell, a, level(a, fraction)) for a in angles]
            if np.all(np.isfinite(samples)):
                bulges.append((samples[1] - .5*(samples[0]+samples[2]))/scale)
        if not bulges:
            continue
        # Request subtle relief relative to the local collar. Already
        # prominent authored crests do not receive an extra displacement.
        target = .032 if gender=="male" else .025
        amplitude = scale*np.clip((target-np.median(bulges))/.66, 0., .072)
        a = theta[free]
        base = floor(a)
        height = (points[free, 2]-base)/np.maximum(top-base, .25*scale)
        medial, lateral = muscle_tracks(height, mastoid)
        angle = sign*a
        belly = (.62*np.exp(-.5*((angle-medial)/.22)**2)
                 + .38*np.exp(-.5*((angle-lateral)/.28)**2))
        envelope = smooth(height/.22)*smooth((.94-height)/.31)
        # Redistribute a broad layer around the ridge. Adding only outward
        # volume fills the hollow seen from the shoulder when the head turns.
        # The tendon attachments retain their original slope at both ends.
        middle = .62*medial + .38*lateral
        surrounding = np.exp(-.5*((angle-middle)/.90)**2)
        waist = np.exp(-.5*((height-.40)/.15)**2)
        relief = belly - (.71 + .30*waist)*surrounding
        magnitude = amplitude*movable*envelope*relief
        direction = np.stack((np.sin(a), np.cos(a)), axis=1)
        position[free, :2] += magnitude[:, None]*direction
