"""Build a small, invisible FSMP contact surface from this receiver's emitted head."""
import struct
from environment import STANDARD
import topology
import numpy as np
from PIL import Image
from scipy.spatial import cKDTree
import build_agy_m3_neck_and_sculpt_basis as mesh
import nif_sections as nif


def shell(meshes,prefix):
    face,scalp,eyes=[mesh.parse_sse_skinned_nif(meshes/(prefix+"_"+role+".nif"))[0]
                     for role in ("Face","Scalp","Eyes")]
    with np.load(topology.EYE_REGIONS_NPZ) as masks:
        outer=face["tris"][np.all(masks["outer_face_island_mask"][face["tris"]],axis=1)]
    triangles=np.concatenate((face["pos"][outer],scalp["pos"][scalp["tris"]],eyes["pos"][eyes["tris"]]))
    centre=(scalp["pos"].min(0)+scalp["pos"].max(0))*.5
    centre[2]=eyes["pos"][:,2].mean()
    sides=40
    elevations=np.deg2rad(np.linspace(-63,83,19))
    directions=np.array([(np.cos(el)*np.cos(az),np.cos(el)*np.sin(az),np.sin(el))
                         for el in elevations for az in np.arange(sides)*2*np.pi/sides]+[(0.,0.,1.)])
    # All rays start inside the actual skull. Take the outermost skin/scalp hit
    # so both eyelids and protruding features participate in the contact envelope.
    # Ray/triangle tests use the same immutable local frame as the emitted NIF.
    a=triangles[:,0]
    e1=triangles[:,1]-a
    e2=triangles[:,2]-a
    normal=np.cross(e1,e2)
    oa=centre-a
    distance=np.einsum("ij,ij->i",-oa,normal)
    edge_u=np.cross(oa,e2)
    edge_v=np.cross(e1,oa)
    radii=[]
    for d in directions:
        denominator=normal@d
        good=np.abs(denominator)>1.e-9
        safe=np.where(good,denominator,1.)
        u=(edge_u@d)/safe
        v=(edge_v@d)/safe
        t=distance/safe
        hits=good & (u>=-1.e-7) & (v>=-1.e-7) & (u+v<=1.0000001) & (t>0)
        radii.append(t[hits].max() if hits.any() else np.nan)
    radii=np.array(radii)
    valid=np.isfinite(radii)
    cranial=directions[:,2]>=np.sin(np.deg2rad(-45.0))
    if valid[cranial].mean()<.995 or valid.mean()<.90 or np.nanmin(radii)<2.:
        raise ValueError("Insufficient closed cranial surface for the hair contact shell")
    if not valid.all():
        _,near=cKDTree(directions[valid]).query(directions[~valid],k=3)
        radii[~valid]=np.median(radii[valid][near],axis=1)
    pos=centre+directions*radii[:,None]
    faces=[]
    for j in range(len(elevations)-1):
        for i in range(sides):
            a=j*sides+i
            b=j*sides+(i+1)%sides
            faces.extend(((a,b,a+sides),(b,b+sides,a+sides)))
    start=(len(elevations)-1)*sides
    faces.extend((start+i,start+(i+1)%sides,len(pos)-1) for i in range(sides))
    return pos,np.array(faces,dtype=np.int32),directions


def build(out,pack_id,prefix):
    meshes=out/"meshes/MetaHeadPacks"/pack_id
    pos,faces,normals=shell(meshes,prefix)
    name=prefix+"_FaceShell"
    scalp=meshes/(prefix+"_Scalp.nif")
    source=mesh.parse_sse_skinned_nif(scalp)[0]
    head_world=np.linalg.inv(source["skin_to_bone"]["NPC Head [Head]"])
    sec=nif.split_sse_nif_sections(scalp)
    blocks=sec["payloads"]
    sec["strings"][0]=name+"_Root"
    sec["strings"][4]=name
    uv=np.full((len(pos),2),.5,dtype=np.float32)
    blocks[4],blocks[6],blocks[7]=map(bytearray,nif.build_surface_skin_partition_bytes(
        bytes(blocks[4]),pos,uv,normals,faces,np.ones((len(pos),1)),[head_world]))
    if struct.unpack_from("<4I",blocks[5],12)!=(3,1,2,3):
        raise ValueError("Unexpected skull contact skin carrier")
    blocks[5]=blocks[5][:12]+struct.pack("<2I",1,3)+blocks[5][28:]
    name_offset=12+4*struct.unpack_from("<I",blocks[4],4)[0]
    struct.pack_into("<H",blocks[4],name_offset,struct.unpack_from("<H",blocks[4],name_offset)[0]|1)
    flags=16+4*struct.unpack_from("<I",blocks[8],8)[0]
    sf1,sf2=struct.unpack_from("<II",blocks[8],flags)
    struct.pack_into("<II",blocks[8],flags,sf1 & ~((1<<8)|(1<<9)),sf2 & ~1)
    tex="textures\\MetaHeadPacks\\"+pack_id+"\\FaceShell.dds"
    blocks[9]=bytearray(nif.pack_texture_set_bytes(tex,tex,num_slots=9))
    alpha_flags=12+4*struct.unpack_from("<I",blocks[10],4)[0]
    struct.pack_into("<HB",blocks[10],alpha_flags,0x1200,127)
    texture=out/"textures/MetaHeadPacks"/pack_id/"FaceShell.dds"
    texture.parent.mkdir(parents=True,exist_ok=True)
    Image.new("RGBA",(4,4),(128,128,255,0)).save(texture)
    (meshes/(name+".nif")).write_bytes(nif.pack_sse_nif_from_sections(
        sec["header_line_and_ver"],sec["exports"],sec["types"],sec["block_type_indices"],
        sec["strings"],sec["groups"],blocks,sec["footer_roots"]))

