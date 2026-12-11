"""Make source-specific skin, editable makeup masks, eyes and Skyrim texture channels."""
from pathlib import Path
import json
import shutil
import struct
from environment import STANDARD
import topology
import neck_material
import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import distance_transform_edt, gaussian_filter, label, maximum_filter, shift
from scipy.sparse import coo_matrix
from scipy.sparse.linalg import spsolve
from scipy.spatial.transform import Rotation
import build_agy_m1_materials_and_subparts as dds
import build_agy_m3_neck_and_sculpt_basis as mesh
from metahead_compiler import build_color_mips, build_normal_gloss_mips
from eye_color import auto_detect_eye_profile,build_photoreal_eye_color,srgb_to_linear,linear_to_srgb


def rgba(rgb,alpha=255):
    rgb=np.asarray(rgb)
    if rgb.ndim==2: rgb=np.repeat(rgb[:,:,None],3,axis=2)
    return np.dstack([rgb,np.broadcast_to(alpha,rgb.shape[:2])]).round().clip(0,255).astype("uint8")


def png(file,size,mode="RGB"):
    with Image.open(file) as im:
        im=im.convert(mode)
        if im.size!=(size,size): im=im.resize((size,size),Image.Resampling.LANCZOS)
        return np.array(im)


def write(file,arr,kind="linear",full=True):
    mips=([arr] if not full else (build_normal_gloss_mips(arr) if kind=="normal" else build_color_mips(arr,linear_rgb=kind=="color")))
    return dds.compress_bc7_from_levels(mips,file)


def soft_step(a,b,x):
    y=np.clip((x-a)/np.maximum(b-a,1e-6),0.,1.)
    return y*y*(3.-2.*y)


def rgb_to_oklab(rgb255):
    lin=srgb_to_linear(np.clip(rgb255.astype(np.float32)/255.,0.,1.))
    m1=np.array([[.4122214708,.2119034982,.0883024619],
                 [.5363325363,.6806995451,.2817188376],
                 [.0514459929,.1073969566,.6299787005]],dtype=np.float32)
    m2=np.array([[.2104542553,1.9779984951,.0259040371],
                 [.7936177850,-2.4285922050,.7827717662],
                 [-.0040720468,.4505937099,-.8086757660]],dtype=np.float32)
    return np.cbrt(np.maximum(lin@m1,0.))@m2


def _harmonic_inpaint_rgb(img_f32,mask):
    """Exact 2D discrete Laplace (harmonic) inpainting across all 3 channels."""
    if not mask.any():return img_f32.copy()
    h,w,c=img_f32.shape
    m=mask.copy()
    m[0,:]=m[-1,:]=m[:,0]=m[:,-1]=False
    ys,xs=np.nonzero(m)
    n=len(ys)
    if n==0:return img_f32.copy()
    idx_map=np.full((h,w),-1,dtype=np.int32)
    idx_map[ys,xs]=np.arange(n,dtype=np.int32)
    rows=[np.arange(n,dtype=np.int32)]
    cols=[np.arange(n,dtype=np.int32)]
    vals=[np.full(n,4.,dtype=np.float64)]
    rhs=np.zeros((n,c),dtype=np.float64)
    for dy,dx in ((-1,0),(1,0),(0,-1),(0,1)):
        ny,nx=ys+dy,xs+dx
        nb=idx_map[ny,nx]
        inside=nb>=0
        if inside.any():
            rows.append(np.nonzero(inside)[0].astype(np.int32))
            cols.append(nb[inside])
            vals.append(np.full(int(inside.sum()),-1.,dtype=np.float64))
        outside=~inside
        if outside.any():
            rhs[outside]+=img_f32[ny[outside],nx[outside]]
    A=coo_matrix((np.concatenate(vals),(np.concatenate(rows),np.concatenate(cols))),shape=(n,n)).tocsc()
    sol=spsolve(A,rhs)
    out=img_f32.copy()
    out[ys,xs]=sol.astype(np.float32)
    return out


def extend_neck_skin(base):
    """Replace neutral UV-background padding outside DCC neck islands in a race/skin-tone-agnostic way."""
    rows=base[1490:].astype(np.float32)
    lab=rgb_to_oklab(rows)
    with np.load(topology.UV_FIELD_NPZ) as field:
        valid_uv=field["triangle"][1490:]>=0
    ref_mask=np.zeros(rows.shape[:2],dtype=bool)
    ref_mask[:85,:]=True
    ref_mask&=valid_uv
    if not ref_mask.any():ref_mask[:85,:]=True
    ref_lab=np.median(lab[ref_mask],axis=0)
    ref_dist=np.linalg.norm(lab[ref_mask]-ref_lab[None,:],axis=1)
    ref_mad=max(float(np.percentile(ref_dist,90)),0.018)
    d_lab=np.linalg.norm(lab-ref_lab[None,None,:],axis=2)
    sat=rows.max(axis=2)-rows.min(axis=2)
    ref_sat=float(np.median(sat[ref_mask]))
    lab_thresh=max(0.075,3.2*ref_mad)
    is_padding=(d_lab>lab_thresh)|((ref_sat>14.)&(sat<min(10.,0.35*ref_sat))&(d_lab>0.040))
    is_padding[:150,:]=False
    healthy=(~is_padding)&(valid_uv|(np.arange(len(rows))[:,None]<150))
    if not healthy.any() or not is_padding.any():return
    nearest=distance_transform_edt(~healthy,return_distances=False,return_indices=True)
    pigment=gaussian_filter(rows[tuple(nearest)],(6.,6.,0))
    y_ramp=soft_step(1490.,1680.,np.arange(1490,len(base),dtype=np.float32))[:,None]
    mix=np.clip(gaussian_filter(is_padding.astype(np.float32),(3.,3.))*y_ramp*1.15,0.,1.)
    base[1490:]=np.rint(rows*(1.-mix[:,:,None])+pigment*mix[:,:,None]).clip(0,255).astype("uint8")


def extend_neck_normal(normal):
    """Fade the source UV padding only where the neck solver assigned new texture coordinates."""
    with np.load(topology.UV_FIELD_NPZ) as field:
        face=field["triangle"]
        y,x=np.where((face>=0) & field["neck_triangles"][np.maximum(0,face)])
        ids=field["triangles"][face[y,x]]
        origin=(field["vertex_original_uv"][ids] * field["barycentric"][y,x]).sum(1)
        toward_original=field["attributes"][y,x,1]
    keep=origin+(1.-origin)*soft_step(.62,.97,toward_original)
    changed=keep<.999999
    y,x=y[changed],x[changed]
    keep=keep[changed,None]
    n=normal[y,x].astype(np.float32)*(2./255.)-1.
    n[:,:2]*=keep
    n[:,2:3]=n[:,2:3]*keep+1.-keep
    n/=np.maximum(np.linalg.norm(n,axis=1,keepdims=True),1e-8)
    normal[y,x]=np.rint((n*.5+.5)*255).clip(0,255).astype(np.uint8)


def scalp_texture(shape,color):
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import dijkstra
    from scipy.ndimage import distance_transform_edt
    verts,reverse=np.unique(np.round(shape["pos"],4),axis=0,return_inverse=True)
    f=reverse[shape["tris"]]
    edges=np.sort(np.vstack((f[:,[0,1]],f[:,[1,2]],f[:,[2,0]])),axis=1)
    edges,counts=np.unique(edges,axis=0,return_counts=True)
    ring=np.unique(edges[counts==1])
    lengths=np.linalg.norm(verts[edges[:,0]]-verts[edges[:,1]],axis=1)
    adj=coo_matrix((lengths,(edges[:,0],edges[:,1])),shape=(len(verts),len(verts))).tocsr()
    distance=dijkstra(adj,directed=False,indices=ring,min_only=True)[reverse]
    n=512; field=np.zeros((n,n),np.float32);hit=np.zeros((n,n),bool)
    for tri in shape["tris"]:
        uv=np.clip(shape["uv"][tri],0,1)*(n-1)
        lo=np.floor(uv.min(0)).astype(int);hi=np.ceil(uv.max(0)).astype(int)
        y,x=np.mgrid[lo[1]:hi[1]+1,lo[0]:hi[0]+1]
        M=(uv[1:]-uv[0]).T
        if abs(np.linalg.det(M))<1e-8:continue
        b=(np.stack([x,y],axis=-1)-uv[0])@np.linalg.inv(M).T
        w=np.dstack((1-b.sum(-1),b));inside=w.min(-1)>=-.0001
        yy,xx=y[inside],x[inside]
        field[yy,xx]=w[inside]@distance[tri];hit[yy,xx]=True
    if not hit.any():raise ValueError("Scalp has no usable UV coverage")
    idx=distance_transform_edt(~hit,return_distances=False,return_indices=True)
    d=field[tuple(idx)]
    rng=np.random.default_rng(5356)
    y,x=np.mgrid[:n,:n]
    noise=rng.normal(0,1,(n,n))
    strand=gaussian_filter(noise,(2.8,.46))
    broken=gaussian_filter(noise,(4.,1.1))
    a=soft_step(.40,3.30,d+broken*.9)
    c=np.array(color)*(.57+strand[:,:,None]*.095)
    return rgba(c,a*216)


def separate_brows(base,face=None):
    """Landmark-anchored OKLab 2D brow separation with 3-channel harmonic skin inpainting,
    forehead pore-grain preservation, and unclamped BrowAtlas_4Styles extraction."""
    prot=np.load(topology.EYE_REGIONS_NPZ)
    if face is not None and "uv" in face:
        uv=np.asarray(face["uv"],dtype=np.float32)
    else:
        uv=np.load(topology.BINDS_NPZ)["uv_top_left"].astype(np.float32)

    y0,y1,x0,x1=512,768,512,1536
    patch=base[y0:y1,x0:x1].astype(np.float32)
    H,W=patch.shape[:2]
    yy,xx=np.mgrid[0:H,0:W].astype(np.float32)
    gx,gy=xx+x0,yy+y0

    side_regions={}
    eyelid_guard=np.ones((H,W),dtype=np.float32)
    for side in ("right","left"):
        rim=uv[prot[f"lid_rim_ring3_{side}_upper"]]*2048.
        order=rim[:,0].argsort()
        rx,ry=rim[order,0],rim[order,1]
        u_lo,u_hi=float(rx[0]),float(rx[-1])
        u_mid=0.5*(u_lo+u_hi)
        eye_w=max(u_hi-u_lo,80.)
        rim_y_x=np.interp(gx[0],rx,ry).astype(np.float32)[None,:]
        if side=="right":
            bx_lo=max(x0+8.,u_lo-0.85*eye_w)
            bx_hi=min(1018.,u_hi+0.52*eye_w)
        else:
            bx_lo=max(1030.,u_lo-0.52*eye_w)
            bx_hi=min(x1-8.,u_hi+0.85*eye_w)
        # Clear arched upper-eyelid crease peak (~100px above lid rim over eye center)
        dome=np.exp(-((gx-u_mid)/(0.62*eye_w))**2)
        y_top=rim_y_x-208.
        y_bot=rim_y_x-(74.+26.*dome)
        horiz=soft_step(bx_lo-10.,bx_lo+14.,gx)*(1.-soft_step(bx_hi-14.,bx_hi+10.,gx))
        vert=soft_step(y_top-10.,y_top+12.,gy)*(1.-soft_step(y_bot-8.,y_bot+6.,gy))
        side_regions[side]=horiz*vert
        eyelid_guard=np.minimum(eyelid_guard,1.-soft_step(y_bot-4.,y_bot+5.,gy))

    # Fast 1/4-resolution harmonic baseline skin surface across the brow band
    env_all=np.maximum(side_regions["right"],side_regions["left"])
    patch_ds=patch.reshape(H//4,4,W//4,4,3).mean(axis=(1,3))
    mask_ds=env_all.reshape(H//4,4,W//4,4).max(axis=(1,3))>0.22
    s_base_ds=_harmonic_inpaint_rgb(patch_ds,mask_ds)
    s_base=np.stack([np.asarray(Image.fromarray(s_base_ds[...,ch]).resize((W,H),Image.Resampling.BICUBIC),dtype=np.float32)
                     for ch in range(3)],axis=-1)
    s_base=gaussian_filter(s_base,(2.5,4.0,0.))

    # Perceptual OKLab contrast (handles dark, brown, red, blonde, and non-human skin tones)
    lab_p=rgb_to_oklab(patch)
    lab_s=rgb_to_oklab(s_base)
    dL_dark=np.maximum(0.,lab_s[...,0]-lab_p[...,0])
    dL_light=np.maximum(0.,lab_p[...,0]-lab_s[...,0])
    dC=np.hypot(lab_p[...,1]-lab_s[...,1],lab_p[...,2]-lab_s[...,2])
    brow_sig=np.maximum(dL_dark,0.85*np.sqrt(dL_dark**2+(0.75*dL_light)**2+(1.35*dC)**2))

    final_mask=np.zeros((H,W),dtype=bool)
    alpha_full=np.zeros((H,W),dtype=np.float32)
    for side in ("right","left"):
        reg=side_regions[side]
        in_reg=(reg>0.20)&(eyelid_guard>0.5)
        seed=in_reg&((dL_dark>0.024)|(brow_sig>0.040))
        density=gaussian_filter(seed.astype(np.float32),(5.,10.))
        core_cand=(density>0.18)&in_reg
        lbl,n_cc=label(core_cand)
        core=np.zeros((H,W),dtype=bool)
        for ci in range(1,n_cc+1):
            comp=(lbl==ci)
            if int(comp.sum())<320:continue
            _,cx=np.nonzero(comp)
            if int(cx.max()-cx.min()+1)<35:continue
            if float(np.percentile(brow_sig[comp],90))<0.045:continue
            core|=comp
        if not core.any():continue
        dist_aniso=distance_transform_edt(~core,sampling=(1.0,0.45))
        halo_zone=(dist_aniso<=20.)&(reg>0.03)&(eyelid_guard>0.35)
        detected=core|(halo_zone&((dL_dark>0.007)|(brow_sig>0.015)))
        grown=(distance_transform_edt(~detected,sampling=(1.15,0.90))<=5.5)&(reg>0.01)&(eyelid_guard>0.25)
        final_mask|=grown
        a_scale=max(float(np.percentile(brow_sig[core],95)),0.14)
        a_side=(np.clip((brow_sig-0.010)/a_scale,0.,0.94)*soft_step(0.02,0.25,reg)
                *(distance_transform_edt(~detected)<=3.0))
        alpha_full=np.maximum(alpha_full,a_side)

    if final_mask.any():
        patch_lin=srgb_to_linear(np.clip(patch/255.,0.,1.))
        fill_lin=_harmonic_inpaint_rgb(patch_lin,final_mask)
        fill_rgb=linear_to_srgb(np.clip(fill_lin,0.,1.))*255.
        # Transfer authentic high-frequency pore detail from clean supra-brow forehead band
        hp_all=patch-gaussian_filter(patch,(3.5,3.5,0.))
        fore_strip=hp_all[6:62].copy()
        fore_std=float(np.std(fore_strip))
        fore_strip=np.clip(fore_strip,-2.2*max(fore_std,1.),2.2*max(fore_std,1.))
        tiled_hp=np.concatenate([fore_strip,fore_strip[::-1],fore_strip,fore_strip[::-1],fore_strip],axis=0)[:H]
        blend_w=np.clip(gaussian_filter(final_mask.astype(np.float32),(2.,2.))*1.15,0.,1.)*eyelid_guard
        inpainted=np.clip(fill_rgb+0.65*tiled_hp*blend_w[:,:,None],0.,255.)
        out_patch=patch*(1.-blend_w[:,:,None])+inpainted*blend_w[:,:,None]
    else:
        out_patch=patch

    clean=base.copy()
    clean[y0:y1,x0:x1]=np.rint(out_patch).clip(0,255).astype(np.uint8)
    alpha_full=gaussian_filter(alpha_full,(0.7,0.7))
    pos_a=alpha_full[alpha_full>0.15]
    if len(pos_a)>=64:
        thresh=float(np.percentile(pos_a,85))
        strong=alpha_full>=max(thresh,0.15)
        a_s=np.clip(alpha_full[strong],0.35,0.98)[:,None]
        est_pig=(patch[strong]-(1.-a_s)*out_patch[strong])/a_s
        pigment=np.clip(np.median(est_pig,axis=0),12.,235.)
    else:
        pigment=np.array([52.,38.,31.],dtype=np.float32)
    atlas=np.zeros((1024,1024,4),np.uint8)
    for style,amount in enumerate([1.,.72,1.12,.88]):
        variant=alpha_full if style<2 else shift(alpha_full,(0 if style==2 else -2,0),order=1)
        atlas[style*256:(style+1)*256]=rgba(np.broadcast_to(pigment,patch.shape),np.clip(variant*amount,0,.94)*255)
    return clean,atlas


def smoky_shadow_tile(uv, regions, size=512):
    """Build one authoring atlas plane around each actual upper and lower lid."""
    yy,xx=(np.mgrid[:size,:size].astype(np.float32)+.5)/size
    x=.125+.75*xx
    y=.125+.6875*yy
    shadow=np.zeros_like(x)
    for side in ("left","right"):
        medial,lateral=uv[regions["canthus_"+side+"_medial_lateral"]]
        span=abs(lateral[0]-medial[0])
        if span<1e-5:
            raise ValueError("The eye corners coincide in the makeup UV")
        t=(x-medial[0])/(lateral[0]-medial[0])
        outward=np.clip(t,0.,1.)
        ends=soft_step(-.10,.20,t)*(1.-soft_step(.93,1.24,t))
        for margin in ("upper","lower"):
            arc=uv[regions["lid_rim_ring3_"+side+"_"+margin]]
            arc=arc[np.argsort(arc[:,0])]
            edge=np.interp(x[0],arc[:,0],arc[:,1])[None,:]
            distance=edge-y if margin=="upper" else y-edge
            if margin=="upper":
                width=span*(.20+.18*outward)
                strength=.69+.24*outward
            else:
                width=span*(.087+.12*outward)
                strength=.33+.32*outward
            # A soft outer corner links the two sweeps without painting across the tear duct.
            coverage=np.exp(-np.square((distance-.17*width)/width))
            coverage*=soft_step(-.09*span,.015*span,distance)*ends*strength
            shadow=np.maximum(shadow,coverage)
    return np.rint(np.clip(shadow,0.,1.)*255.).astype(np.uint8)


def makeup(face,base,gender,override):
    n=2048
    pos=face["pos"].astype(np.float32)
    uv=face["uv"]
    prot=np.load(topology.EYE_REGIONS_NPZ)
    y,x=(np.mgrid[:n,:n].astype(np.float32)+.5)/n
    mask=np.zeros((n,n,4),np.float32)

    # A soft multiscale pigment transfer follows skin detail. Fixed fields keep
    # the bake reproducible and leave the two sides naturally distinct.
    rng=np.random.default_rng(917)
    def grain(size):
        tile=rng.normal(0,1,(size,size)).astype(np.float32)
        return np.asarray(Image.fromarray(tile).resize((n,n),Image.Resampling.BICUBIC))
    luma=base[:,:,0].astype(np.float32)*.30+base[:,:,1]*.59+base[:,:,2]*.11
    pigment=np.clip(.93+.043*grain(57)+.022*grain(289)+.003*(luma-gaussian_filter(luma,3)),.72,1.08)
    lip=png(STANDARD/"materials/standard-regions.png",n,"RGBA")[:,:,0].astype(np.float32)/255
    red=base[:,:,0].astype(np.float32)-base[:,:,1]
    mask[:,:,0]=np.clip(gaussian_filter(lip,.9)*(.78+.22*soft_step(9,32,red)),0,1)

    lower=np.zeros_like(lip)
    for side in ("left","right"):
        for which in ("upper","lower"):
            rim=uv[prot[f"lid_rim_ring3_{side}_{which}"]]
            order=rim[:,0].argsort()
            xp,yp=rim[order,0],rim[order,1]
            lo,hi=xp[0],xp[-1]
            span=np.clip((x-lo)/(hi-lo),0,1)
            toward_temple=span if side=="left" else 1-span
            horizontal=soft_step(lo-.001,lo+.009,x)*(1-soft_step(hi-.009,hi+.001,x))
            ridge=np.interp(x[0],xp,yp).astype(np.float32)[None,:]
            if which=="upper":
                width=.008+.019*toward_temple
                h=ridge-y
                shadow=horizontal*np.exp(-((h-.35*width)/width)**2)*soft_step(-.002,.003,h)
                mask[:,:,1]=np.maximum(mask[:,:,1],shadow*(.49+.51*toward_temple)*pigment)
                line=horizontal*np.exp(-((h-.0015)/(.0012+.0015*toward_temple))**2)
                mask[:,:,2]=np.maximum(mask[:,:,2],line*pigment)
            else:
                lower=np.maximum(lower,horizontal*np.exp(-((y-ridge-.0017)/.0027)**2)*pigment)

    # Nose shadows follow the transverse slope of the actual exported bridge.
    # The centreline and eye scale use the pack's own neutral surface.
    tri=face["tris"]
    area=np.cross(pos[tri[:,1]]-pos[tri[:,0]],pos[tri[:,2]]-pos[tri[:,0]])
    normals=np.zeros_like(pos)
    for i in range(3):np.add.at(normals,tri[:,i],area)
    normals/=np.maximum(np.linalg.norm(normals,axis=1,keepdims=True),1e-8)
    ends=[pos[prot["canthus_"+side+"_medial_lateral"]] for side in ("left","right")]
    eye_span=abs(ends[0][0,0]-ends[1][0,0])
    if eye_span<1e-4:raise ValueError("Eye landmarks coincide on this face")
    eye_z=.5*(ends[0][0,2]+ends[1][0,2])
    eye_x=.5*(ends[0][0,0]+ends[1][0,0])
    # A chain on the known standard topology, from brow root to tip, samples
    # both the lateral drift and the physical length of each character's nose.
    def nearest(u,v):return np.argmin(np.square(uv-np.array([u,v])).sum(1))
    mid=pos[[nearest(.5,v) for v in np.linspace(.329,.475,25)]]
    order=mid[:,2].argsort()
    nose_center=np.interp(pos[:,2],mid[order,2],mid[order,0])
    h=(pos[:,2]-mid[-1,2])/max(.001,mid[0,2]-mid[-1,2])
    flank=(pos[:,0]-nose_center)/eye_span
    spread=.14+.095*soft_step(.48,1.05,h)+.025*(1-soft_step(.0,.22,h))
    outward=normals[:,0]*np.sign(flank)
    span=soft_step(-.02,.22,h)*(1-soft_step(.85,1.09,h))
    front=soft_step(.15,.55,normals[:,1])
    nose=span*np.exp(-((np.abs(flank)-spread)/(.095+.055*np.clip(h,0,1)))**2)
    nose*=soft_step(.13,.69,outward)*front
    highlight=span*np.exp(-(flank/(.065+.035*soft_step(.4,.95,h)))**2)*soft_step(.57,.94,normals[:,1])
    # A sparse, softly joined cheek sweep from the apple toward the temple.
    lateral=np.abs(pos[:,0]-eye_x)/eye_span
    level=(pos[:,2]-eye_z)/eye_span
    cheek_curve=-.69+.24*(lateral-.9)+.25*np.maximum(lateral-1.,0)**2
    cheek_gate=soft_step(.35,.75,lateral)*(1-soft_step(1.25,1.79,lateral))*front
    cheek=cheek_gate*np.exp(-((level-cheek_curve)/(.22+.13*np.exp(-((lateral-.96)/.32)**2)))**2)
    jaw=cheek_gate*np.exp(-((level-cheek_curve+.26)/.25)**2)*(.32+.64*soft_step(.1,.83,np.abs(normals[:,0])))
    under=np.zeros(len(pos),np.float32)
    for side in ("left","right"):
        lid=pos[prot["lid_rim_ring3_"+side+"_lower"]]
        li=lid[:,0].argsort()
        lx=lid[li,0];lz=lid[li,2];sx=pos[:,0]
        t=(sx-lx[0])/max(.001,lx[-1]-lx[0])
        fall=(np.interp(sx,lx,lz)-pos[:,2])/eye_span
        under=np.maximum(under,soft_step(0,.19,t)*(1-soft_step(.84,1.,t))*
                         np.exp(-((fall-.135)/.090)**2)*front)
    # Limit each field to exterior facial skin. Rasterization uses the same
    # per-texel triangles and barycentric weights as the released standard UV.
    front_uv=soft_step(.24,.30,uv[:,1])*(1-soft_step(.57,.63,uv[:,1]))*prot["outer_face_island_mask"]
    values=np.stack((nose,jaw,under,highlight,cheek),axis=1)*front_uv[:,None]
    painted=np.zeros((n,n,5),np.float32)
    with np.load(topology.UV_FIELD_NPZ) as field:
        ids=field["triangle"]
        bary=field["barycentric"]
        corners=values[tri]
        for row in range(0,n,96):
            sl=slice(row,min(row+96,n))
            ids_strip=ids[sl]
            valid=(ids_strip>=0)
            painted[sl][valid]=np.einsum("nt,ntc->nc",bary[sl][valid],corners[ids_strip[valid]])
    painted*=pigment[:,:,None]
    contour=np.clip(painted[:,:,:4],0,1)
    mask[:,:,3]=painted[:,:,4]*.86
    mask=np.clip(mask,0,1)
    if override:
        mask=png(override,n,"RGBA").astype(np.float32)/255.
    # The shader reads extended masks inside this UV box.
    box=(256,256,1792,1664)
    def sample(channel, size):
        # Each channel is an independent mask, including alpha. RGBA resizing would
        # premultiply lip/eye masks by cheek coverage and erase them.
        plane=Image.fromarray(np.rint(np.clip(channel,0,1)*255).astype(np.uint8))
        return np.asarray(plane.crop(box).resize((size,size),Image.Resampling.LANCZOS))

    contour_image=np.stack([sample(c,1024) for c in contour.transpose(2,0,1)],axis=-1)
    atlas=np.zeros((1024,1024,4),np.uint8)
    def tile(row,col,channels):
        atlas[row*512:(row+1)*512,col*512:(col+1)*512]=np.stack([sample(c,512) for c in channels],axis=-1)
    lip,shadow,liner,blush=mask.transpose(2,0,1)
    outer=soft_step(.077,.158,np.abs(x-.5))
    tile(0,0,[shadow,shadow**1.65,np.clip(shift(shadow,(-3,0),order=1)*(.32+1.3*outer),0,1),
              np.maximum(shadow**.87*(.4+.6*outer),lower*.32*outer)])
    atlas[:512,:512,3]=np.maximum(atlas[:512,:512,3],smoky_shadow_tile(uv,prot))
    tile(0,1,[liner,liner**1.9,np.maximum(liner,lower*.76),lower])
    # Preserve source lip borders and vary the silhouette and distance from its centerline.
    lip_large=maximum_filter(lip,size=9)
    lip_rows=np.sum(lip,axis=1)
    lip_mid=float(np.dot(lip_rows,np.arange(n))/(n*max(1,lip_rows.sum())))
    tile(1,0,[lip,lip*np.exp(-((y-lip_mid)/.009)**2),
              lip*(.35+.65*np.exp(-((np.abs(x-.5)-.016)/.021)**2)),gaussian_filter(lip_large,1.5)])
    swept=shift(blush,(-14,0),order=1)*(.48+.52*soft_step(.065,.20,np.abs(x-.5)))
    bridge=contour[:,:,0]*.34+contour[:,:,3]*.23
    tile(1,1,[blush,shift(blush,(-21,0),order=1),swept**1.26,np.maximum(blush*.67,bridge)])
    return np.rint(mask*255).clip(0,255).astype(np.uint8),atlas,contour_image


def face_markings():
    """Paint the three optional markings at the shader's face-box coordinates."""
    from scipy.interpolate import PchipInterpolator
    from scipy.ndimage import gaussian_filter
    atlas=np.zeros((1024,1024,4),np.uint8)
    rng=np.random.default_rng(6183)
    # UV controls with nib pressure: forehead petals, a cheek brushstroke,
    # and a small curved vine. Each lifted end narrows independently.
    strokes=[
        ((151,50,48),[
            [(.500,.292,.10),(.496,.283,.90),(.499,.270,.66),(.501,.258,.06)],
            [(.498,.285,.12),(.485,.279,.72),(.477,.268,.07)],
            [(.501,.286,.18),(.511,.279,.63),(.516,.268,.06)]]),
        ((111,58,52),[
            [(.278,.429,.08),(.302,.439,1.),(.341,.468,.82),(.373,.484,.05)],
            [(.281,.448,.10),(.306,.460,.60),(.340,.485,.08)],
            [(.667,.445,.07),(.693,.429,.68),(.717,.412,.48),(.727,.405,.05)]]),
        ((122,73,58),[
            [(.32,.452,.09),(.335,.456,.72),(.35,.452,.62),(.357,.438,.05)],
            [(.343,.454,.04),(.342,.463,.63),(.334,.476,.08)],
            [(.349,.451,.06),(.355,.449,.59),(.361,.442,.09)]])]
    for idx,(tint,paths) in enumerate(strokes,1):
        canvas=Image.new("L",(1024,1024));draw=ImageDraw.Draw(canvas)
        for path in paths:
            points=np.array(path);knots=np.r_[0.,np.cumsum(np.linalg.norm(np.diff(points[:,:2],axis=0),axis=1))]
            samples=PchipInterpolator(knots,points)(np.linspace(0,knots[-1],190))
            for u,v,pressure in samples:
                x=(2048*u-256)*1024/1536;y=(2048*v-256)*1024/1408
                rad=(4.4 if idx==2 else 2.7)*pressure+.22
                draw.ellipse((x-rad,y-rad*.77,x+rad,y+rad*.77),fill=255)
        opacity=np.asarray(canvas.resize((512,512),Image.Resampling.LANCZOS)).astype(np.float32)
        fleck=rng.normal(0,1,opacity.shape)
        ink=np.clip(.86+.09*gaussian_filter(fleck,.8)+.035*fleck,.63,1.)
        tile=rgba(np.broadcast_to(tint,(512,512,3)),opacity*ink)
        x=(idx%2)*512;y=(idx//2)*512
        atlas[y:y+512,x:x+512]=tile
    return atlas


def update_face_colour_reference(buf, skin, samples):
    """Measure the bare-skin region used to adapt this albedo to each actor."""
    rgb=srgb_to_linear(skin[samples[:,0],samples[:,1],:3].astype(np.float32)/255.)
    lms=np.cbrt(np.maximum(rgb@np.array([[.4122214708,.2119034982,.0883024619],[.5363325363,.6806995451,.2817188376],[.0514459929,.1073969566,.6299787005]]),0))
    lab=lms@np.array([[.2104542553,1.9779984951,.0259040371],[.793617785,-2.428592205,.7827717662],[-.0040720468,.4505937099,-.808675766]])
    struct.pack_into("<4f",buf,28,*np.median(lab,axis=0),np.ptp(np.percentile(lab[:,0],[25,75])))


def make_neck_lut(runtime,geo,skin,soft,lookup):
    buf=bytearray(topology.NECK_QUAT_BIN.read_bytes())
    buf[56:60]=neck_material.CHART_TAG
    size,start,rows,broi,_=struct.unpack_from("<5I",buf,8)
    samples=lookup["roi"]
    update_face_colour_reference(buf, skin, samples)
    struct.pack_into("<3f",buf,44,*np.median(soft[samples[:,0],samples[:,1],:3],axis=0)/255.)
    off=64+8*(3*size+broi)+rows*size*8
    q=np.frombuffer(buf,dtype="<i2",count=rows*size*4,offset=off).reshape(rows,size,4)
    ny,nx=np.where(np.linalg.norm(q.astype(np.float32),axis=-1)>100)
    with np.load(topology.UV_FIELD_NPZ) as field:
        tri=field["triangle"][ny+start,nx]
        bary=field["barycentric"][ny+start,nx].astype(np.float32)
        verts=field["triangles"][np.maximum(tri,0)]
    for lo in range(0,len(tri),32768):
        sl=slice(lo,lo+32768)
        axes=[]
        for name in ("head_tan","head_bit","head_nrm"):
            axis=(geo[name][verts[sl]]*bary[sl,:,None]).sum(1)
            axes.append(axis/np.maximum(np.linalg.norm(axis,axis=1,keepdims=True),1e-8))
        M=np.stack(axes,axis=2)
        hand=np.where(np.linalg.det(M)<0.,-1.,1.)
        M[:,:,2]*=hand[:,None]
        u,_,vt=np.linalg.svd(M)
        flip=np.linalg.det(u@vt)<0
        u[flip,:,-1]*=-1
        rot=Rotation.from_matrix(u@vt).as_quat()
        q[ny[sl],nx[sl]]=np.rint(rot*np.where(hand[:,None]<0,16384.,32767.)).astype("<i2")
    (runtime/"Canonical_NeckBridge_QuatLUT.bin").write_bytes(buf)


def write_skin_optics(runtime, textures, face, lookup):
    """Write all fallbacks and the runtime atlas from the same registered skin surface."""
    from eye_surfaces import skin_scattering_map
    from skin_surface_field import surface_weights, write_projection
    skin_weights=surface_weights(face,512)
    soft_small=skin_scattering_map(skin_weights)
    soft=np.array(Image.fromarray(soft_small).resize((2048,2048), Image.Resampling.BILINEAR))
    flat=soft.reshape(-1,4)
    flat[lookup["dst"]]=flat[lookup["src"]]
    write(runtime/"Canonical_Soft.dds",soft,full=False)
    (textures/"subparts").mkdir(exist_ok=True,parents=True)
    write(textures/"subparts/Soft.dds",soft_small)
    write_projection(STANDARD/"materials/VanillaFaceUV_to_MetaUV.dds",runtime/"VanillaFaceUV_to_MetaUV.dds",skin_weights[...,0])
    return soft


def subparts(folder,maps,face,shell,skin,overrides=None):
    out=folder/"subparts"; out.mkdir(parents=True,exist_ok=True)
    overrides=overrides or {}
    for name,val in {"FlatNormal":(128,128,255),"NoTint":(128,128,128),"DetailBody64":(64,64,64),
                     "SubpartSpecular":(42,42,42),"Cartilage_Normal":(128,128,255),
                     "SalivaMeniscus_Normal":(128,128,253),"TearMeniscus_Normal":(128,128,253)}.items():
        write(out/(name+".dds"),rgba(np.broadcast_to(val,(64,64,3))))
    # The cartilage strip shares face UVs and reaches both ends of both lids. A solid pink
    # material paints visible triangles on the sclera. Localize tissue to the inner corners.
    import eye_barycentric_and_blink_solver as eyelids
    topo=eyelids.load_eye_topo_masks()
    size=512
    yy,xx=(np.mgrid[0:size,0:size].astype(np.float32)+.5)/size
    tissue=np.zeros((size,size),np.float32)
    for side in ("left","right"):
        cu,cv=face["uv"][int(topo[f"canthus_{side}_medial_lateral"][0])]
        tissue=np.maximum(tissue,np.exp(-(((xx-cu)/.012)**2+((yy-cv)/.008)**2)))
    pigment=np.array(Image.fromarray(skin).resize((size,size),Image.Resampling.BILINEAR),dtype=np.float32)
    pigment=.70*pigment+.30*np.array([160,85,81])
    write(out/"Cartilage_Color.dds",rgba(pigment,tissue*112),"color")
    for name,col,alpha in [("TearMeniscus_Color",(165,117,110),36),("SalivaMeniscus_Color",(158,112,107),35)]:
        write(out/(name+".dds"),rgba(np.broadcast_to(col,(64,64,3)),alpha))
    for name,key in (("Teeth_Color","teeth_color"),("Teeth_Normal","teeth_normal")):
        src=png(overrides.get(key) or (maps/(name+".png")),1024)
        write(out/(name+".dds"),rgba(src),"normal" if name.endswith("Normal") else "color")
    from eye_surfaces import write_eye_surfaces
    write_eye_surfaces(out,face,shell)


def build(spec,spec_dir,out,geo):
    pid=spec["id"]; rt=out/"SKSE/Plugins/MetaHeadPacks"/pid; tx=out/"textures/MetaHeadPacks"/pid
    rt.mkdir(parents=True,exist_ok=True); tx.mkdir(parents=True,exist_ok=True)
    static={}
    maps=STANDARD/"author/Maps" if static else spec_dir/spec["dcc"]/"Maps"
    original=png(spec_dir/static["diffuse"] if static.get("diffuse") else maps/"Head_Basecolor.png",2048)
    retouch=spec.get("skin_retouch")
    colour_space=spec.get("skin_retouch_space","game") if retouch else "source"
    exposure=1. if colour_space=="game" else spec.get("albedo_exposure",1. if static.get("diffuse") else .2822)
    source_colour=png(spec_dir/retouch,2048) if retouch else original
    if exposure==1.:
        base=source_colour.copy()
    else:
        base=np.rint(linear_to_srgb(srgb_to_linear(source_colour.astype(np.float32)/255.)*exposure)*255).astype("uint8")
    authored_albedo=spec.get("albedo_uses_extended_uv",False)
    if not authored_albedo:extend_neck_skin(base)
    lookup=np.load(topology.FACE_LOOKUP_NPZ)
    normal=png(spec_dir/static["normal"] if static.get("normal") else maps/"Head_Normal.png",2048)
    authored_normals=spec.get("normal_uses_extended_uv",False)
    if not authored_normals:extend_neck_normal(normal)
    srm=png(spec_dir/static["srmf"] if static.get("srmf") else maps/"Head_SRMF.png",2048)
    gloss=16.+(255-srm[:,:,1].astype(float))*.16
    neck_material.bake(base,normal,lookup,authored_normals,authored_albedo,
                       head=geo["head"],gloss=None if static.get("specular") else gloss)
    face_path=out/"meshes/MetaHeadPacks"/pid/(spec["node_prefix"]+"_Face.nif")
    face=mesh.parse_sse_skinned_nif(face_path)[0]
    mask,styles,contour=makeup(face,base,spec["gender"],spec_dir/spec["makeup_mask"] if spec.get("makeup_mask") else None)
    gloss=np.clip(gloss+mask[:,:,0]*.09,14,93)
    if static.get("specular"):
        gloss=np.clip(png(spec_dir/static["specular"],2048,"L").astype(float)*.28+12,12,90)
    from scalp_seam import match_material
    from preview_normals import streams
    from raw47 import basis
    from neck_chart_detail import extend as extend_nape_detail
    with np.load(topology.UV_FIELD_NPZ) as field:
        frame=basis(streams(face_path))
        if not spec.get("preserve_scalp_paint",False):
            match_material(geo["scalp_chart_edges"],face["uv"],frame,
                           base,normal,gloss,field,lookup)
        extend_nape_detail(field,face["uv"],frame,None if authored_normals else normal,
                           None if static.get("specular") else gloss,lookup)
    clean,brow=separate_brows(base,face)
    ng=rgba(normal,gloss)
    soft=write_skin_optics(rt,tx,face,lookup)
    for arr in (base,clean,ng,mask):
        flat=arr.reshape(-1,arr.shape[-1]); flat[lookup["dst"]]=flat[lookup["src"]]
    for name,arr in (("Canonical_Albedo_Browless",rgba(clean)),("Canonical_Normal_Gloss",ng),
                     ("Canonical_Makeup_Mask",mask),("BrowAtlas_4Styles",brow),("Makeup_Styles_Atlas1",styles),
                     ("Makeup_Contour_Atlas2",contour)):
        write(rt/(name+".dds"),arr,full=False)
    write(rt/"Builtin_Face_Decals.dds",face_markings(),full=False)
    write(tx/"Head_Basecolor.dds",rgba(clean if spec.get("facial_grooms",{}).get("eyebrow") else base),"color")
    write(tx/"Head_Normal.dds",ng,"normal")
    write(tx/"Head_Specular.dds",rgba(gloss))
    # Open Shaders treats a full-size _rfaos companion as a fixed material.
    # These faces use their live, per-actor gloss for advanced skin roughness;
    # explicit neutral fallback companions also take precedence over older packs.
    skin_fallback=rgba(np.broadcast_to((136,255,255),(4,4,3)),90)
    write(tx/"Head_Basecolor_rfaos.dds",skin_fallback)
    for name in ("Head_Normal_rfaos.dds","Head_Specular_rfaos.dds"):shutil.copyfile(tx/"Head_Basecolor_rfaos.dds",tx/name)
    eyes=spec_dir/static["eyes_color"] if static.get("eyes_color") else maps/"Eyes_Color.png"
    eye_style=auto_detect_eye_profile(eyes,pid)
    eye_style.update(spec.get("eye",{}))
    write(rt/"Eyes_Color.dds",build_photoreal_eye_color(eyes,eye_style),"color")
    eyes_nrm=spec_dir/static["eyes_normal"] if static.get("eyes_normal") else maps/"Eyes_Normal.png"
    write(rt/"Eyes_Normal.dds",rgba(png(eyes_nrm,1024),80),"normal")
    shutil.copyfile(rt/"Eyes_Color.dds",tx/"Eyes_Color.dds")
    shell=mesh.parse_sse_skinned_nif(out/"meshes/MetaHeadPacks"/pid/(spec["node_prefix"]+"_eyeshell.nif"))[0]
    subpart_overrides={k:spec_dir/static[k] for k in ("teeth_color","teeth_normal") if static.get(k)}
    subparts(tx,maps,face,shell,clean,overrides=subpart_overrides)
    shutil.copyfile(rt/"Eyes_Normal.dds",tx/"subparts/Eyes_Normal.dds")
    lash_src=spec_dir/static["eyelashes_color"] if static.get("eyelashes_color") else maps/"Eyelashes_Color.png"
    lash=png(lash_src,1024,"RGBA")
    write(tx/"Eyelashes_Color.dds",lash,"color")
    hair_color=spec.get("groom",{}).get("color",[88,65,48])
    scalp=mesh.parse_sse_skinned_nif(out/"meshes/MetaHeadPacks"/pid/(spec["node_prefix"]+"_Scalp.nif"))[0]
    write(tx/"ScalpDiffuse.dds",scalp_texture(scalp,hair_color),"color")
    write(tx/"ScalpNormal.dds",rgba(np.broadcast_to((128,128,255),(64,64,3))),"normal")
    make_neck_lut(rt,geo,base,soft,lookup)
    return {"skin_source":"retouch" if spec.get("skin_retouch") else ("DCC"),"resolution":2048,
            "albedo_input_space":colour_space,"applied_linear_exposure":exposure,
            "mask_max":mask.reshape(-1,4).max(axis=0).tolist(),"iris_srgb":eye_style["iris_mid_srgb"]}
