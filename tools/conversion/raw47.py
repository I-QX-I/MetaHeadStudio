"""Version-bounded independent SSE vertex streams. No guessing another format."""
from pathlib import Path
import numpy as np
from hashlib import sha256
from nif_skin_layout_v15 import layout
import struct

def sha(path):
    return sha256(Path(path).read_bytes()).hexdigest()

def raw_shape(path,shape_id):
    data=Path(path).read_bytes();l=layout(path);block=l['blocks'][shape_id];assert block['type'] in ['BSDynamicTriShape','BSTriShape'];at=block['offset'];end=at+block['size']
    def take(fmt):
        nonlocal at
        size=struct.calcsize('<'+fmt);assert at+size<=end;v=struct.unpack_from('<'+fmt,data,at);at+=size;return v[0] if len(v)==1 else v
    name=take('I');extra=take('I');assert extra<1000;extra_ids=[take('I') for _ in range(extra)];controller=take('I');avflags=take('I');transform=take('13f');collision=take('I');sphere=take('4f');skin,shader,alpha=take('III');shape_desc=take('Q');nt,nv=take('HH');size=take('I')
    assert size==0,'This skinned-only decoder requires stream in NiSkinPartition';particle=take('I');assert particle==0
    dyn=None;dynoffset=None
    if block['type']=='BSDynamicTriShape':
        ds=take('I');assert ds==nv*16;dynoffset=at;dyn=np.frombuffer(data,dtype='<f4',count=nv*4,offset=at).reshape(nv,4).copy();at+=ds
    assert at==end
    sk=l['blocks'][skin];assert sk['type'] in ['BSDismemberSkinInstance','NiSkinInstance'];part=l['blocks'][sk['partition']];assert part['type']=='NiSkinPartition';p=part['offset'];nparts,dsize,stride,desc=struct.unpack_from('<IIIQ',data,p);count=dsize//stride;assert dsize%stride==0 and p+20+dsize<=p+part['size'];flags=desc>>44;assert (desc&15)*4==stride
    offsets={i:int((desc>>(4*i+2))&0x3c) for i in range(9)};raw=np.frombuffer(data,dtype=np.uint8,count=dsize,offset=p+20).reshape(count,stride).copy();z={}
    if flags&1:
        z['positions']=raw[:,:12].copy().view('<f4').reshape(count,3);bx=raw[:,12:16].copy().view('<f4').ravel()
    else:
        assert dyn is not None and len(dyn)==count;z['positions']=dyn[:,:3];bx=dyn[:,3]
    if flags&2:z['uv_top_left']=raw[:,offsets[1]:offsets[1]+4].copy().view('<f2').astype(float).reshape(count,2)
    if flags&8:
        o=offsets[3];z['normal']=raw[:,o:o+3].astype(float)*2/255-1;by=raw[:,o+3].astype(float)*2/255-1
        if flags&16:
            o=offsets[4];z['tangent_named_in_nif']=raw[:,o:o+3].astype(float)*2/255-1;bz=raw[:,o+3].astype(float)*2/255-1;z['bitangent_named_in_nif']=np.c_[bx,by,bz]
    if flags&64:
        o=offsets[6];z['weights4']=raw[:,o:o+8].copy().view('<f2').astype(float).reshape(count,4);z['bone_indices4']=raw[:,o+8:o+12].copy()
    descrow=dict(path=str(path),sha256=sha(path),shape_id=shape_id,name=l['strings'][name],shape_type=block['type'],shape_descriptor=hex(shape_desc),skin_id=skin,shader_id=shader,partition_id=part['id'],vertex_descriptor=hex(desc),flags=int(flags),stride=stride,vertices=count,attribute_offsets=offsets,stream_offset=p+20,dynamic_positions_offset=dynoffset,version='20.2.0.7/user12/BS100/little-endian',transform=list(transform))
    return descrow,z

def normalized(x):
    lengths=np.linalg.norm(x,axis=-1,keepdims=True);return x/np.maximum(lengths,1e-30)

def basis(z):
    # Literal local Lighting.hlsl path: columns are packed B, named T, N after VS transpose/normalization.
    return np.stack([normalized(z['bitangent_named_in_nif']),normalized(z['tangent_named_in_nif']),normalized(z['normal'])],axis=-1)

def angles(a,b):return np.degrees(np.arccos(np.clip(np.sum(normalized(a)*normalized(b),axis=-1),-1,1)))
