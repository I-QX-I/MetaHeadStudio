"""Transform final tangent normals through the game's packed NIF basis for object-space studio lighting."""
from environment import STANDARD
import topology
from nif_skin_layout_v15 import layout
from raw47 import raw_shape,basis
import numpy as np

def streams(path):
    b=next(b for b in layout(path)["blocks"] if b["type"] in ("BSDynamicTriShape","BSTriShape"))
    return raw_shape(path,b["id"])[1]

def game_object_normals(path,normal_pixels):
    frame=basis(streams(path)).astype(np.float32)
    out=np.empty_like(normal_pixels[:,:,:3]);out[:]=(128,128,255)
    with np.load(topology.UV_FIELD_NPZ) as field:
        tri_id=field["triangle"];weights=field["barycentric"];triangles=field["triangles"]
        for start in range(0,len(out),32):
            rows=slice(start,start+32);ids=tri_id[rows];y,x=np.where(ids>=0)
            v=triangles[ids[y,x]]
            rot=np.einsum("ni,nijk->njk",weights[rows][y,x].astype(np.float32),frame[v])
            local=normal_pixels[rows][y,x,:3].astype(np.float32)*(2./255.)-1.
            world=np.einsum("nij,nj->ni",rot,local)
            world/=np.maximum(np.linalg.norm(world,axis=1,keepdims=True),1e-7)
            out[start+y,x]=np.rint((world*.5+.5)*255).clip(0,255).astype("uint8")
    with np.load(topology.FACE_LOOKUP_NPZ) as gutter:
        flat=out.reshape(-1,3);flat[gutter["dst"]]=flat[gutter["src"]]
    return out
