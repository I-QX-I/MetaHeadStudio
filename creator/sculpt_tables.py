"""Read quantized multi-part sculpt displacements from a shipped head pack."""
import struct
import numpy as np
from protocol import require


def read_sculpt(path, with_mapping=False, with_scalp=False):
    data=path.read_bytes()
    magic,version,parts,channels,presets,free,collar,_=struct.unpack_from("<8s7I",data)
    valid_v3 = (magic,version,channels,free,collar)==(b"AGYSC003",3,24,946,26)
    valid_v4 = (magic,version,channels,collar)==(b"AGYSC004",4,24,26) and 64<=free<=1000
    require(valid_v3 or valid_v4,"Unrecognized sculpt table")
    off=64+26*(3+1+3+3)*4+5*64
    nr,ns=struct.unpack_from("<2I",data,off)
    mapping=np.frombuffer(data,dtype="<i2",offset=off+8,count=nr)
    scalp=np.frombuffer(data,dtype="<u2",offset=off+8+2*nr,count=ns)
    off+=8+2*(nr+ns)
    sizes={}
    for _ in range(parts):
        name=data[off:off+32].split(b"\0",1)[0].decode("ascii")
        nv,=struct.unpack_from("<I",data,off+32)
        sizes[name]=nv
        off+=36+nv*12
    off+=channels*32+presets*(64+channels*4)
    dt=np.dtype([("vertex","<u2"),("delta","<i2",(3,))])
    blocks=[]
    for _ in range(channels):
        channel={}
        for name,nv in sizes.items():
            scale,count=struct.unpack_from("<fI",data,off)
            records=np.frombuffer(data,dtype=dt,count=count,offset=off+8)
            delta=np.zeros((nv,3),np.float32)
            delta[records["vertex"]]=records["delta"].astype(np.float32)*scale
            channel[name]=delta
            off+=8+count*dt.itemsize
        blocks.append(channel)
    require(off==len(data),"Sculpt table has trailing or missing data")
    if with_scalp:return blocks,mapping,scalp
    return (blocks,mapping) if with_mapping else blocks
