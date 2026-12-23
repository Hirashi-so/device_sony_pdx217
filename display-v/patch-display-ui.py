#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import copy
import datetime
import hashlib
import io
import json
import re
import shutil
import struct
import subprocess
import tempfile
import sys
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path

DEV = Path("device/sony/pdx217")
DISP = DEV / "display-v"
VEND = Path("vendor/sony/pdx217/display-v")
SETTINGS = Path("packages/apps/Settings/res/xml/display_settings.xml")
A = "{http://schemas.android.com/apk/res/android}"
S = "{http://schemas.android.com/apk/res-auto}"
ET.register_namespace("android", A[1:-1])
ET.register_namespace("settings", S[1:-1])
UINT_MAX = 0xffffffff
SIGNATURE = re.compile(r"META-INF/(MANIFEST\.MF|.*\.(SF|RSA|DSA|EC))", re.I)
SOURCE_HASHES = {
    "whitebalance": {
        "AndroidManifest.xml": "131708f1610ff0a554c9f0e00abb7247684f7d7b79968c4532eb793c03d3497a",
        "resources.arsc": "e56e7a659b15cd8816d522475102cfe14adf298b9f8cc4f34f6b6d4f3a8843f6",
    },
    "colorgamut": {
        "AndroidManifest.xml": "a73be8c91db798b95401e3e0c0ddb503168fc21e224c98b8590eb3ff87fb727a",
        "resources.arsc": "f980c6d3be0663d4341ec47a1af3d775dd1c1ab8950c0de6a1b4cdc3f442c3e8",
    },
}

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def u16(b, i):
    return struct.unpack_from("<H", b, i)[0]

def u32(b, i):
    return struct.unpack_from("<I", b, i)[0]

def put16(b, i, n):
    struct.pack_into("<H", b, i, n)

def put32(b, i, n):
    struct.pack_into("<I", b, i, n & UINT_MAX)

def xml_bytes(node):
    ET.indent(node, space="    ")
    return ET.tostring(node, encoding="utf-8", xml_declaration=True) + b"\n"

def xml_read(data):
    return ET.fromstring(data, parser=ET.XMLParser(target=ET.TreeBuilder(insert_comments=True)))

class BinaryXml:
    def __init__(self, source):
        self.head = bytearray(source[:8])
        require(u16(source, 0) == 3 and u16(source, 2) == 8 and u32(source, 4) == len(source),
                "Invalid binary XML")
        self.chunks = []
        pos = 8
        while pos < len(source):
            size = u32(source, pos + 4)
            require(size >= 8 and pos + size <= len(source), "Invalid binary XML chunk")
            self.chunks.append(bytearray(source[pos:pos + size]))
            pos += size
        require(u16(self.chunks[0], 0) == 1, "Missing string pool")
        self.pool = self.chunks[0]
        self.strings, self.offsets = [], []
        self.count = u32(self.pool, 8)
        self.style_count = u32(self.pool, 12)
        self.flags = u32(self.pool, 16)
        self.string_start = u32(self.pool, 20)
        self.style_start = u32(self.pool, 24)
        self.utf8 = bool(self.flags & 256)
        header = u16(self.pool, 2)
        def read_length(k):
            if self.utf8:
                n = self.pool[k]
                k += 1
                if n & 128:
                    n = ((n & 127) << 8) | self.pool[k]
                    k += 1
            else:
                n = u16(self.pool, k)
                k += 2
                if n & 32768:
                    n = ((n & 32767) << 16) | u16(self.pool, k)
                    k += 2
            return n, k
        for i in range(self.count):
            off = u32(self.pool, header + 4 * i)
            self.offsets.append(off)
            n, k = read_length(self.string_start + off)
            if self.utf8:
                n, k = read_length(k)
                self.strings.append(bytes(self.pool[k:k+n]).decode("utf-8"))
            else:
                self.strings.append(bytes(self.pool[k:k+2*n]).decode("utf-16-le"))
        self.added = []
        self.map_index = next((i for i,c in enumerate(self.chunks) if u16(c,0)==0x180), None)
        self.resmap = []
        if self.map_index is not None:
            c = self.chunks[self.map_index]
            self.resmap = [u32(c,k) for k in range(8,len(c),4)]

    def string(self, i):
        return None if i == UINT_MAX else self.strings[i]

    def add_string(self, value, resource=None):
        for i, existing in enumerate(self.strings):
            if existing == value and (resource is None or
                    (i < len(self.resmap) and self.resmap[i] == resource)):
                return i
        i = len(self.strings)
        self.strings.append(value)
        self.added.append(value)
        if resource is not None:
            require(self.map_index is not None, "No resource map for Android attribute")
            self.resmap.extend([0] * max(0, i + 1 - len(self.resmap)))
            self.resmap[i] = resource
        return i

    def attrs(self, chunk):
        base = 16 + u16(chunk, 24)
        size = u16(chunk, 26)
        require(size == 20, "Unexpected attribute size")
        for i in range(u16(chunk, 28)):
            p = base + i * size
            yield self.string(u32(chunk, p+4)), p

    def get(self, chunk, name):
        for key, p in self.attrs(chunk):
            if key == name:
                typ, val = chunk[p+15], u32(chunk,p+16)
                return self.string(val) if typ == 3 else val
        return None

    def set(self, chunk, name, typ, val):
        for key,p in self.attrs(chunk):
            if key != name:
                continue
            if typ == 3:
                val = self.add_string(val)
                put32(chunk,p+8,val)
            else:
                put32(chunk,p+8,UINT_MAX)
            chunk[p+15] = typ
            put32(chunk,p+16,val)
            return
        raise RuntimeError(f"Missing binary XML attribute {name}")

    def android_attr(self, chunk, name, name_id, typ, value):
        if self.get(chunk, name) is not None:
            self.set(chunk, name, typ, value)
            return
        ns = self.add_string(A[1:-1])
        key = self.add_string(name, name_id)
        count = u16(chunk,28)
        base = 16+u16(chunk,24)
        index = count
        for i in range(count):
            other = u32(chunk,base+20*i+4)
            rid = self.resmap[other] if other < len(self.resmap) else 0
            if rid and rid > name_id:
                index = i
                break
        attr = struct.pack("<IIIHBBI",ns,key,UINT_MAX,8,0,typ,value)
        chunk[base+20*index:base+20*index] = attr
        put32(chunk,4,len(chunk))
        put16(chunk,28,count+1)
        for pos in (30,32,34):
            old = u16(chunk,pos)
            if old and old > index:
                put16(chunk,pos,old+1)

    def elements(self):
        stack = []
        for i,c in enumerate(self.chunks):
            t = u16(c,0)
            if t == 0x102:
                name = self.string(u32(c,20))
                yield i,c,name,tuple(stack)
                stack.append((name,self.get(c,"name")))
            elif t == 0x103:
                require(stack and self.string(u32(c,20)) == stack[-1][0], "Unbalanced XML")
                stack.pop()
        require(not stack,"Unbalanced binary XML")

    def finish(self):
        if self.added:
            def enc_length(n):
                if self.utf8:
                    require(n < 32768,"String too large")
                    return bytes([n]) if n < 128 else bytes([(n>>8)|128,n&255])
                return struct.pack("<H",n) if n < 32768 else struct.pack("<HH",(n>>16)|32768,n&65535)
            old = self.pool
            header = u16(old,2)
            data = bytearray(old[self.string_start:self.style_start or len(old)])
            offsets = self.offsets[:]
            for value in self.added:
                offsets.append(len(data))
                utf16 = value.encode("utf-16-le")
                if self.utf8:
                    raw = value.encode("utf-8")
                    data += enc_length(len(utf16)//2)+enc_length(len(raw))+raw+b"\0"
                else:
                    data += enc_length(len(utf16)//2)+utf16+b"\0\0"
            data += b"\0" * ((-len(data))%4)
            styles = old[header+4*self.count:header+4*(self.count+self.style_count)]
            styles_data = old[self.style_start:] if self.style_start else b""
            hdr = bytearray(old[:header])
            start = header+4*len(offsets)+len(styles)
            put32(hdr,8,len(offsets))
            put32(hdr,16,self.flags&~1)
            put32(hdr,20,start)
            put32(hdr,24,start+len(data) if self.style_start else 0)
            pool = hdr + struct.pack("<"+"I"*len(offsets),*offsets) + styles + data + styles_data
            put32(pool,4,len(pool))
            self.chunks[0] = pool
        if self.map_index is not None:
            m = struct.pack("<HHI",0x180,8,8+4*len(self.resmap))
            self.chunks[self.map_index] = bytearray(m+struct.pack("<"+"I"*len(self.resmap),*self.resmap))
        blob = self.head + b"".join(self.chunks)
        put32(blob,4,len(blob))
        return bytes(blob)

def manifest_patch(data, kind):
    obj = BinaryXml(data)
    activity = ("com.sonymobile.whitebalance.WhiteBalanceActivity" if kind=="whitebalance"
                else "com.sonymobile.colorgamut.ColorGamutSettingActivity")
    changed = set()
    for _,node,tag,parents in obj.elements():
        if ("activity",activity) not in parents or tag != "meta-data":
            continue
        key = obj.get(node,"name")
        if key == "com.android.settings.group_key":
            require(obj.get(node,"value")=="quality_category","Unexpected stock group")
            obj.set(node,"value",3,"category_pdx217_color" if kind=="whitebalance" else "")
            changed.add("group_key")
        if key == "com.android.settings.order":
            require(obj.get(node,"value")== (20 if kind=="whitebalance" else 10),"Unexpected stock order")
            obj.set(node,"value",0x10,10 if kind=="whitebalance" else -1000)
            changed.add("order")
    require(changed=={"group_key","order"},f"Missing Settings metadata: {kind}")
    result = obj.finish()
    check = BinaryXml(result)
    original = BinaryXml(data)
    def summary(x):
        return [(x.get(n,"name"),x.get(n,"resource")) for _,n,t,p in x.elements()
                if t=="meta-data" and ("activity",activity) in p and
                x.get(n,"name") in ("com.android.settings.title","com.android.settings.summary")]
    require(summary(check)==summary(original) and len(summary(check))==2,"Title or summary changed")
    return result

def patch_layout(data, ids, attr, role, tag=None):
    obj = BinaryXml(data)
    for _,node,name,parents in obj.elements():
        if (tag is None and not parents) or (name==tag):
            obj.android_attr(node,attr,ids["attr/"+attr],2,ids["attr/"+role])
            return obj.finish()
    raise RuntimeError("Expected layout view missing")

def dex_nav(data, cls, name):
    d = bytearray(data)
    require(d[:4]==b"dex\n","Not a DEX file")
    def leb(p):
        val=0
        for shift in range(0,35,7):
            b=d[p]; p+=1; val|=(b&127)<<shift
            if not b&128:
                return val,p
        raise RuntimeError("Invalid DEX leb128")
    def string(idx):
        _,p=leb(u32(d,u32(d,60)+4*idx))
        return bytes(d[p:d.index(0,p)]).decode("utf8",errors="replace")
    def type_desc(idx):
        return string(u32(d,u32(d,68)+4*idx))
    code=None
    for i in range(u32(d,96)):
        p=u32(d,100)+32*i
        if type_desc(u32(d,p))!=cls:
            continue
        p=u32(d,p+24)
        counts=[]
        for _ in range(4):
            n,p=leb(p); counts.append(n)
        for n in counts[:2]:
            for _ in range(n):
                _,p=leb(p); _,p=leb(p)
        for n in counts[2:]:
            method=0
            for _ in range(n):
                delta,p=leb(p); method+=delta
                _,p=leb(p); off,p=leb(p)
                idx=u32(d,92)+8*method
                if string(u32(d,idx+4))==name:
                    require(code is None and off,"Ambiguous navigation method")
                    code=off
    if code is None:
        return None
    count=u32(d,code+12)
    require(count==18 and u16(d,code+6)==0,"Unexpected navigation method")
    p=code+16+2*12
    require(u16(d,p)==0x01de and u16(d,p+2)==0x1001,"Unexpected navigation bar bit operation")
    put16(d,p+2,1)
    d[12:32] = hashlib.sha1(d[32:]).digest()
    put32(d,8,zlib.adler32(d[12:]))
    return bytes(d)

def patch_apk(raw, kind, ids):
    with zipfile.ZipFile(io.BytesIO(raw)) as old:
        require(old.testzip() is None,"Corrupt input APK")
        for filename,expected in SOURCE_HASHES[kind].items():
            require(sha(old.read(filename))==expected,f"Unexpected {kind} resource version: {filename}")
        changes={"AndroidManifest.xml":manifest_patch(old.read("AndroidManifest.xml"),kind)}
        if kind=="whitebalance":
            roots=["res/layout/activity_main.xml"]
            rows=["res/layout/preference_item_view.xml","res/layout/seekbar_block.xml"]
            cls="Lcom/sonymobile/whitebalance/WhiteBalanceActivity;"
            method="setupNavigationBar"
        else:
            roots=["res/layout/activity_image_enhancer_settings.xml",
                   "res/layout-land/activity_image_enhancer_settings.xml"]
            rows=["res/layout/radio_button_preference.xml","res/layout/preference_switch.xml",
                  "res/layout/preference_switch_post_nagara.xml"]
            cls="Lcom/sonymobile/colorgamut/ColorGamutSettingActivity;"
            method="setOpaqueNavigationBar"
        for filename in roots+rows:
            changes[filename]=patch_layout(old.read(filename),ids,"background",
                                           "colorBackground" if filename in roots else
                                           "listChoiceBackgroundIndicator")
        if kind=="colorgamut":
            filename="res/layout/switch_bar.xml"
            changes[filename]=patch_layout(old.read(filename),ids,"textColor","textColorPrimary",tag="TextView")
        found=0
        for filename in old.namelist():
            if re.fullmatch(r"classes\d*\.dex",filename):
                patched=dex_nav(old.read(filename),cls,method)
                if patched is not None:
                    changes[filename]=patched
                    found+=1
        require(found==1,f"Navigation method not found exactly once: {kind}")
        buf=io.BytesIO()
        with zipfile.ZipFile(buf,"w") as new:
            for entry in old.infolist():
                if SIGNATURE.fullmatch(entry.filename):
                    continue
                new.writestr(copy.copy(entry),changes.get(entry.filename,old.read(entry.filename)))
        result=buf.getvalue()
        with zipfile.ZipFile(io.BytesIO(result)) as new:
            require(new.testzip() is None,"Invalid patched APK")
            for n in new.namelist():
                if n not in changes:
                    require(new.read(n)==old.read(n),f"Untargeted APK entry changed: {n}")
            require(new.read("resources.arsc")==old.read("resources.arsc"),"Original resource table changed")
    print(f"{kind}: modified {len(changes)} entries; original resource table, strings and other entries identical.")
    return result

def get_public_ids(root):
    base=root/"frameworks/base/core/res/res/values"
    ids={}
    for f in sorted(base.glob("public*.xml")):
        for node in ET.parse(f).getroot():
            if node.tag=="public" and all(node.get(k) for k in ("type","name","id")):
                ids[node.get("type")+"/"+node.get("name")]=int(node.get("id"),0)
    for name in ("background","colorBackground","textColor","textColorPrimary","listChoiceBackgroundIndicator"):
        require("attr/"+name in ids,f"Missing framework attr: {name}")
    return ids

def settings_overlay(raw):
    tree=xml_read(raw)
    rows=[(cat,child) for cat in tree if cat.tag=="PreferenceCategory"
          for child in cat if child.get(A+"key")=="color_mode"]
    require(len(rows)==1,"Expected one Colors preference")
    cat,old=rows[0]
    require(cat.get(A+"title")=="@string/category_name_color","Unexpected Colors category")
    require(cat.get(A+"key") in (None,"category_pdx217_color"),"Unexpected color category key")
    cat.set(A+"key","category_pdx217_color")
    cat.remove(old)
    for child in cat:
        key=child.get(A+"key")
        if key=="night_display":
            child.set(A+"order","0")
        if key=="color_contrast":
            child.set(A+"order","20")
    require(any(c.get(A+"key")=="night_display" for c in cat) and
            any(c.get(A+"key")=="color_contrast" for c in cat),"Expected other color settings")
    return xml_bytes(tree)

def overlay_files(ids, kind):
    pkg="com.sonymobile."+kind
    module="Pdx217VWhiteBalanceTheme" if kind=="whitebalance" else "Pdx217VColorGamutTheme"
    directory=DISP/"themes"/kind
    files={}
    def add(name,data):
        files[directory/name]=data.encode() if isinstance(data,str) else data
    def color(preferred,fallback):
        chosen=preferred if "color/"+preferred in ids else fallback
        require("color/"+chosen in ids,f"Missing public dynamic system color {chosen}")
        return "@android:color/"+chosen
    add("Android.bp",f'''// SPDX-License-Identifier: Apache-2.0
runtime_resource_overlay {{
    name: "{module}",
    product_specific: true,
    certificate: "platform",
    sdk_version: "current",
}}
''')
    add("AndroidManifest.xml",f'''<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="org.pdx217.display.theme.{kind}">
    <application android:hasCode="false" />
    <overlay android:targetPackage="{pkg}" android:isStatic="true"
        android:priority="280" android:resourcesMap="@xml/overlays" />
</manifest>
''')
    mapping={
        "style/AppTheme":"@style/Pdx217ExpressiveDisplay",
        "drawable/switchbar_background":"@drawable/pdx217_switchbar",
        "color/switch_bar_background":"@color/pdx217_container",
    }
    if kind=="whitebalance":
        mapping.update({"color/slide_bar_preset":"@color/pdx217_primary",
                        "color/switchbar_switch_thumb_tint":"@color/pdx217_switch_thumb",
                        "color/switchbar_switch_track_tint":"@color/pdx217_switch_track"})
    else:
        mapping.update({"style/AppTheme.Light":"@style/Pdx217ExpressiveDisplay",
                        "color/colorAccent":"@color/pdx217_primary",
                        "drawable/button_background":"@drawable/pdx217_button",
                        "color/switchbar_switch_thumb_tint":"@color/pdx217_switch_thumb",
                        "color/switchbar_switch_track_tint":"@color/pdx217_switch_track"})
    add("res/xml/overlays.xml","<overlay>\n"+"".join(
        f'    <item target="{a}" value="{b}" />\n' for a,b in mapping.items())+"</overlay>\n")
    for night in (False,True):
        mode="dark" if night else "light"
        folder="res/values-night" if night else "res/values"
        roles={
            "surface":color("system_surface_"+mode,"system_neutral1_900" if night else "system_neutral1_10"),
            "container":color("system_surface_container_"+mode,"system_neutral1_800" if night else "system_neutral1_100"),
            "container_high":color("system_surface_container_high_"+mode,"system_neutral1_700" if night else "system_neutral1_200"),
            "primary":color("system_primary_"+mode,"system_accent1_200" if night else "system_accent1_600"),
            "on_primary":color("system_on_primary_"+mode,"system_accent1_900" if night else "system_neutral1_0"),
            "secondary_container":color("system_secondary_container_"+mode,"system_accent2_700" if night else "system_accent2_100"),
            "on_surface":color("system_on_surface_"+mode,"system_neutral1_50" if night else "system_neutral1_900"),
            "ripple":"#22ffffff" if night else "#22000000",
        }
        parent="Theme.DeviceDefault" if night else "Theme.DeviceDefault.Light"
        add(folder+"/colors.xml","<resources>\n"+"".join(
            f'    <color name="pdx217_{k}">{v}</color>\n' for k,v in roles.items())+"</resources>\n")
        add(folder+"/styles.xml",f'''<resources>
    <style name="Pdx217ExpressiveDisplay" parent="@android:style/{parent}">
        <item name="android:colorAccent">@color/pdx217_primary</item>
        <item name="android:colorControlActivated">@color/pdx217_primary</item>
        <item name="android:colorBackground">@color/pdx217_surface</item>
        <item name="android:windowBackground">@color/pdx217_surface</item>
        <item name="android:statusBarColor">@color/pdx217_surface</item>
        <item name="android:navigationBarColor">@color/pdx217_surface</item>
        <item name="android:windowLightStatusBar">{str(not night).lower()}</item>
        <item name="android:windowLightNavigationBar">{str(not night).lower()}</item>
        <item name="android:listPreferredItemHeight">72dp</item>
        <item name="android:listChoiceBackgroundIndicator">@drawable/pdx217_row_background</item>
    </style>
</resources>
''')
    add("res/color/pdx217_switch_thumb.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false" android:color="@color/pdx217_container_high" />
    <item android:state_checked="true" android:color="@color/pdx217_on_primary" />
    <item android:color="@color/pdx217_on_surface" />
</selector>
''')
    add("res/color/pdx217_switch_track.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false" android:color="@color/pdx217_container" />
    <item android:state_checked="true" android:color="@color/pdx217_primary" />
    <item android:color="@color/pdx217_container_high" />
</selector>
''')
    add("res/drawable/pdx217_row_background.xml",'''<inset xmlns:android="http://schemas.android.com/apk/res/android"
    android:insetLeft="12dp" android:insetRight="12dp" android:insetTop="2dp" android:insetBottom="2dp">
    <ripple android:color="@color/pdx217_ripple">
        <item>
            <shape>
                <solid android:color="@color/pdx217_container" />
                <corners android:radius="24dp" />
            </shape>
        </item>
    </ripple>
</inset>
''')
    add("res/drawable/pdx217_switchbar.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_activated="true">
        <inset android:insetLeft="12dp" android:insetRight="12dp" android:insetTop="4dp" android:insetBottom="4dp">
            <shape><solid android:color="@color/pdx217_secondary_container" /><corners android:radius="32dp" /></shape>
        </inset>
    </item>
    <item>
        <inset android:insetLeft="12dp" android:insetRight="12dp" android:insetTop="4dp" android:insetBottom="4dp">
            <shape><solid android:color="@color/pdx217_container_high" /><corners android:radius="32dp" /></shape>
        </inset>
    </item>
</selector>
''')
    if kind=="colorgamut":
        add("res/drawable/pdx217_button.xml",'''<ripple xmlns:android="http://schemas.android.com/apk/res/android" android:color="@color/pdx217_ripple">
    <item><shape><solid android:color="@color/pdx217_primary" /><corners android:radius="24dp" /></shape></item>
</ripple>
''')
    return files

def update_privapp(root, raw):
    permissions=xml_read(raw)
    manifest=ET.parse(root/"frameworks/base/core/res/AndroidManifest.xml").getroot()
    levels={n.get(A+"name"):n.get(A+"protectionLevel","") for n in manifest.findall("permission")}
    name="android.permission.MANAGE_ACTIVITY_TASKS"
    require(name in levels,"Missing activity task permission definition")
    if "privileged" in levels[name].lower():
        entry=ET.SubElement(permissions,"privapp-permissions",{"package":"com.sonymobile.whitebalance"})
        ET.SubElement(entry,"permission",{"name":name})
    return xml_bytes(permissions)

def plan(root,audit,source):
    require((root/DISP/"display-v.mk").is_file() and (root/VEND/"Android.bp").is_file(),
            "Expected active pdx217 display-v implementation")
    ids=get_public_ids(root)
    with zipfile.ZipFile(audit) as z:
        wb=z.read("V-white-balance.apk")
        settings=z.read(str(SETTINGS))
        require((root/SETTINGS).read_bytes()==settings,
                "Settings display XML changed since audit; no changes applied")
        for rel in (DISP/"display-v.mk",VEND/"Android.bp",DISP/"whitebalance/AndroidManifest.xml"):
            require((root/rel).read_bytes()==z.read(str(rel)),f"Changed since audit: {rel}")
    changes={}
    wb_path=VEND/"WhiteBalance.compat.apk"
    gamut_path=VEND/"SomcColorGamut.compat.apk"
    require(not (root/wb_path).exists(),"Unexpected existing WhiteBalance.compat.apk")
    changes[wb_path]=patch_apk(wb,"whitebalance",ids)
    changes[gamut_path]=patch_apk((root/gamut_path).read_bytes(),"colorgamut",ids)
    bp=VEND/"Android.bp"
    changes[bp]=(root/bp).read_text().rstrip().encode()+b'''

android_app_import {
    name: "Pdx217VWhiteBalance",
    apk: "WhiteBalance.compat.apk",
    certificate: "platform",
    privileged: true,
    system_ext_specific: true,
    dex_preopt: { enabled: false },
    enforce_uses_libs: false,
}
'''
    mk=DISP/"display-v.mk"
    old=(root/mk).read_text()
    require(old.count("    Pdx217WhiteBalance \\\n")==1,"Cannot locate old WhiteBalance module")
    new=old.replace("    Pdx217WhiteBalance \\\n",
                    "    Pdx217VWhiteBalance \\\n    Pdx217VWhiteBalanceTheme \\\n    Pdx217VColorGamutTheme \\\n")
    overlay_dir=DISP/"settings-overlay"
    changes[mk]=(new.rstrip()+"\n\nDEVICE_PACKAGE_OVERLAYS += "+str(overlay_dir)+"\n").encode()
    changes[overlay_dir/SETTINGS]=settings_overlay(settings)
    old_dir=root/DISP/"whitebalance"
    with zipfile.ZipFile(audit) as z:
        oldfiles=[f for f in old_dir.rglob("*") if f.is_file()]
        require(oldfiles,"Missing old WhiteBalance source")
        for f in oldfiles:
            rel=f.relative_to(root)
            require(str(rel) in z.namelist() and z.read(str(rel))==f.read_bytes(),
                    f"Unreviewed old source: {rel}")
            changes[rel]=None
    seapp=DISP/"sepolicy/private/seapp_contexts"
    val=(root/seapp).read_text()
    require(val.count("name=org.pdx217.display.whitebalance ")==1 and
            "name=com.sonymobile.whitebalance " not in val,"Unexpected display app SELinux mapping")
    changes[seapp]=val.replace("name=org.pdx217.display.whitebalance ",
                              "name=com.sonymobile.whitebalance ").encode()
    priv=DISP/"privapp-permissions-pdx217-display.xml"
    changes[priv]=update_privapp(root,(root/priv).read_bytes())
    for kind in ("whitebalance","colorgamut"):
        for p,data in overlay_files(ids,kind).items():
            require(not (root/p).exists(),f"Existing overlay file: {p}")
            changes[p]=data
    prepared=DISP/"prepared-sha256.json"
    if (root/prepared).is_file():
        hashes=json.loads((root/prepared).read_text())
        for p in (gamut_path,wb_path):
            hashes[p.name]=sha(changes[p])
        changes[prepared]=(json.dumps(hashes,indent=2)+"\n").encode()
    changes[DISP/"patch-display-ui.py"]=source
    return changes

def validate_resources(root, changes, work_parent):
    aapt=root/"out/host/linux-x86/bin/aapt2"
    framework=root/"out/target/product/pdx217/system/framework/framework-res.apk"
    if not aapt.is_file() or not framework.is_file():
        print("Existing host aapt2/framework-res unavailable; skipping host resource link validation.")
        return
    with tempfile.TemporaryDirectory(prefix="display-ui-resource-check-",dir=work_parent) as work:
        work=Path(work)
        def run(*args):
            result=subprocess.run([str(aapt),*map(str,args)],text=True,
                                  stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            require(result.returncode==0,"Resource validation failed:\n"+result.stdout)
        for kind in ("whitebalance","colorgamut"):
            overlay=DISP/"themes"/kind
            dest=work/kind
            for p,data in changes.items():
                if p.is_relative_to(overlay) and data is not None:
                    f=dest/p.relative_to(overlay)
                    f.parent.mkdir(parents=True,exist_ok=True)
                    f.write_bytes(data)
            compiled=dest/"compiled.zip"
            run("compile","--dir",dest/"res","-o",compiled)
            run("link","-o",dest/"test.apk","--manifest",dest/"AndroidManifest.xml",
                "-I",framework,"--auto-add-overlay","--min-sdk-version","35",
                "--target-sdk-version","37",compiled)
            print(f"Host aapt2 resource compile/link passed: {kind}")
        for p,data in changes.items():
            if p.suffix==".apk" and data is not None:
                f=work/p.name
                f.write_bytes(data)
                run("dump","xmltree","--file","AndroidManifest.xml",f)
                print("Host aapt2 manifest check passed:",p.name)


def install(root,changes,backup_parent):
    stamp=datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    backup=backup_parent/("display-ui-backup-"+stamp)
    backup.mkdir(parents=True)
    original={}
    for p in changes:
        require(p.is_relative_to(DEV) or p.is_relative_to(VEND),f"Non-device change: {p}")
        dest=root/p
        require(not dest.is_symlink() and not any(q.is_symlink() for q in dest.parents if q!=root),
                f"Refusing symlink path: {p}")
        original[p]=dest.read_bytes() if dest.is_file() else None
        if original[p] is not None:
            dst=backup/p
            dst.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(dest,dst)
    state={str(p):{"before":sha(original[p]) if original[p] is not None else None,
                   "after":sha(changes[p]) if changes[p] is not None else None} for p in changes}
    (backup/"changes.json").write_text(json.dumps(state,indent=2)+"\n")
    applied=[]
    try:
        for p,new in changes.items():
            f=root/p
            actual=f.read_bytes() if f.is_file() else None
            require(actual==original[p],f"Concurrent change: {p}")
            applied.append(p)
            if new is None:
                f.unlink()
            else:
                f.parent.mkdir(parents=True,exist_ok=True)
                f.write_bytes(new)
            print(("Removed " if new is None else "Updated ")+str(p))
    except Exception:
        for p in reversed(applied):
            f=root/p
            if original[p] is None:
                f.unlink(missing_ok=True)
            else:
                f.parent.mkdir(parents=True,exist_ok=True)
                shutil.copy2(backup/p,f)
        raise
    print("Backups:",backup)
    print("Device and vendor display changes applied. No build or ADB changes made.")

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--yaap",type=Path,default=Path.cwd())
    p.add_argument("--audit",type=Path,required=True)
    p.add_argument("--dry-run",action="store_true")
    args=p.parse_args()
    root=args.yaap.resolve()
    audit=args.audit.resolve()
    changes=plan(root,audit,Path(__file__).read_bytes())
    validate_resources(root,changes,audit.parent)
    if args.dry_run:
        print(f"Validation passed: {len(changes)} planned changes.")
        return
    install(root,changes,audit.parent)

if __name__=="__main__":
    try:
        main()
    except (OSError,RuntimeError,ValueError,zipfile.BadZipFile) as exc:
        sys.exit(str(exc))
