"""Bounded independent SSE NIF header/skin reader, based on local nif.xml.

Supports only 20.2.0.7 / user 12 / BS 100, little-endian. No schema guesses
for other versions. Exposes exact skin-root offsets for a guarded local edit.
"""
from pathlib import Path
import struct


def layout(path):
    data = Path(path).read_bytes()
    at = data.index(b'\n') + 1
    def take(fmt):
        nonlocal at
        n = struct.calcsize('<' + fmt)
        assert at + n <= len(data), 'Truncated header'
        value = struct.unpack_from('<' + fmt, data, at)
        at += n
        return value[0] if len(value) == 1 else value
    def string(fmt):
        nonlocal at
        n = take(fmt)
        assert at + n <= len(data)
        value = data[at:at+n].rstrip(b'\0').decode('utf8')
        at += n
        return value
    version, endian, user, count, bs = take('IBIII')
    assert (version,endian,user,bs) == (0x14020007,1,12,100), 'Unsupported NIF header'
    exports = [string('B') for _ in range(3)]
    types = [string('I') for _ in range(take('H'))]
    indices = [take('H') for _ in range(count)]
    sizes = [take('I') for _ in range(count)]
    ns, maximum = take('II')
    strings = [string('I') for _ in range(ns)]
    groups = [take('I') for _ in range(take('I'))]
    blocks = []
    for i, (idx,size) in enumerate(zip(indices,sizes)):
        assert idx < len(types) and at+size <= len(data)
        row = dict(id=i,type=types[idx],offset=at,size=size)
        if row['type'] in ('NiSkinInstance','BSDismemberSkinInstance'):
            sd,sp,root,nb = struct.unpack_from('<4I',data,at)
            assert 16+4*nb <= size
            row.update(skin_data=sd,partition=sp,skeleton_root=root,
                       bones=list(struct.unpack_from('<'+'I'*nb,data,at+16)),root_offset=at+8)
        blocks.append(row)
        at += size
    footer_count = take('I')
    roots = [take('I') for _ in range(footer_count)]
    assert at == len(data), 'NIF trailing data or invalid block sizes'
    for b in blocks:
        if 'skeleton_root' in b:
            assert b['skeleton_root'] < count
            assert all(x < count for x in [b['skin_data'],b['partition']]+b['bones'])
    return dict(blocks=blocks,strings=strings,footer_roots=roots,exports=exports)
