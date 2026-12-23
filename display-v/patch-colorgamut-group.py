#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Finish the existing pdx217 Sony color-gamut UI."""
import argparse
import copy
import io
import json
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile

DISPLAY = Path("device/sony/pdx217/display-v")
VENDOR = Path("vendor/sony/pdx217/display-v")
APK = VENDOR / "SomcColorGamut.compat.apk"
THEME = DISPLAY / "themes/colorgamut"
OLD_TABLE = "f980c6d3be0663d4341ec47a1af3d775dd1c1ab8950c0de6a1b4cdc3f442c3e8"
NEW_TABLE = "407dd99d2b807dde4e3f31bccc9f8ec840d9073ce6b39924d5e64cef6795a5dc"
LAYOUTS = [
    ("pdx217_standard_preference", "radio_button_preference", 0x7f080084),
    ("pdx217_auto_switch", "preference_switch", 0x7f080085),
    ("pdx217_auto_switch_post_nagara", "preference_switch_post_nagara", 0x7f080085),
]
DRAWABLES = ["pdx217_group_top", "pdx217_group_bottom"]

def require(ok, message):
    if not ok:
        raise RuntimeError(message)

def u32(b, offset):
    return struct.unpack_from("<I", b, offset)[0]

def u16(b, offset):
    return struct.unpack_from("<H", b, offset)[0]

def put32(b, offset, x):
    struct.pack_into("<I", b, offset, x)

def chunks(b, start):
    while start < len(b):
        t, head, size = struct.unpack_from("<HHI", b, start)
        require(8 <= head <= size <= len(b)-start, "Malformed resource chunk")
        yield t, bytearray(b[start:start+size])
        start += size
    require(start == len(b), "Unaligned resource chunks")

def append_strings(pool, strings):
    require(u16(pool,0)==1 and u16(pool,2)==28 and u32(pool,12)==0
            and u32(pool,16)==0x100 and u32(pool,24)==0,
            "Unexpected string pool representation")
    count = u32(pool,8)
    start = u32(pool,20)
    require(start==28+4*count, "Unexpected string pool offsets")
    offsets = bytearray(pool[28:start])
    data = bytearray(pool[start:])
    for s in strings:
        v = s.encode("utf8")
        require(s.isascii() and len(v)<128, "Resource name too long")
        offsets.extend(struct.pack("<I",len(data)))
        data.extend(bytes([len(v),len(v)])+v+b"\0")
    data.extend(b"\0" * (-len(data)%4))
    out = bytearray(pool[:28])+offsets+data
    put32(out,4,len(out))
    put32(out,8,count+len(strings))
    put32(out,20,28+len(offsets))
    return out, count

def append_table(b):
    header = bytearray(b[:12])
    require(u16(header,0)==2 and u16(header,2)==12 and u32(header,8)==1,
            "Unexpected resource table structure")
    items = list(chunks(b,12))
    require([t for t,c in items]==[1,0x200], "Unexpected resource table chunks")
    global_pool,pkg = [c for t,c in items]
    paths = ["res/layout/"+name+".xml" for name,_,_ in LAYOUTS]
    global_pool, global_idx = append_strings(global_pool,paths)
    require(u16(pkg,2)==288 and u32(pkg,8)==0x7f and u32(pkg,284)==0,
            "Unexpected resource package")
    ph=bytearray(pkg[:288])
    body=list(chunks(pkg,288))
    require(body[0][0]==body[1][0]==1 and u32(ph,268)==288
            and u32(ph,276)==288+len(body[0][1]), "Unexpected package string pools")
    keys, key_idx=append_strings(body[1][1],DRAWABLES+[n for n,_,_ in LAYOUTS])
    body[1]=(1,keys)
    # Preserve all existing resource IDs and entries; append the dedicated UI resources.
    additions={
        8:(132, [(key_idx+i,1,0x0106000d) for i in range(2)]),
        12:(92, [(key_idx+2+i,3,global_idx+i) for i in range(3)]),
    }
    specs=set()
    defaults=set()
    result=[]
    for typ,c in body:
        if typ in (0x201,0x202) and c[8] in additions:
            ident=c[8]
            old_count,entries=additions[ident]
            require(u32(c,12)==old_count,"Unexpected resource entry count")
            if typ==0x202:
                require(u16(c,2)==16 and len(c)==16+4*old_count and ident not in specs,
                        "Unexpected type specification")
                specs.add(ident)
                c.extend(b"\0"*4*len(entries))
            else:
                head=u16(c,2)
                start=u32(c,16)
                require(c[9]==2 and start==head+2*old_count and start%4==0,
                        "Unexpected resource offset format")
                offsets=bytearray(c[head:start])
                payload=bytearray(c[start:])
                default=not any(c[24:head])
                for key,val_type,val in entries:
                    if default:
                        require(len(payload)%4==0 and len(payload)//4<0xffff,
                                "Resource payload too large")
                        offsets.extend(struct.pack("<H",len(payload)//4))
                        payload.extend(struct.pack("<HHIHBBI",8,0,key,8,0,val_type,val))
                    else:
                        offsets.extend(b"\xff\xff")
                if default:
                    require(ident not in defaults,"Duplicate default configuration")
                    defaults.add(ident)
                offsets.extend(b"\0"*(-len(offsets)%4))
                c=c[:head]+offsets+payload
                put32(c,16,head+len(offsets))
            put32(c,12,old_count+len(entries))
            put32(c,4,len(c))
        result.append(c)
    require(specs==defaults==set(additions),"Missing layout/drawable resource types")
    package=ph+b"".join(result)
    put32(package,4,len(package))
    out=header+global_pool+package
    put32(out,4,len(out))
    return bytes(out)

def modify_apk(source, api):
    sha, BinaryXml, select = (api[n] for n in ("sha","BinaryXml","select"))
    with zipfile.ZipFile(io.BytesIO(source)) as old:
        table=old.read("resources.arsc")
        if sha(table)==NEW_TABLE:
            require(old.testzip() is None,"Invalid existing APK")
            return source, False
        require(sha(table)==OLD_TABLE,"Unexpected ColorGamut resource table")
        require(old.testzip() is None and len(old.namelist())==len(set(old.namelist())),
                "Invalid source APK")
        for f,(_,after) in api["SOURCE_ENTRIES"]["colorgamut"].items():
            require(sha(old.read(f))==after,"Expected applied expressive UI: "+f)
        changes={"resources.arsc":append_table(table)}
        require(sha(changes["resources.arsc"])==NEW_TABLE,
                "Unexpected appended resource table")
        def edit(f,rule,attr,attr_id,typ,val,new=None):
            obj=BinaryXml(old.read(f))
            _,node,_,_=select(obj,rule)
            obj.android_attr(node,attr,attr_id,typ,val)
            data=obj.finish()
            check=BinaryXml(data)
            _,n,_,_=select(check,rule)
            require(check.get(n,attr)==val,"Layout edit verification failed: "+f)
            changes[new or f]=data
        for name,src,drawable in LAYOUTS:
            edit("res/layout/"+src+".xml",lambda c,t,p:not p,
                 "background",0x010100d4,1,drawable,"res/layout/"+name+".xml")
        for f in ("res/xml/preferences.xml","res/xml/preferences_post_nagara.xml"):
            # Retain the original preference controller, key and strings.
            obj=BinaryXml(old.read(f))
            _,node,_,_=select(obj,lambda c,t,p:t=="CheckBoxPreference" and obj.get(c,"key")=="standard")
            require(obj.get(node,"layout")==0x7f0c0055,"Unexpected Standard preference layout")
            obj.set(node,"layout",1,0x7f0c005c)
            changes[f]=obj.finish()
        for suffix,old_id,new_id in (("",0x7f0c0051,0x7f0c005d),("_post_nagara",0x7f0c0052,0x7f0c005e)):
            f="res/layout/preference_auto_master"+suffix+".xml"
            obj=BinaryXml(old.read(f))
            _,node,_,_=select(obj,lambda c,t,p:t=="include" and obj.get(c,"layout")==old_id)
            obj.set(node,"layout",1,new_id)
            changes[f]=obj.finish()
            f="res/layout/preference_image_enhancer"+suffix+".xml"
            obj=BinaryXml(old.read(f))
            _,node,_,_=select(obj,lambda c,t,p:t=="LinearLayout" and obj.get(c,"id")==0x7f0900a4)
            obj.android_attr(node,"layout_marginTop",0x010100f8,5,api["dp"](8))
            changes[f]=obj.finish()
        f="res/layout/preference_footer.xml"
        obj=BinaryXml(old.read(f))
        _,node,_,_=select(obj,lambda c,t,p:t=="include" and obj.get(c,"layout")==0x7f0c0049)
        obj.android_attr(node,"visibility",0x010100dc,0x10,1)
        changes[f]=obj.finish()
        buf=io.BytesIO()
        with zipfile.ZipFile(buf,"w") as new:
            new.comment=old.comment
            for entry in old.infolist():
                if api["SIGNATURE"].fullmatch(entry.filename):
                    continue
                new.writestr(copy.copy(entry),changes.get(entry.filename,old.read(entry.filename)))
            for f in sorted(changes.keys()-set(old.namelist())):
                entry=copy.copy(old.getinfo("res/layout/radio_button_preference.xml"))
                entry.filename=entry.orig_filename=f
                new.writestr(entry,changes[f])
        output=buf.getvalue()
        with zipfile.ZipFile(io.BytesIO(output)) as new:
            require(new.testzip() is None,"Patched APK CRC error")
            for f in old.namelist():
                if not api["SIGNATURE"].fullmatch(f) and f not in changes:
                    require(old.read(f)==new.read(f),"Unrelated APK entry changed: "+f)
            for f in changes:
                require(new.read(f)==changes[f],"APK output verification failed: "+f)
        return output, True

def overlay_files(root, api):
    result={}
    path=THEME/"res/xml/overlays.xml"
    data=ET.parse(root/path).getroot()
    mapped={item.get("target"):item for item in data}
    for name in DRAWABLES:
        target="drawable/"+name
        item=mapped.get(target)
        if item is None:
            item=ET.SubElement(data,"item",{"target":target})
        item.set("value","@drawable/"+name)
    result[path]=api["xml_bytes"](data)
    for name,top in zip(DRAWABLES,(True,False)):
        outer="24dp"
        a,b=(outer,"0dp") if top else ("0dp",outer)
        it,ib=("2dp","0dp") if top else ("0dp","2dp")
        result[THEME/("res/drawable/"+name+".xml")]=f"""<inset xmlns:android="http://schemas.android.com/apk/res/android"
    android:insetLeft="12dp" android:insetRight="12dp" android:insetTop="{it}" android:insetBottom="{ib}">
    <ripple android:color="@color/pdx217_ripple">
        <item>
            <shape>
                <solid android:color="@color/pdx217_container" />
                <corners android:topLeftRadius="{a}" android:topRightRadius="{a}"
                    android:bottomLeftRadius="{b}" android:bottomRightRadius="{b}" />
            </shape>
        </item>
    </ripple>
</inset>
""".encode()
    return result

def validate(root, work, apk, overlays):
    aapt=root/"out/host/linux-x86/bin/aapt2"
    framework=root/"out/target/product/pdx217/system/framework/framework-res.apk"
    if not framework.is_file():
        framework=root/"out/soong/.intermediates/frameworks/base/core/res/framework-res/android_common/package-res.apk"
    require(aapt.is_file() and framework.is_file(),"Existing aapt2/framework-res.apk required")
    def run(*args):
        p=subprocess.run([str(aapt),*map(str,args)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        require(p.returncode==0,"AAPT2 validation failed:\n"+p.stdout)
        return p.stdout
    with tempfile.TemporaryDirectory(prefix="pdx217-colorgamut-ui-",dir=work) as tmp:
        tmp=Path(tmp)
        target=tmp/"SomcColorGamut.apk"
        target.write_bytes(apk)
        dump=run("dump","resources",target)
        for name in DRAWABLES+[x[0] for x in LAYOUTS]:
            require(name in dump,"New resource missing: "+name)
        check=["res/xml/preferences.xml","res/xml/preferences_post_nagara.xml",
               "res/layout/preference_footer.xml"]
        check += ["res/layout/"+n+".xml" for n,_,_ in LAYOUTS]
        check += ["res/layout/"+n+s+".xml" for n in ("preference_auto_master","preference_image_enhancer") for s in ("","_post_nagara")]
        for f in check:
            run("dump","xmltree","--file",f,target)
        dest=tmp/"theme"
        shutil.copytree(root/THEME,dest)
        for f,data in overlays.items():
            p=dest/f.relative_to(THEME)
            p.parent.mkdir(parents=True,exist_ok=True)
            p.write_bytes(data)
        compiled=tmp/"compiled.zip"
        run("compile","--dir",dest/"res","-o",compiled)
        run("link","-o",tmp/"overlay.apk","--manifest",dest/"AndroidManifest.xml",
            "-I",framework,"--auto-add-overlay","--min-sdk-version","35","--target-sdk-version","37",compiled)

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--yaap",type=Path,default=Path.cwd())
    p.add_argument("--work",type=Path,required=True)
    a=p.parse_args()
    root=a.yaap.resolve()
    work=a.work.resolve()
    require(work.is_dir(),"Work directory must exist")
    api=runpy.run_path(str(root/DISPLAY/"patch-display-expressive.py"))
    apk,changed=modify_apk((root/APK).read_bytes(),api)
    overlays=overlay_files(root,api)
    validate(root,work,apk,overlays)
    changes=dict(overlays)
    if changed:
        changes[APK]=apk
    prepared=DISPLAY/"prepared-sha256.json"
    if (root/prepared).is_file():
        values=json.loads((root/prepared).read_text())
        values[APK.name]=api["sha"](apk)
        changes[prepared]=(json.dumps(values,indent=2)+"\n").encode()
    changes[DISPLAY/"patch-colorgamut-group.py"]=Path(__file__).read_bytes()
    changes={f:d for f,d in changes.items() if not (root/f).is_file() or (root/f).read_bytes()!=d}
    api["install"](root,changes,work)

if __name__=="__main__":
    try:
        main()
    except (RuntimeError,OSError,ValueError,zipfile.BadZipFile) as e:
        raise SystemExit(str(e))
