"""Write the mesh-specific neck solver and expression-compatible sculpt data."""
from pathlib import Path
import struct
from environment import STANDARD
from manifest import part_name
import numpy as np
from scipy import sparse
from scipy.spatial import cKDTree
from scipy.sparse.linalg import spsolve
import build_agy_m3_neck_and_sculpt_basis as basis
import eye_barycentric_and_blink_solver as eyes


def eyelid_closure_limits(face, regions):
    """Measure closure across the middle of both lid arcs in the finished TRI."""
    pos, morphs = face['pos'], face['morphs']
    limits = np.zeros(4)
    for side in ('left', 'right'):
        upper, lower = [regions[f'lid_rim_ring3_{side}_{row}'] for row in ('upper', 'lower')]
        left = max(pos[upper, 0].min(), pos[lower, 0].min())
        right = min(pos[upper, 0].max(), pos[lower, 0].max())
        x = left + (right - left) * np.linspace(.20, .80, 17)
        def aperture(points):
            def height(indices):
                arc = points[indices[np.argsort(points[indices, 0])]]
                return np.interp(x, arc[:, 0], arc[:, 2])
            return height(upper) - height(lower)
        rest = aperture(pos)
        blink = rest - aperture(pos + morphs['Blink' + side.title()])
        usable = blink > max(1e-6, .25 * blink.max())
        if not np.any(usable):
            raise ValueError(f'No usable blink span on the {side} eyelid')
        for i, key in enumerate(('Squint' + side.title(), 'MoodHappy', 'DialogueHappy', 'MoodDisgusted')):
            if key not in morphs:
                key = key.removesuffix('ed') if key.endswith('Disgusted') else key
            if key in morphs:
                ratio = (rest - aperture(pos + morphs[key]))[usable] / blink[usable]
                limits[i] = max(limits[i], np.median(ratio))
    return np.clip(limits, 0., .85).tolist()


def write_lash_roots(runtime,lash_name,face_vertices,face_triangles,lash):
    # Pack-space donor follicles are used when someone wears this lash on
    # a different head. Each shaft column follows its root on the correct lid.
    triangle_indices=face_triangles[lash["tri_idx"]]
    if triangle_indices.max()>65535:
        raise ValueError("Lash binding exceeds the standard face vertex range")
    records=np.empty(len(triangle_indices),dtype=[("vertices","<u2",3),("bary","<f4",3)])
    records["vertices"]=triangle_indices
    bary=np.clip(lash["bary_uvw"],0.,1.)
    records["bary"]=bary/bary.sum(axis=1,keepdims=True)
    name=lash_name.encode("ascii")
    (runtime/"LashRoots.bin").write_bytes(struct.pack("<4s32sII",b"MHL1",name,len(records),face_vertices)+records.tobytes())


def fair_neck_channels(geom, tau, girth, center_y):
    """Minimize local bending of each displacement on the welded cervical shell."""
    points, triangles = geom["physical"], geom["faces"]
    free, weld, collar = geom["free"], geom["weld"], geom["collar"]
    _, bending = basis.assemble_cotangent_laplace_and_biharmonic(points, triangles)
    a, b, c = points[triangles].transpose(1, 0, 2)
    areas = np.linalg.norm(np.cross(b-a, c-a), axis=1) / 6
    mass = np.bincount(triangles.ravel(), weights=np.repeat(areas, 3), minlength=len(points))
    bending = bending.tocsr()
    ring = points[collar, :2]
    radius = np.linalg.norm(ring-ring.mean(axis=0), axis=1).mean()

    def relax(target, distance, movable=free):
        # A mass term keeps the authored shape; the second derivative term
        # spreads the bend across neighboring triangles. Solve free vertices
        # only, with exact displacements on the collar and the rigid skull.
        smoothing = distance**4 * bending[movable]
        result = target.copy()
        system = sparse.diags(mass[movable]) + smoothing[:, movable]
        result[movable] += spsolve(system.tocsc(), -(smoothing @ target))
        return result

    height = relax(tau, .40*radius).clip(0., 1.)
    target = np.zeros((len(points), 2))
    target[weld] = girth[:, :2]
    radial = relax(target, .20*radius)
    # Preserve the authored thickness response in the lower middle neck;
    # otherwise making the field smoother can also make the slider weaker.
    middle = (tau>=.25) & (tau<=.50)
    before = (mass[middle,None]*radial[middle]*target[middle]).sum()
    after = (mass[middle,None]*radial[middle]**2).sum()
    if after>1e-10:
        radial *= before/after
    # Keep the previous response on the whole strip touching the body. Its
    # triangles set the inclination where the head meets the shoulders.
    seam_strip = np.unique(triangles[np.any(np.isin(triangles, collar), axis=1)])
    interior = np.setdiff1d(free, seam_strip)
    # Carry a width change through the upper and lower neck, tapering smoothly into
    # the collar and jaw/sub-ear. A sharp upper cutoff bows the side neck outward below the ear.
    band = basis.smoothstep_c2(tau/.20) * basis.smoothstep_c2((1.-tau)/.34)
    broad = np.zeros_like(radial)
    broad[free, 0] = .16 * points[free, 0] * band[free]
    broad[free, 1] = .09 * (points[free, 1]-center_y(tau[free])) * band[free]
    energy = np.sum(mass[middle, None] * broad[middle]**2)
    if energy > 1e-10:
        broad *= np.sum(mass[middle, None] * broad[middle] * radial[middle]) / energy
    broad[seam_strip] = radial[seam_strip]
    local = relax(broad, .10*radius, interior)
    # Blend two physical smoothing lengths on the same welded shell. The larger
    # support distributes changes of girth up to the jaw without thinning the
    # whole neck. The receiving rim, its immediate strip and the skull are fixed.
    wide = relax(broad, .42*radius, interior)
    upper = .45 * basis.smoothstep_c2((tau-.18)/.43)
    blended = local + upper[:, None] * (wide-local)
    return height[weld], local[weld], blended[weld]


def nape_girth_adjustment(geom, tau, center_y):
    """Distribute posterior girth from the receiving collar toward the occiput."""
    points, tris, weld = geom["physical"], geom["faces"], geom["weld"]
    collar = geom["collar"]
    rim = points[collar, :2]
    radius = np.linalg.norm(rim - rim.mean(axis=0), axis=1).mean()
    side = points[:, :2] - np.column_stack((np.full(len(points), rim[:, 0].mean()), center_y(tau)))
    cosine = side[:, 1] / np.maximum(np.linalg.norm(side, axis=1), 1e-8)
    strip = np.unique(tris[np.any(np.isin(tris, collar), axis=1)])
    fixed = np.unique(np.r_[strip, np.flatnonzero(geom["protected"]), weld[geom["scalp_map"]]])
    margin = cKDTree(points[fixed]).query(points)[0]
    influence = basis.smoothstep_c2((-cosine-.20)/.58) * basis.smoothstep_c2(margin/(.30*radius))
    # A cubic in normalized collar-to-jaw height moves some of the width above
    # the lower nape. The broad correction limits folds while retaining volume.
    t = np.clip(tau, 0., 1.)
    response = -.29*(1.-t)**3 + .24*t*(1.-t)**2 + .54*t**2*(1.-t) + .04*t**3
    return (influence * response)[weld]


def write(out,pack_id,prefix,gender,geo,collar_data,facial_bindings=None,*,scratch=None,origin=None):
    geom=geo["deformation"]
    p=geom["physical"]; faces=geom["faces"]; weld=geom["weld"]
    free=geom["free"]; collar=geom["collar"]; ring1=geom["ring1"]
    ordered=["Face","Eyes","eyeshell","eyeEdge","cartilage","Lash","Teeth","saliva","Scalp",
             "Groom0","Groom1","Groom2","Groom3","HairStatic0","HairStatic1","Groom4","Groom5"]
    facial_bindings=facial_bindings or {}
    ordered.extend(role for role in ("Brow","Beard") if part_name(prefix,role) in facial_bindings)
    directory=out/"meshes/MetaHeadPacks"/pack_id
    if (directory/(prefix+"_FaceShell.nif")).is_file():
        ordered.append("FaceShell")
    ordered.extend(role for role in ("Groom6","Groom7") if (directory/(prefix+"_"+role+".nif")).is_file())
    runtime=out/"SKSE/Plugins/MetaHeadPacks"/pack_id
    runtime.mkdir(parents=True,exist_ok=True)
    parts=[]
    for part in ordered:
        name=part_name(prefix,part)
        fp=directory/(name+".nif")
        if not fp.is_file():
            if part.startswith(("Groom","HairStatic")):continue
            raise FileNotFoundError(fp)
        s=basis.parse_sse_skinned_nif(fp)[0]
        parts.append(dict(name=name,nv=len(s["pos"]),nf=len(s["tris"]),pos=s["pos"],faces=s["tris"],
                          morphs=basis.read_tri(fp.with_suffix(".tri"))["morphs"] if fp.with_suffix(".tri").is_file() else {}))
    write_lash_roots(runtime,part_name(prefix,"Lash"),parts[0]["nv"],geo["head_faces"],geo["lash_bind"])
    vertex_class=np.full(len(p),-1,np.int16)
    vertex_class[free]=np.arange(len(free))
    vertex_class[collar]=1000+np.arange(len(collar))
    mapping=vertex_class[weld]
    G=basis.build_cotangent_biharmonic_greens_matrix(p,faces,free,collar,ring1,lambda_c1=.50).astype("<f4")
    (runtime/"NeckBasis_G.bin").write_bytes(G.tobytes())
    tau,poly=basis.compute_cotangent_harmonic_neck_coord(p,faces,geom["protected"],geom["edge"],free)
    scale=.868 if gender=="male" else .960
    dz=.52 if gender=="male" else 0.
    delta,meta=basis.build_24_channel_sculpt_basis(parts,mapping>=1000,float(p[collar,2].max()),
                  tau[weld],poly,scale_f=scale,piv_cal=basis.CANON_HEAD_PIVOT,dz_cal=dz)
    # Fair HeadScale across the free cervical shell via pure harmonic Dirichlet extension
    # (`u = 0` on collar, `u = rigid_skull` on protected skull), followed by light biharmonic relaxation:
    # - Satisfies the discrete maximum principle with ZERO second-derivative S-bend (`d^2u/dtau^2 = 0`),
    # - Eliminates BOTH the tau=0.65 knee AND the mid-neck compression bulge under negative HeadScale
    #   so a strictly concave `)` neutral neck stays strictly concave `)` after AutoProp fitting!
    u_hs = np.zeros((len(p), 3), dtype=np.float64)
    u_hs[weld] = delta[0][0]
    u_hs[collar] = 0.0
    prot_ids = np.flatnonzero(geom["protected"]).astype(int)
    fixed_hs = np.union1d(prot_ids, collar).astype(int)
    movable_hs = np.setdiff1d(free, fixed_hs).astype(int)
    if len(movable_hs) > 0:
        W_hs, L2_hs = basis.assemble_cotangent_laplace_and_biharmonic(p, faces)
        u_harm = u_hs.copy()
        u_harm[movable_hs] = spsolve(
            W_hs[movable_hs][:, movable_hs].tocsc(),
            -W_hs[movable_hs][:, fixed_hs] @ u_hs[fixed_hs],
        )
        # Light biharmonic bending relaxation (collar & protected skull strictly pinned)
        a_hs, b_hs, c_hs = p[faces].transpose(1, 0, 2)
        ar_hs = np.linalg.norm(np.cross(b_hs - a_hs, c_hs - a_hs), axis=1) / 6.0
        m_hs = np.bincount(faces.ravel(), weights=np.repeat(ar_hs, 3), minlength=len(p)).clip(1e-8)
        r_hs = float(np.linalg.norm(p[collar, :2] - p[collar, :2].mean(axis=0), axis=1).mean())
        sm_hs = (0.14 * r_hs) ** 4 * L2_hs.tocsr()[movable_hs]
        sys_hs = (sparse.diags(m_hs[movable_hs]) + sm_hs[:, movable_hs]).tocsc()
        u_hs = u_harm.copy()
        u_hs[movable_hs] += spsolve(sys_hs, -(sm_hs @ u_harm))
        delta[0][0][:] = u_hs[weld]
        delta[0][8][:] = delta[0][0][geom["scalp_map"]]
    # The actor's body owns the bottom ring. Translate the complete cranium
    # and all rigid subparts, blending only through the cervical shell.
    neck_height = np.clip(tau[weld], 0., 1.)
    neck_height = neck_height**2 * (3. - 2. * neck_height)
    for displacement in delta[1]:
        displacement[:] = (0., 0., 1.)
    delta[1][0][:, 2] = neck_height
    # Retain the range saved by older sliders when distributing the same
    # physical travel more evenly over the surface.
    old_height,old_girth=delta[1][0].copy(),delta[2][0].copy()
    height,previous_width,girth=fair_neck_channels(geom,tau,delta[2][0],poly)
    delta[1][0][:,2]=height
    delta[2][0][:,:2]=girth
    # Keep the whole shell oriented even when both sliders reach opposite corners at once.
    # Scale the two fields together to preserve their authored shape and fixed end rings.
    pos=parts[0]["pos"].astype(float)
    tri=parts[0]["faces"]
    shell_faces=tri[np.any((mapping[tri]>=0)&(mapping[tri]<len(free)),axis=1)]
    ref=np.cross(pos[shell_faces[:,1]]-pos[shell_faces[:,0]],pos[shell_faces[:,2]]-pos[shell_faces[:,0]])
    nondeg=np.linalg.norm(ref,axis=1)>1e-6
    shell_faces,ref=shell_faces[nondeg],ref[nondeg]
    area2=(ref*ref).sum(1)
    def min_area(scale, fields):
        smallest=1.
        for length,width in ((1,1),(1,-1),(-1,1),(-1,-1)):
            sample=pos+2.45*scale*(length*fields[0]+width*fields[1])
            normal=np.cross(sample[shell_faces[:,1]]-sample[shell_faces[:,0]],sample[shell_faces[:,2]]-sample[shell_faces[:,0]])
            smallest=min(smallest,float(np.min((ref*normal).sum(1)/area2)))
        return smallest
    def safe_range(fields,limit):
        if min_area(limit,fields)>=.20:
            return limit
        low,high=0.,limit
        for _ in range(16):
            mid=(low+high)*.5
            if min_area(mid,fields)>=.20:low=mid
            else:high=mid
        return low
    previous = delta[2][0].copy()
    previous[:,:2] = previous_width
    limit = safe_range((delta[1][0],previous), safe_range((old_height,old_girth),1.))
    # Preserve the physical travel of the length control on existing faces. If
    # an unusual head cannot support the full width correction, reduce only the
    # change of width until the original combined slider limits remain safe.
    def safe_width(initial, adjusted):
        if min_area(limit,(delta[1][0],adjusted)) >= .20:
            return adjusted
        adjustment = adjusted - initial
        low, high = 0., 1.
        for _ in range(16):
            mid = (low + high) * .5
            if min_area(limit,(delta[1][0],initial + mid*adjustment)) >= .20:
                low = mid
            else:
                high = mid
        return initial + low*adjustment
    width = safe_width(previous, delta[2][0])
    nape = nape_girth_adjustment(geom, tau, poly)
    delta[2][0][:] = safe_width(width, width*(1.+nape[:,None]))
    delta[1][8][:] = delta[1][0][geom["scalp_map"]]
    delta[2][8][:] = delta[2][0][geom["scalp_map"]]
    eyes.synchronize_subpart_sculpt_deltas(parts,delta,geo["eyeedge_bind"],geo["lash_bind"],geo["head_faces"])
    for i,part in enumerate(parts):
        if part["name"] in facial_bindings:
            idx,w=facial_bindings[part["name"]]
            for channel in delta:
                channel[i][:]=np.einsum("ij,ijk->ik",w,channel[0][idx])
    for channel in (1,2):
        for arr in delta[channel]:arr*=limit
    shell_peak=float(np.max(np.linalg.norm(delta[1][0],axis=1)+np.linalg.norm(delta[2][0],axis=1)))
    if not .01<shell_peak<3.:raise ValueError(f"Neck control displacement out of model-space range: {shell_peak:g}")
    # Derive expression limits from the actual final TRI. The last three are the template's mouth/jaw limits.
    limits=eyelid_closure_limits(parts[0], eyes.load_eye_topo_masks())
    limits+=list(np.load(STANDARD/"topology/expression-limits.npy"))
    rest=np.load(basis.SRC_ATTR_NPZ)
    basis.pack_sculpt_basis_binary(runtime/"SculptBasis.bin",G.tobytes(),p[collar],basis.polyline_normalized_azimuths_xy(p[collar]),
                   p[ring1],collar_data[1],rest["bind"][0].astype(float),rest["rest"].astype(float),mapping,
                   geom["scalp_map"],parts,delta,meta["presets"],limits)
    import neck_muscle_psd
    face_sh = basis.parse_sse_skinned_nif(directory/(parts[0]["name"]+".nif"))[0]
    dna_mesh = (Path(scratch)/"dna"/"mesh-0.agymesh") if scratch is not None else None
    rig_shift = origin.get("rig_shift") if isinstance(origin, dict) else None
    psd_report = neck_muscle_psd.bake_neck_muscle_psd(
        runtime/"NeckMusclePSD.bin",
        face_sh["pos"], face_sh["tris"], face_sh["uv"],
        mapping, geo["neck_tau_render"], gender,
        ear_pts=geo.get("ear_phys_pts"),
        dna_agymesh=dna_mesh if (dna_mesh and dna_mesh.is_file()) else None,
        scale_f=scale, dz_extra=dz, rig_shift=rig_shift, head_frame=(origin or {}).get("head_frame"),
    )
    drift=float(np.max(np.linalg.norm(p[collar]-collar_data[0],axis=1)))
    shield=geom["protected"][weld]
    jaw_max=max(float(np.abs(delta[1][0][shield]-[0.,0.,limit]).max()),
                float(np.abs(delta[2][0][shield]).max()))
    ring_delta=max(float(np.abs(delta[i][0][mapping>=1000]).max()) for i in (1,2))
    if drift>1e-4 or ring_delta>1e-7 or jaw_max>1e-7:
        raise ValueError(f"Neck endpoint mismatch: collar {drift:g}/{ring_delta:g}, rigid face {jaw_max:g}")
    return {"neck_ring_error":drift,"neck_control_protected_max":jaw_max,"protected_vertices":int(shield.sum()),
            "neck_length_per_unit":limit,"neck_length_slider_span":4*limit,"neck_collar_displacement":ring_delta,
            "neck_sculpt_scale":limit,"neck_sculpt_peak":shell_peak,"min_signed_shell_area_ratio":min_area(1.,(delta[1][0],delta[2][0])),
            "green_shape":list(G.shape),"channels":len(delta),"vertices_by_part":{v["name"]:v["nv"] for v in parts},
            "neck_muscle_psd":psd_report}
