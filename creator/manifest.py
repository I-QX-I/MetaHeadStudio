"""Emit pack-private game part descriptors and their runtime contract from the same roles."""
import json
from environment import PROJECT
from resource_parts import SCHEMA

ROLES=[
    ("Face",0x800,1,[0x802,0x806,0x808]),("Eyes",0x801,2,[0x804,0x805,0x807]),
    ("eyeshell",0x804,0,[]),("eyeEdge",0x805,0,[]),("cartilage",0x807,0,[]),
    ("Teeth",0x802,0,[]),("saliva",0x806,0,[]),("Lash",0x830,0,[]),
    ("Groom0",0x810,3,[0x812,0x811,0x813,0x814]),("Groom1",0x811,3,[]),("Scalp",0x812,3,[]),
    ("Groom2",0x813,3,[]),("Groom3",0x814,3,[]),
    ("HairStatic0",0x816,3,[0x812,0x817]),("HairStatic1",0x817,3,[]),
    ("Brow",0x820,6,[]),("Beard",0x840,4,[]),("FaceShell",0x808,0,[])]

def part_name(prefix,role):
    # SculptBasis stores a NUL-terminated name in a 32-byte field.
    name=prefix+"_"+role
    if len(name)>31 and role.startswith("HairStatic"):
        return prefix+"_HairFix"+role[-1]
    return name

def equipped_style(pack, category):
    groups = {"hair": "hairs", "eyebrow": "eyebrows", "eyelash": "eyelashes", "beard": "beards"}
    styles = pack.get("modular_grooms", {}).get(groups[category], [])
    if "default_equipped_grooms" not in pack:
        return next(iter(styles), None)
    selected = pack["default_equipped_grooms"].get(category, "")
    if not selected:
        return None
    prefix = pack["pack_id"] + ":"
    key = selected if ":" in selected else prefix + selected
    for style in styles:
        ids = [style["id"]]
        if category == "hair":
            ids.extend(style.get("previous_ids", []))
        if any(key == prefix + name for name in ids):
            return style
    return None


def default_hair(pack):
    return equipped_style(pack, "hair")


def ordinary_sections(folder,prefix):
    extras=[(folder/(prefix+f"_Groom{i}.nif")).is_file() for i in (4,5)]
    if extras[0]!=extras[1]:
        raise ValueError("Missing the other half of the groom contact layer")
    detail=[(folder/(prefix+f"_Groom{i}.nif")).is_file() for i in (6,7)]
    if detail[0]!=detail[1] or (detail[0] and not extras[0]):
        raise ValueError("Incomplete ordinary hair detail layers")
    return range(8 if detail[0] else 6 if extras[0] else 4)


def ordinary_half(index):
    return index//2 if index<4 else index%2

def author_prefit_hashes(spec, source):
    import numpy as np
    from protocol import local, verify_prefit_hashes
    groom = spec.get("groom") or {}
    ids = groom.get("prefit_pack_ids", [])
    hashes = dict(groom.get("prefit_face_sha256", {}))
    if ids and groom.get("compatible_surface"):
        with np.load(local(source, groom["compatible_surface"]), allow_pickle=False) as companion:
            if "pack" in companion and "face_sha256" in companion:
                target = str(companion["pack"])
                if target in ids:
                    actual = str(companion["face_sha256"])
                    if target in hashes and hashes[target] != actual:
                        raise ValueError(f"The declared face SHA-256 for {target} differs from compatible_surface")
                    hashes[target] = actual
    verify_prefit_hashes(hashes, ids)
    missing = set(ids) - hashes.keys()
    if missing and "version" in spec:
        raise ValueError("Export the receiver with surface or supply groom.prefit_face_sha256 for " + ", ".join(sorted(missing)))
    return hashes

def emit(spec,out,automatic_lod=None, *, prefit_hashes=None):
    pid,pre=spec["id"],spec["node_prefix"]
    male=spec["gender"]=="male"
    cfg=spec.get("groom")
    facial=spec.get("facial_grooms",{})
    forms=[]
    roles=list(ROLES)
    sections=ordinary_sections(out/"meshes/MetaHeadPacks"/pid,pre) if cfg else ()
    if len(sections)>=6:
        extra_roles=[(f"Groom{i}",0x814+i,3,[]) for i in sections if i>=4]
        roles=[(role,fid,kind,[*extra,*(row[1] for row in extra_roles)] if role=="Groom0" else extra)
               for role,fid,kind,extra in roles]
        roles.extend(extra_roles)
    for role,fid,kind,children in roles:
        if not cfg and kind==3:continue
        if role=="Brow" and "eyebrow" not in facial:continue
        if role=="Beard" and "beard" not in facial:continue
        name=part_name(pre,role)
        forms.append(dict(key=fid,node=name,kind=kind,extra=children,
                          morph=role!="FaceShell" and not role.startswith(("Groom","HairStatic","Fiber"))))
    def option(key,label,names,local):
        return dict(id=key,display_name_zh=label,display_name_en=key,
                    local_form_id=f"0x{local:06X}",geometry_nodes=[pre+"_"+n for n in names])
    hairs=[dict(option("hair",cfg["label"],["Scalp",*(f"Groom{i}" for i in sections)],0x810),
                scalp_node=pre+"_Scalp",static_fallback_local_form_id="0x000816",
                static_fallback_geometry_nodes=[part_name(pre,n) for n in ("Scalp","HairStatic0","HairStatic1")])] if cfg else []
    if hairs and cfg.get("label_en"):hairs[0]["display_name_en"]=cfg["label_en"]
    if len(sections)==8:
        cutoff=cfg.get("ordinary_detail_distance",automatic_lod)
        if cutoff is not None:hairs[0]["distance_lod"]={pre+"_Groom6":cutoff,pre+"_Groom7":cutoff}
    if hairs and "prefit_pack_ids" in cfg:hairs[0]["prefit_pack_ids"]=cfg["prefit_pack_ids"]
    if hairs and prefit_hashes:hairs[0]["prefit_face_sha256"]=prefit_hashes
    tex = f"textures\\MetaHeadPacks\\{pid}\\"
    def facial_option(key,role,fid):
        if key not in facial:return []
        entry=facial[key]
        groom=option(key,entry["label"],[role],fid)
        groom["default_tint_rgb"]=entry["tint"]
        if key=="beard":groom["material_model"]="matte_fiber"
        return [groom]
    default_ver=(PROJECT/"VERSION").read_text("ascii").strip()
    manifest=dict(schema=SCHEMA,resource_parts=forms,pack_id=pid,version=spec.get("version",default_ver),folder=pid,sort_order=20 if male else 10,
                  display_name_zh=spec["character"],display_name_en=spec["display_name_en"],
                  subtitle_zh=cfg["label"] if cfg else "",subtitle_en=spec.get("subtitle_en",(cfg or {}).get("label_en","")),
                  author=spec.get("author","MetaHead Studio"),gender=spec["gender"],race_policy="humanoid_non_beast",
                  core_headparts=dict(face_local_form_id="0x000800",eyes_local_form_id="0x000801",
                    face_geometry_node=pre+"_Face",eyes_geometry_node=pre+"_Eyes",
                    face_contact_geometry_node=pre+"_FaceShell",
                    core_geometry_nodes=[pre+"_"+r[0] for r in ROLES[:7]],
                    static_face_diffuse=tex+"Head_Basecolor.dds",static_face_normal=tex+"Head_Normal.dds",
                    static_eyes_diffuse=tex+"Eyes_Color.dds"),
                  modular_grooms=dict(hairs=hairs,eyebrows=facial_option("eyebrow","Brow",0x820),eyelashes=[option("lash","原生睫毛",["Lash"],0x830)],beards=facial_option("beard","Beard",0x840)),
                  default_equipped_grooms=dict(hair=pid+":hair" if hairs else "",eyebrow=pid+":eyebrow" if "eyebrow" in facial else "",eyelash=pid+":lash",beard=pid+":beard" if "beard" in facial else ""),
                  default_hair_tint_rgb=cfg["tint"] if cfg else [.135,.116,.104],default_eye_cubemap_scale=.40,
                  default_brow_style=0,default_brow_opacity=0. if "eyebrow" in facial else 1.,default_brow_tint_strength=0.,
                  default_lip_style=0,default_eyeshadow_style=0,default_eyeliner_style=0,default_blush_style=0,
                  default_lower_liner_weight=1.,default_lip_tint_rgb=[.57,.26,.28],default_lip_tint_strength=.06 if male else .22,
                  default_lip_gloss_boost=1.03 if male else 1.12,default_eyeshadow_rgb=[.43,.29,.25],
                  default_eyeshadow_strength=.025 if male else .15,default_eyeliner_rgb=[.12,.09,.08],
                  default_eyeliner_strength=.045 if male else .23,default_blush_rgb=[.67,.36,.32],
                  default_blush_strength=.025 if male else .13,default_decal_alpha=0.)
    manifest["neutral_ear_tuck_deg"] = spec.get("ear_tuck_degrees", 11)
    if "author_zh" in spec:
        manifest["author_zh"]=spec["author_zh"]
    for k,v in spec.get("appearance",{}).items():
        if k not in manifest or not k.startswith("default_"):raise ValueError("Unknown appearance setting "+k)
        manifest[k]=v
    dest=out/"SKSE/Plugins/MetaHeadPacks"/pid/"pack.json"
    dest.parent.mkdir(parents=True,exist_ok=True)
    dest.write_text(json.dumps(manifest,ensure_ascii=False,indent=2)+"\n",encoding="utf8")
    return dict(schema=SCHEMA,resource_parts=len(forms),game_plugins=0)
