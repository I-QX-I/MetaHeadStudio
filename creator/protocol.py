"""Independent readers and checks for finished head packs."""
import io
import json
import math
import re
import struct
from pathlib import Path,PurePosixPath,PureWindowsPath
from environment import STANDARD,PROJECT
from resource_parts import SCHEMA as RESOURCE_SCHEMA, foreign_namespace, is_windows_reserved, resource_records
import numpy as np
from PIL import Image
from lxml import etree
from nif_skin_layout_v15 import layout
from raw47 import raw_shape
import build_agy_m3_neck_and_sculpt_basis as mesh

CORE=["Face","Eyes","eyeshell","eyeEdge","cartilage","Teeth","saliva"]
REQUIRED=["NeckBasis_G.bin","SculptBasis.bin","Canonical_NeckBridge_QuatLUT.bin","Canonical_Albedo_Browless.dds",
          "Canonical_Makeup_Mask.dds","Canonical_Normal_Gloss.dds","Canonical_Soft.dds","VanillaFaceUV_to_MetaUV.dds",
          "Eyes_Color.dds","Eyes_Normal.dds","preview_thumb.dds"]
KNOWN_PACK_FEATURES=frozenset({
    "resource-parts","prefit-hair","static-hair-fallback","distance-lod",
    "matte-fiber-beard","face-contact-shell","neck-muscle-psd","studio-expressions",
    "scene-light-registration",
})

def require(condition,message):
    if not condition:raise ValueError(str(message))


def load_json_strict(text):
    def no_dupes(pairs):
        obj={}
        for k,v in pairs:
            require(k not in obj,"Duplicate JSON key: "+str(k))
            obj[k]=v
        return obj
    def bad_constant(name):
        raise ValueError("Non-finite JSON value: "+name)
    try:
        data=json.loads(text.removeprefix("\ufeff"),object_pairs_hook=no_dupes,parse_constant=bad_constant)
    except RecursionError as exc:
        raise ValueError("JSON nesting exceeds 64 levels") from exc
    def valid_string(value):
        require("\0" not in value, "JSON text contains a zero byte")
        value.encode("utf-8")  # rejects unpaired surrogates
    stack=[(data,1)]
    count=0
    while stack:
        value,depth=stack.pop()
        count+=1
        require(depth<=64 and count<=1<<20,"JSON exceeds runtime depth or value limits")
        if isinstance(value,dict):
            for key,child in value.items():
                valid_string(key)
                stack.append((child,depth+1))
        elif isinstance(value,list):
            stack.extend((v,depth+1) for v in value)
        elif isinstance(value,str):
            valid_string(value)
        elif isinstance(value,float):
            require(math.isfinite(value),"Non-finite JSON number")
    return data

def check_fiber_budget(count,rings):
    require(type(count) is int and 700<=count<=43690 and type(rings) is int and 6<=rings<=12
            and rings*count*3<=786432,"Invalid individual strand count, ring count or vertex budget")

def groom_front_surface(path,triangles):
    """Identify paired outward-lit ribbons by their actual culling flag and index buffers."""
    from nif_sections import split_sse_nif_sections
    data=split_sse_nif_sections(path)
    shaders=[block for block,index in zip(data["payloads"],data["block_type_indices"])
             if data["types"][index]=="BSLightingShaderProperty"]
    require(len(shaders)==1,"Expected one groom shader in "+path.name)
    shader=shaders[0]
    flags,=struct.unpack_from("<I",shader,20+4*struct.unpack_from("<I",shader,8)[0])
    half=len(triangles)//2
    even=half>0 and len(triangles)%2==0
    adjacent=even and np.array_equal(triangles[1::2],triangles[::2,[0,2,1]])
    paired=adjacent or (even and np.array_equal(triangles[half:],triangles[:half,[0,2,1]]))
    if paired:
        require(not flags&0x10,"Mirrored hair needs backface culling in "+path.name)
    # Partially paired meshes are ambiguous even if just one mirrored triangle survived.
    front=triangles[::2] if adjacent else triangles[:half] if paired else triangles
    keys=np.sort(front,axis=1)
    require(len(np.unique(keys,axis=0))==len(keys),"Incomplete or repeated groom triangle pairs in "+path.name)
    return front,paired


def verify_prefit_ids(ids):
    require(isinstance(ids,list) and all(isinstance(i,str) and re.fullmatch(r"[a-z0-9][a-z0-9_-]{1,47}",i) for i in ids)
            and len(set(ids))==len(ids),"prefit_pack_ids must list unique target pack ids")

def verify_prefit_hashes(hashes, ids):
    require(isinstance(hashes, dict) and all(key in ids and isinstance(value, str)
            and re.fullmatch(r"[0-9a-f]{64}", value) for key, value in hashes.items()),
            "prefit_face_sha256 must map declared receiver ids to lowercase face NIF SHA-256 values")

def local(base,name):
    path=PureWindowsPath(name)
    require(bool(name) and not path.drive and not path.root and ".." not in path.parts and ":" not in name,"Invalid local asset path "+name)
    require(all(part and not part.endswith((" ",".")) and not is_windows_reserved(part.split(".")[0])
                and not any(ord(ch)<32 or ch in '<>"|?*' for ch in part) for part in path.parts), "Invalid Windows asset name "+name)
    return Path(base).joinpath(*path.parts)

def read_esp(path):
    raw=path.read_bytes();records={}
    def subs(block):
        at=0; table={}
        while at<len(block):
            key,size=struct.unpack_from("<4sH",block,at);at+=6
            require(at+size<=len(block),"Truncated subrecord")
            table.setdefault(key.decode("ascii"),[]).append(block[at:at+size]);at+=size
        return table
    def walk(lo,hi):
        while lo<hi:
            tag,n,flags,fid=struct.unpack_from("<4sIII",raw,lo)
            end=lo+n if tag==b"GRUP" else lo+24+n
            require(lo+24<=end<=hi,"Invalid ESP group or record size")
            if tag==b"GRUP":walk(lo+24,end)
            else:
                require(tag in (b"TES4",b"HDPT"),"The head ESP owns only head-part records")
                require(fid not in records,"Duplicate local record")
                records[fid]=(tag,flags,subs(raw[lo+24:end]))
            lo=end
    walk(0,len(raw))
    require(0 in records and records[0][1]&0x200 and records[0][2].get("MAST")==[b"Skyrim.esm\0"],"Expected ESL flag and exactly Skyrim.esm")
    return records

def form_id(value):
    if type(value) is int:
        require(1<=value<=0xffffff,"Local form ID out of range")
        return value
    require(isinstance(value,str) and re.fullmatch(r"0[xX][0-9a-fA-F]{1,6}",value),
            "Local form ID string must use strict 0x hex format: "+repr(value))
    parsed=int(value,16)
    require(parsed>0,"Local form ID must be non-zero")
    return parsed


def head_records(data, manifest):
    if manifest["schema"] == RESOURCE_SCHEMA:
        records=resource_records(manifest)
        for root in records:
            part_links(records,[root])
        return records
    return read_esp(local(data, manifest["core_headparts"]["plugin"]))


def part_links(records,roots,gender=None):
    seen=set()
    names=set()
    def collect(fid,depth,ancestors):
        require(fid not in ancestors,f"Cyclic HNAM at {fid:08X}")
        if fid in seen:return
        require(depth<=8 and len(seen)<120,"Core HDPT expansion exceeds runtime limits")
        require(fid in records and records[fid][0]==b"HDPT",f"Unresolved HDPT {fid:08X}")
        _,flags,fields=records[fid]
        require(not flags&(0x20|0x1000),f"Deleted or ignored HDPT {fid:08X}")
        require(fields.get("EDID") and fields.get("DATA") and len(fields["DATA"][0])==1,f"Incomplete HDPT {fid:08X}")
        name=fields["EDID"][0].rstrip(b"\0").decode("utf8")
        if gender:
            sex=fields["DATA"][0][0]&6
            require(sex!=(4 if gender=="male" else 2),"Opposite-sex core HDPT "+name)
        seen.add(fid);names.add(name)
        for raw in fields.get("HNAM",[]):
            collect(struct.unpack("<I",raw)[0],depth+1,ancestors|{fid})
    for fid in roots:
        collect(fid,0,set())
    return names


def verify_core_links(records,core,gender):
    """Resolve the actual Face/Eyes records and their HNAM children, as the game adapter does."""
    require(gender in ("male","female"),"Invalid pack gender")
    roots=[0x01000000|form_id(core[role+"_local_form_id"]) for role in ("face","eyes")]
    names=part_links(records,roots,gender)
    for role,kind,fid in zip(("face","eyes"),(1,2),roots):
        fields=records[fid][2]
        require(fields.get("PNAM")==[struct.pack("<I",kind)],"Wrong HDPT type for "+role)
    missing=set(core["core_geometry_nodes"])-names
    if core.get("face_contact_geometry_node"):
        missing|={core["face_contact_geometry_node"]}-names
    require(not missing,"Face/Eyes HNAM graph cannot produce "+", ".join(sorted(missing)))

def declared_model_files(data, manifest, records=None):
    records = head_records(data, manifest) if records is None else records
    def model(field):
        return local(data / "meshes", field.rstrip(b"\0").decode("utf8"))
    models = {}
    for tag, _, fields in records.values():
        if tag != b"HDPT":
            continue
        name = fields["EDID"][0].rstrip(b"\0").decode("utf8")
        morphs = fields.get("NAM1", [])
        if "NAM0" in fields:
            morphs = [ref for slot, ref in zip(fields["NAM0"], morphs, strict=True)
                      if slot == struct.pack("<I", 1)]
        require(len(morphs) <= 1, "Ambiguous expression TRI for " + name)
        models[name] = (model(fields["MODL"][0]), model(morphs[0]) if morphs else None)
    return models


def texture_asset(data, reference):
    path = PureWindowsPath(reference)
    if path.parts and path.parts[0].lower() == "textures":
        return local(data, reference)
    return local(data / "textures", reference)


def texture_slots(payload):
    count, = struct.unpack_from("<I", payload)
    require(count <= (len(payload) - 4) // 4, "Invalid texture slot count")
    slots = []
    offset = 4
    for _ in range(count):
        size, = struct.unpack_from("<I", payload, offset)
        offset += 4
        require(offset + size <= len(payload), "Truncated texture slot")
        slots.append(payload[offset:offset+size].rstrip(b"\0").decode("utf8"))
        offset += size
    require(offset == len(payload), "Invalid texture set")
    return slots


def texture_paths(path):
    raw = path.read_bytes()
    return [slot for block in layout(path)["blocks"] if block["type"] == "BSShaderTextureSet"
            for slot in texture_slots(raw[block["offset"]:block["offset"]+block["size"]]) if slot]


def bound_lighting(path, node, info=None, raw=None):
    """Read the Skyrim SE shape's actual lighting, texture and alpha references."""
    info = layout(path) if info is None else info
    raw = path.read_bytes() if raw is None else raw
    blocks = info["blocks"]
    def payload(index, kind):
        require(0 <= index < len(blocks) and blocks[index]["type"] == kind,
                f"{path.name}: {node} has no valid {kind} binding")
        block = blocks[index]
        return raw[block["offset"]:block["offset"] + block["size"]]
    for shape in blocks:
        if shape["type"] not in ("BSDynamicTriShape", "BSTriShape"):
            continue
        start = shape["offset"]
        name_index, extras = struct.unpack_from("<II", raw, start)
        if name_index >= len(info["strings"]) or info["strings"][name_index] != node:
            continue
        refs = 92 + 4 * extras
        require(refs + 8 <= shape["size"], "Truncated geometry in " + path.name)
        shader_id, alpha_id = struct.unpack_from("<ii", raw, start + refs)
        shader = payload(shader_id, "BSLightingShaderProperty")
        extra_count, = struct.unpack_from("<I", shader, 8)
        texture_id, = struct.unpack_from("<i", shader, 40 + 4 * extra_count)
        return shader, (payload(alpha_id, "NiAlphaProperty") if alpha_id != -1 else None), texture_slots(payload(texture_id, "BSShaderTextureSet"))
    raise ValueError(f"{path.name}: missing registered drawable {node}")


def root_physics_files(path,info):
    raw=path.read_bytes()
    strings=info["strings"];blocks=info["blocks"];files=set()
    key_name="HDT Skinned Mesh Physics Object"
    if key_name not in strings:return []
    indices={i for i,s in enumerate(strings) if s==key_name}
    tagged={block["id"] for block in blocks if block["type"]=="NiStringExtraData" and
            struct.unpack_from("<I",raw,block["offset"])[0] in indices}
    reached=set()
    for i in info["footer_roots"]:
        root=blocks[i]
        count=struct.unpack_from("<I",raw,root["offset"]+4)[0]
        require(count<=(root["size"]-8)//4,"Invalid root NIF extra data count")
        paths=set()
        for ref in struct.unpack_from(f"<{count}I",raw,root["offset"]+8):
            if ref in tagged:
                reached.add(ref)
                value=struct.unpack_from("<I",raw,blocks[ref]["offset"]+4)[0]
                require(value<len(strings) and strings[value],"FSMP XML path missing: "+path.name)
                paths.add(strings[value])
        require(len(paths)<=1,"FSMP reads only the first physics path on a NIF root: "+path.name)
        files.update(paths)
    require(tagged==reached,"FSMP physics metadata must be attached to the NIF root: "+path.name)
    return sorted(files)

def verify_channel_alignment(runtime, mesh_dir, core, geometry, face, morphs, expression_faces):
    """Compare emitted assets to the indices actually consumed by the solver and shaders."""
    contract=json.loads((PROJECT/"tools/schemas/metahead-channels-1.json").read_text("utf8"))
    missing=set(contract["face_morph_names"])-set(morphs)
    require(not missing,"Missing named face TRI channels: "+", ".join(sorted(missing)))
    import topology
    profiles=contract["geometry_profiles"]
    matches=[key for key,entry in profiles.items() if entry["face_vertices"]==len(face["pos"])]
    require(len(matches)==1,f"Face vertex count {len(face['pos'])} does not match a registered topology")
    profile=profiles[matches[0]]
    is_v2_face=matches[0]=="neck_v2"
    head_ref_path = topology.HEAD_NPZ if is_v2_face else topology.LEGACY_HEAD_NPZ
    binds_ref_path = topology.BINDS_NPZ if is_v2_face else topology.LEGACY_BINDS_NPZ
    with np.load(head_ref_path) as standard:
        expected_nv = len(standard["position__neutral"])
        expected_tris = standard["triangles"]
    require((expected_nv,len(expected_tris))==(profile["face_vertices"],profile["face_triangles"]),
            "Installed topology and public channel table disagree")
    # Exporters may group or reorder triangles for culling and vertex-cache
    # locality. Their vertex-index connectivity must retain canonical meaning.
    def connectivity(tris):
        indices=np.sort(tris,axis=1)
        return indices[np.lexsort(indices.T)]
    expected=connectivity(expected_tris)
    require(np.array_equal(connectivity(face["tris"]),expected),"Face NIF vertex connectivity differs from the registered topology")
    require(np.array_equal(connectivity(expression_faces),expected),"Face TRI vertex connectivity differs from the registered topology")
    data=(runtime/"SculptBasis.bin").read_bytes()
    magic,version,parts,channels,presets,free,collar,crc=struct.unpack_from("<8s7I",data)
    valid_v3 = (magic,version,channels,free,collar)==(b"AGYSC003",3,24,946,26)
    valid_v4 = (magic,version,channels,collar)==(b"AGYSC004",4,24,26) and 64<=free<=1000
    require((valid_v3 or valid_v4) and 1<=parts<=32 and presets<=64,"Invalid sculpt table header")
    neck=(runtime/"NeckBasis_G.bin").read_bytes()
    import zlib
    require(len(neck)==free*collar*2*4 and zlib.crc32(neck)==crc,"NeckBasis_G.bin does not belong to this SculptBasis.bin")
    offset=64+26*40+5*64
    nf,ns=struct.unpack_from("<2I",data,offset)
    require((nf,ns)==(expected_nv,profile["scalp_to_face_indices"]) and collar==profile["neck_boundary"],
            "Unexpected neck and scalp lookup sizes")
    classes=np.frombuffer(data,"<i2",nf,offset+8)
    surface=np.frombuffer(data,"<u2",ns,offset+8+nf*2)
    require(np.all((classes==-1)|((classes>=0)&(classes<free))|((classes>=1000)&(classes<1000+collar))),"Invalid face-to-neck class")
    require(np.all(surface<nf),"Scalp lookup points outside the face")
    offset+=8+2*(nf+ns)
    named=[]
    for _ in range(parts):
        raw_name,vertices=struct.unpack_from("<32sI",data,offset)
        require(b"\0" in raw_name,"Sculpt bind mesh name must fit in 31 ASCII bytes plus NUL")
        name=raw_name.split(b"\0",1)[0].decode("ascii")
        if name not in geometry:
            # Bald heads also carry a scalp bind mesh for neck/sculpt calculation without a wearable HDPT.
            path=local(mesh_dir,name+".nif")
            require(path.resolve().parent==mesh_dir.resolve() and path.is_file(),"Sculpt bind mesh missing: "+name)
            shapes=mesh.parse_sse_skinned_nif(path)
            require(len(shapes)==1 and shapes[0]["name"]==name,"Wrong private sculpt bind mesh: "+name)
            geometry[name]=shapes[0]["pos"]
        require(name in geometry and name not in named and vertices==len(geometry[name]),"Sculpt bind mesh name or count differs: "+name)
        rest=np.frombuffer(data,"<f4",vertices*3,offset+36).reshape(-1,3)
        require(np.max(np.abs(rest-geometry[name]))<.002,"Sculpt bind coordinates differ from NIF: "+name)
        named.append(name)
        offset+=36+12*vertices
    require(named[0]==core[0] and set(core)<=set(named),"Core geometry missing from sculpt basis or face is not first")
    for i,expected in enumerate(mesh.CHANNEL_NAMES):
        actual=struct.unpack_from("<32s",data,offset+32*i)[0].split(b"\0",1)[0].decode("ascii")
        require(actual==expected,f"Sculpt channel {i}: expected {expected}, found {actual}")
    psd_path=runtime/"NeckMusclePSD.bin"
    if psd_path.is_file():
        psd=psd_path.read_bytes()
        require(len(psd)>=64,"Truncated NeckMusclePSD.bin")
        pmag,pver,pnv_h,pnv,pfree,pnt,pch,pflags=struct.unpack_from("<8s7I",psd,0)
        pscales=np.frombuffer(psd,"<f4",6,36)
        require(pmag==b"AGYPSD01" and pver==1 and pnv_h==expected_nv and pch==6 and pnv>0 and pnt>0 and np.isfinite(pscales).all(),"Invalid NeckMusclePSD.bin header")
        expected_psd_len=64+pnv*4+pnt*6+pnv*8+pnv+pch*pnv*6
        require(len(psd)==expected_psd_len,"Invalid NeckMusclePSD.bin byte length")
    lookup=(runtime/"Canonical_NeckBridge_QuatLUT.bin").read_bytes()
    magic,size,start,rows,body_count,face_count=struct.unpack_from("<8s5I",lookup)
    require(magic==b"AGYQLUT1" and size==2048 and 0<rows<=size and start==size-rows and body_count>0,"Invalid neck material lookup header")
    require(len(lookup)==64+8*(3*size+body_count)+size*rows*16+size*size*4,"Incorrect neck material lookup size")
    require(np.isfinite(np.frombuffer(lookup,"<f4",7,28)).all(),"Invalid neck material statistics")
    for filename in ("Canonical_Albedo_Browless.dds","Canonical_Normal_Gloss.dds","Canonical_Soft.dds","Canonical_Makeup_Mask.dds"):
        with (runtime/filename).open("rb") as f: header=f.read(128)
        require(header[:4]==b"DDS " and struct.unpack_from("<II",header,12)==(size,size),"Face pixel grid mismatch: "+filename)
    with np.load(binds_ref_path) as canonical:
        uv_error=float(np.abs(face["uv"]-canonical["uv_top_left"]).max())
    return dict(sculpt_channels=list(mesh.CHANNEL_NAMES),face_morphs_verified=len(contract["face_morph_names"]),
                sculpt_meshes=len(named),face_uv_max_difference_from_reference=uv_error,face_pixel_grid=[size,size],
                neck_source_crc32=f"{crc:08x}")


def verify_owned_files(data, ids, companion=()):
    """Check installable assets on a distributable head or collection, never an aggregate Data tree."""
    scopes = {Path(base)/pid: extensions for pid in ids for base,extensions in (
        ("SKSE/Plugins/MetaHeadPacks",{".json",".bin",".dds",".png",".mhb"}),
        ("meshes/MetaHeadPacks",{".nif",".tri",".xml",".mhb"}),
        ("textures/MetaHeadPacks",{".dds",".png"}))}
    for path in data.rglob("*"):
        if not path.is_file():
            continue
        rel=path.relative_to(data)
        ext=rel.suffix.casefold()
        if rel.as_posix() in companion:
            continue
        if rel.is_relative_to("docs") and ext in {".txt",".md"}:
            continue
        if rel.is_relative_to("textures/MetaHeadMakeup") and ext in {".png",".dds",".json"}:
            continue
        require(any(rel.is_relative_to(scope) and ext in types for scope,types in scopes.items()),
                "File outside a head's data contract: "+rel.as_posix())


def verify_pack(data, *, fsmp_schema=None):
    data=Path(data)
    manifests=list((data/"SKSE/Plugins/MetaHeadPacks").glob("*/pack.json"))
    require(len(manifests)==1,"One manifest per distributable head")
    require(manifests[0].stat().st_size <= 4*1024**2,"Head manifest exceeds 4 MiB")
    result=verify_head_assets(data,manifests[0],fsmp_schema=fsmp_schema)
    verify_owned_files(data,[result["id"]],{result["plugin"]} if result["plugin"] else ())
    return result


def verify_head_assets(data,file,records=None,*,fsmp_schema=None):
    require(file.stat().st_size<=4*1024**2,"Head manifest exceeds 4 MiB")
    m=load_json_strict(file.read_text("utf8"))
    require(isinstance(m,dict) and isinstance(m.get("pack_id"),str),"Missing pack_id")
    pid=m["pack_id"]
    require(m["schema"] in ("metahead-pack/6",RESOURCE_SCHEMA) and re.fullmatch(r"[a-z0-9][a-z0-9_-]{1,47}",pid)
            and not is_windows_reserved(pid) and file.parent.name==m["folder"]==pid,"Manifest identity or version")
    if "neutral_ear_tuck_deg" in m:
        angle = m["neutral_ear_tuck_deg"]
        require(type(angle) in (float, int) and 0 <= angle <= 11,
                "Invalid baked ear angle in neutral_ear_tuck_deg")
    styles = ("default_lip_style", "default_eyeshadow_style", "default_eyeliner_style", "default_blush_style")
    for key in styles:
        if key in m:
            require(type(m[key]) is int and 0 <= m[key] <= 3, "Invalid authored makeup style: "+key)
    if any(m.get(key, 0) for key in styles):
        require((file.parent/"Makeup_Styles_Atlas1.dds").is_file(), "Authored makeup styles require Makeup_Styles_Atlas1.dds")
    if "default_lower_liner_weight" in m:
        weight=m["default_lower_liner_weight"]
        require(type(weight) in (int,float) and 0 <= weight <= 1, "Lower liner weight must be between 0 and 1")
    if "requires" in m:
        req=m["requires"]
        require(isinstance(req,dict),"requires must be an object")
        require(set(req)<= {"framework","features"},"Unknown mandatory requirement in requires")
        if "framework" in req:
            fw=req["framework"]
            require(isinstance(fw,str) and re.fullmatch(r"[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}",fw),
                    "requires.framework must be a 'major.minor.patch' string")
        if "features" in req:
            feats=req["features"]
            require(isinstance(feats,list) and all(isinstance(f,str) and f in KNOWN_PACK_FEATURES for f in feats) and len(set(feats))==len(feats),
                    "requires.features contains an unsupported feature name")
    for f in REQUIRED:require((file.parent/f).is_file() and (file.parent/f).stat().st_size>0,f)
    c=m["core_headparts"];names=c["core_geometry_nodes"]
    require(len(names)==len(set(names))==7 and names[:2]==[c["face_geometry_node"],c["eyes_geometry_node"]]
            and all(isinstance(n,str) and 1<=len(n)<=31 and not is_windows_reserved(n) for n in names),
            "Seven ordered unique core node names (max 31 characters each)")
    standalone = records is None
    resource=m["schema"]==RESOURCE_SCHEMA
    plugin=c.get("plugin")
    if resource:
        require("plugin" not in c and all(p.suffix.lower() not in (".esp",".esl",".esm") for p in data.iterdir()), "An independent resource head must contain no game plugins")
    records=head_records(data,m) if records is None else records;nodes={};node_files={};layers={};forms={};skin_bones={}
    geometry_positions={}; face_shape=None; face_morphs={}; expression_faces=None
    verify_core_links(records,c,m["gender"])
    model_files = declared_model_files(data, m, records)
    card_nodes = set()
    checked_cards = []
    for hair in m.get("modular_grooms", {}).get("hairs", []):
        if "scalp_node" in hair:
            require(isinstance(hair["scalp_node"], str) and hair["scalp_node"] in hair["geometry_nodes"],
                    f"scalp_node must identify geometry in its own hairstyle: {hair['id']}")
        visible = set(hair["geometry_nodes"]) | set(hair.get("static_fallback_geometry_nodes", []))
        card_nodes.update(visible - {hair.get("scalp_node"), c.get("face_contact_geometry_node")})
    for fid,(tag,_,subs) in records.items():
        if tag==b"TES4":continue
        require(fid>>24==1 and (resource or 0x800<=fid&0xffffff<=0xfff),"Invalid compact plugin record")
        string=lambda k:subs[k][0].rstrip(b"\0").decode("utf8")
        name=string("EDID")
        p, expression = model_files[name]
        require(p.is_relative_to(data/"meshes/MetaHeadPacks"/pid) and p.is_file(),p)
        require(not set([name])&nodes.keys(),"Duplicate named part "+name)
        shape=mesh.parse_sse_skinned_nif(p)[0];nv=shape["nv"]
        geometry_positions[name]=shape["pos"]
        if name==names[0]:face_shape=shape
        require(shape["name"]==name and 0<nv<=65535 and np.isfinite(shape["pos"]).all(),"Invalid geometry or 16-bit vertex index range "+name)
        require(shape["tris"].min()>=0 and shape["tris"].max()<nv,"Invalid triangles "+name)
        info=layout(p)
        skins=[b for b in info["blocks"] if "bones" in b]
        require(skins,"Missing skin instance: "+name)
        raw=p.read_bytes()
        for skin in skins:
            bind=info["blocks"][skin["skin_data"]]
            bone_count=struct.unpack_from("<I",raw,bind["offset"]+52)[0]
            require(bind["type"]=="NiSkinData" and bone_count==len(skin["bones"]),"Inconsistent skin on "+name)
            require(0<bone_count<=8,f"{name}: FaceGen skin contains {bone_count} bones; maximum is 8")
        skin_bones[name]=shape["bone_names"]
        block=next(b for b in info["blocks"] if b["type"] in ("BSTriShape","BSDynamicTriShape"))
        _,v=raw_shape(p,block["id"])
        require(np.isfinite(v["weights4"]).all() and np.abs(v["weights4"].sum(1)-1).max()<.002,"Invalid weights "+name)
        if name in names[:2]:
            shader, _, _ = bound_lighting(p, name, info, raw)
            expected = 4 if name == names[0] else 16  # SSE Face Tint and Eye Environment Map
            require(struct.unpack_from("<I", shader)[0] == expected, "Wrong lighting shader on declared face or eyes: " + name)
        texture_deps=texture_paths(p)
        for t in texture_deps:
            f=texture_asset(data,t)
            require(f.is_file(),f"Missing NIF texture in {name}: {t}")
        for ref in subs.get("HNAM",[]):require(struct.unpack("<I",ref)[0] in records,"Unresolved extra part")
        if expression is not None:
            tri=mesh.read_tri(expression)
            require(len(tri["pos"])==nv and np.max(abs(tri["pos"]-shape["pos"]))<.002,"TRI neutral and NIF disagree in "+name)
            if name==names[0]:
                face_morphs=tri["morphs"].keys()
                expression_faces=tri["faces"]
        nodes[name]=int(nv);node_files[name]=p;forms[fid&0xffffff]=name
        xml_refs=root_physics_files(p,info)
        if (name in card_nodes and "normal" in v
                and any(b["type"] == "NiAlphaProperty" for b in info["blocks"])):
            checked_cards.append(name)
            tri,_=groom_front_surface(p,shape["tris"])
            positions=shape["pos"]
            oriented=np.cross(positions[tri[:,1]]-positions[tri[:,0]],positions[tri[:,2]]-positions[tri[:,0]])
            dots=np.sum(oriented*v["normal"][tri].mean(1),axis=1)
            require(np.mean(dots<-.001)<.005,"Hair triangle winding disagrees with shading normals: "+name)
        if xml_refs:
            layers[name]=dict(vertices=nv,bones=shape["bone_names"],xml=xml_refs,
                weights_error=float(np.abs(v["weights4"].sum(1)-1).max()))
    require(set(names)<=nodes.keys(),"Unresolved core node")
    for node_name in nodes:
        owner = foreign_namespace(node_name, pid)
        require(not owner, f"Shape {node_name} uses the historical namespace of {owner}")
    for key in ("face","eyes"):require(forms[form_id(c[key+"_local_form_id"])]==c[key+"_geometry_node"],"Mismatched local form")
    static_prefix=f"textures\\MetaHeadPacks\\{pid}\\".lower()
    for k in ("static_face_diffuse","static_face_normal","static_eyes_diffuse"):
        rel_tex=c[k].replace("/","\\")
        require(rel_tex.lower().startswith(static_prefix) and rel_tex.lower().endswith(".dds")
                and ".." not in rel_tex and ":" not in rel_tex and local(data,rel_tex).is_file(),k)
    hair_branches=[]
    if "face_contact_geometry_node" in c:
        contact = c["face_contact_geometry_node"]
        require(isinstance(contact,str) and contact and contact.casefold() not in {n.casefold() for n in names},
                "Contact geometry must be separate from visible face parts")
    categories=dict.fromkeys([*names,c.get("face_contact_geometry_node")],"core")
    referenced_roots=[0x01000000|form_id(c["face_local_form_id"]),0x01000000|form_id(c["eyes_local_form_id"])]
    for cat,opts in m.get("modular_grooms",{}).items():
        seen_groom_ids=set()
        for v in opts:
            gid=v.get("id")
            require(isinstance(gid,str) and re.fullmatch(r"[A-Za-z0-9_-]{1,64}",gid)
                    and gid.lower() not in seen_groom_ids and not is_windows_reserved(gid),
                    f"Duplicate or invalid groom id {gid!r} in {cat}")
            seen_groom_ids.add(gid.lower())
            require("native_groom" not in v and gid != "individual-fibers", "Only hair cards can be published")
            previous = v.get("previous_ids", [])
            require(isinstance(previous, list) and len(previous) <= 64 and
                    all(isinstance(k, str) and re.fullmatch(r"[A-Za-z0-9_-]{1,64}", k)
                        and not is_windows_reserved(k) for k in previous),
                    "Invalid previous hair IDs")
            if previous:
                require(cat=="hairs","Only hairstyles can claim former hair IDs")
                for alias in previous:
                    require(alias.lower() not in seen_groom_ids, f"Ambiguous previous hair ID {alias}")
                    seen_groom_ids.add(alias.lower())
            g_nodes=v["geometry_nodes"]
            require(len(g_nodes)==len({n.lower() for n in g_nodes}),f"Duplicate geometry_nodes in {cat}:{gid}")
            require(cat == "hairs" or "scalp_node" not in v, f"Only hairstyles declare scalp_node: {gid}")
            if "material_model" in v:
                require(cat=="beards" and v["material_model"]=="matte_fiber","Unknown modular material model or category")
                for node in v["geometry_nodes"]:
                    require(node in node_files,"Missing matte_fiber node")
                    path=node_files[node]
                    shader=next(block for block in layout(path)["blocks"] if block["type"]=="BSLightingShaderProperty")
                    shader_type,=struct.unpack_from("<I",path.read_bytes(),shader["offset"])
                    require(shader_type==0, "matte_fiber requires ordinary lighting material")
                    diffuse=texture_paths(path)[0]
                    if not diffuse.lower().startswith("textures"):diffuse="textures/"+diffuse
                    pigment=local(data,diffuse)
                    require(pigment.with_name(pigment.stem+"_Fiber.dds").is_file(),"Missing matte_fiber neutral RGB and coverage source")
            if "prefit_pack_ids" in v:
                require(cat=="hairs","Only hair can declare prefit_pack_ids")
                verify_prefit_ids(v["prefit_pack_ids"])
            if "prefit_face_sha256" in v:
                require(cat=="hairs", "Only hair can declare prefit_face_sha256")
                verify_prefit_hashes(v["prefit_face_sha256"], v.get("prefit_pack_ids", []))
            if "distance_lod" in v:
                bands=v["distance_lod"]
                visible_nodes=set(v["geometry_nodes"])
                require(cat=="hairs" and isinstance(bands,dict) and len(bands)<len(visible_nodes) and
                        all(n in visible_nodes and n!=v.get("scalp_node") and type(d) in (int,float) and 1<=d<=100000
                            for n,d in bands.items()),"Invalid visual distance LOD")
            fid=form_id(v["local_form_id"])
            referenced_roots.append(0x01000000|fid)
            geometry=set(v["geometry_nodes"])
            graph=part_links(records,[0x01000000|fid])
            require((not resource or "plugin" not in v) and v.get("plugin")==plugin and fid in forms
                    and forms[fid] in geometry and geometry<=graph,"Unresolved "+cat)
            if resource:
                kind={"hairs":3,"eyebrows":6,"eyelashes":0,"beards":4}[cat]
                require(records[0x01000000|fid][2]["PNAM"]==[struct.pack("<I",kind)],"Mismatched resource type for "+cat)
                for n in geometry|set(v.get("static_fallback_geometry_nodes",[])):
                    require(categories.setdefault(n,cat)==cat,"Geometry assigned to incompatible categories: "+n)
            if cat in ("eyebrows","beards"):
                expected_kind=6 if cat=="eyebrows" else 4
                require(records[0x01000000|fid][2]["PNAM"]==[struct.pack("<I",expected_kind)],"Facial groom must have its own head-part type")
                if "default_tint_rgb" in v:
                    tint=v["default_tint_rgb"]
                    require(isinstance(tint,list) and len(tint)==3 and all(isinstance(c,(int,float)) and 0<=c<=1 for c in tint),"Invalid option tint")
            has_id="static_fallback_local_form_id" in v
            require(has_id==("static_fallback_geometry_nodes" in v),"Incomplete static hair fallback")
            if cat=="hairs":
                hair_branches.append(graph)
            if has_id:
                fallback=form_id(v["static_fallback_local_form_id"])
                referenced_roots.append(0x01000000|fallback)
                static=set(v["static_fallback_geometry_nodes"])
                require(cat=="hairs" and fallback in forms and forms[fallback] in static
                        and records[0x01000000|fallback][2]["PNAM"]==[struct.pack("<I",3)]
                        and static==part_links(records,[0x01000000|fallback]),"Invalid static hair fallback")
                require(static.isdisjoint(layers) and all(set(skin_bones[n])<=
                        {"NPC Head [Head]","NPC Neck [Neck]","NPC Spine2 [Spn2]"} for n in static),
                        "Static fallback requires vanilla bones without physics XML")
                hair_branches.append(static)
    if resource:
        reachable=part_links(records,referenced_roots)
        require(reachable==set(nodes.keys()),"resource_parts contains unreachable records: "+", ".join(sorted(set(nodes.keys())-reachable)))
    dds_files=[p for folder in (file.parent,data/"textures/MetaHeadPacks"/pid,data/"meshes/MetaHeadPacks"/pid)
               for p in folder.rglob("*.dds")] if not standalone else list(data.rglob("*.dds"))
    for dds in dds_files:
        raw=dds.read_bytes()
        require(raw[:4]==b"DDS " and len(raw)>=128,"Truncated DDS")
        h,w=struct.unpack_from("<II",raw,12);mips=max(1,struct.unpack_from("<I",raw,28)[0])
        require(0<w<=16384 and 0<h<=16384 and w*h<=64*1024**2 and mips<=max(w,h).bit_length(),
                "Invalid DDS dimensions or mip count: "+dds.name)
        dx10=raw[84:88]==b"DX10"
        require(not dx10 or len(raw)>=148,"Truncated DX10 DDS header: "+dds.name)
        fmt=struct.unpack_from("<I",raw,128)[0] if dx10 else None
        faces=6 if struct.unpack_from("<I",raw,112)[0]&0x200 else 1
        if fmt in (98,99) or raw[84:88]==b"DXT1" or fmt==11:
            def level(i):
                x,y=max(1,w>>i),max(1,h>>i)
                if fmt==11:return x*y*8
                return ((x+3)//4)*((y+3)//4)*(8 if raw[84:88]==b"DXT1" else 16)
            require(len(raw)==(148 if dx10 else 128)+faces*sum(level(i) for i in range(mips)),"DDS mip payload length "+dds.name)
        if fmt==11:
            table=np.frombuffer(raw,dtype="<u2",offset=148,count=w*h*4).reshape(h,w,4)
            require(table[:,:,:2].max()>0 and table[:,:,:2].min()<65535,"Empty UV remap")
        else:
            with Image.open(io.BytesIO(raw)) as im:im.load()
    smp=list(((data/"meshes/MetaHeadPacks"/pid) if not standalone else data).rglob("*.xml"))
    xml_bones={}
    parser=etree.XMLParser(load_dtd=False,resolve_entities=False,no_network=True)
    if smp:
        schema = Path(fsmp_schema) if fsmp_schema else PROJECT/"tools/schemas/hdtSMP64.xsd"
        if not schema.is_file():
            raise FileNotFoundError("Physics XML needs hdtSMP64.xsd. Use --fsmp-schema with tools/check_head.py "
                                    "or supply tools/schemas/hdtSMP64.xsd")
        validator=etree.XMLSchema(etree.parse(str(schema),parser))
    for xml in smp:
        tree=etree.parse(str(xml),parser)
        validator.assertValid(tree)
        xml_bones[xml]={x.attrib["name"] for x in tree.xpath("//*[local-name()='bone' and @name]")}
    for layer in layers.values():
        linked=[local(data,ref) for ref in layer["xml"]]
        require(all(xml in xml_bones for xml in linked),"Physics NIF references missing XML: "+str(linked))
        require(set(layer["bones"])<=set.union(*(xml_bones[xml] for xml in linked)),"Linked XML missing skin bones")
    for option in m.get("modular_grooms",{}).get("hairs",[]):
        for node in option.get("distance_lod",{}):
            refs=layers.get(node,{}).get("xml",[])
            for ref in refs:
                graph=etree.parse(str(local(data,ref)),parser)
                colliders=graph.xpath("//*[local-name()='per-triangle-shape' or local-name()='per-vertex-shape']/@name")
                require(node not in colliders,"Distance LOD cannot hide a live collider "+node)
    hair_nodes=set().union(*hair_branches)
    core_vertices=sum(nv for n,nv in nodes.items() if n not in hair_nodes)
    vertex_count=core_vertices+max((sum(nodes[n] for n in branch) for branch in hair_branches),default=0)
    ordinary=[sum(nodes[n] for n in branch) for branch in hair_branches]
    ordinary_vertices=core_vertices+max(ordinary,default=0)
    alignment=verify_channel_alignment(file.parent,data/"meshes/MetaHeadPacks"/pid,names,geometry_positions,face_shape,face_morphs,expression_faces)
    return dict(id=pid,channel_alignment=alignment,plugin=plugin,headparts=len(nodes),vertices=nodes,total_vertices=vertex_count,
                ordinary_equipped_vertices=ordinary_vertices, checked_card_nodes=sorted(checked_cards),
                stored_vertices=sum(nodes.values()),skin_bone_counts={n:len(b) for n,b in skin_bones.items()},
                dds_count=len(dds_files),physics_layers=layers,physics_xml=[x.name for x in smp])
