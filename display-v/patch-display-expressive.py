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

# SPDX-License-Identifier: Apache-2.0
"""Refine the existing Sony display UI without changing calibration or display behavior."""

APPS = {
    "whitebalance": ("WhiteBalance.compat.apk", "e56e7a659b15cd8816d522475102cfe14adf298b9f8cc4f34f6b6d4f3a8843f6"),
    "colorgamut": ("SomcColorGamut.compat.apk", "f980c6d3be0663d4341ec47a1af3d775dd1c1ab8950c0de6a1b4cdc3f442c3e8"),
}
ATTR = {
    "textAppearance": 0x01010034, "textAppearanceLarge": 0x01010040,
    "textColorPrimary": 0x01010036, "textColorSecondary": 0x01010038,
    "text": 0x0101014f, "textSize": 0x01010095, "textColor": 0x01010098,
    "layout_width": 0x010100f4, "layout_height": 0x010100f5,
    "layout_weight": 0x01010181, "paddingStart": 0x010103b3,
    "paddingEnd": 0x010103b4, "paddingTop": 0x010100d7,
    "paddingBottom": 0x010100d9, "layout_marginStart": 0x010103b5,
    "layout_marginEnd": 0x010103b6, "thumbTint": 0x01010471,
    "trackTint": 0x010104d9, "minHeight": 0x01010140, "background": 0x010100d4,
    "tint": 0x01010121,
}

def dp(n):
    return (n << 8) | 1

def sp(n):
    return (n << 8) | 2

def set_attr(obj, node, name, typ, val):
    obj.android_attr(node, name, ATTR[name], typ, val)

def remove_attr(obj, node, name):
    matches = [p for k,p in obj.attrs(node) if k == name]
    require(len(matches) == 1, "Expected one attribute " + name)
    base = 16 + u16(node, 24)
    index = (matches[0] - base) // 20 + 1
    del node[matches[0]:matches[0]+20]
    put32(node,4,len(node))
    put16(node,28,u16(node,28)-1)
    for pos in (30,32,34):
        current=u16(node,pos)
        if current==index: put16(node,pos,0)
        elif current>index: put16(node,pos,current-1)

def custom_attr(obj, node, name, resource, value):
    require(obj.get(node,name) is None,"Existing custom attribute " + name)
    ns=obj.add_string("http://schemas.android.com/apk/res-auto")
    key=obj.add_string(name,resource)
    base=16+u16(node,24)
    count=u16(node,28)
    node[base+20*count:base+20*count]=struct.pack("<IIIHBBI",ns,key,UINT_MAX,8,0,5,value)
    put16(node,28,count+1)
    put32(node,4,len(node))

def add_title(obj, index, title):
    # Keep the title localized via the existing Sony string and leave the activity's label intact.
    tag=obj.add_string("TextView")
    line=u32(obj.chunks[index],8)
    start=bytearray(struct.pack("<HHIIIIIHHHHHH",0x102,16,36,line,UINT_MAX,UINT_MAX,tag,20,20,0,0,0,0))
    end=bytearray(struct.pack("<HHIIIII",0x103,16,24,line,UINT_MAX,UINT_MAX,tag))
    for name,typ,val in (
        ("text",1,title), ("textAppearance",2,ATTR["textAppearanceLarge"]),
        ("layout_width",0x10,UINT_MAX), ("layout_height",0x10,UINT_MAX-1),
        ("paddingStart",5,dp(24)), ("paddingEnd",5,dp(24)),
        ("paddingTop",5,dp(16)), ("paddingBottom",5,dp(16)),
    ):
        set_attr(obj,start,name,typ,val)
    obj.chunks[index+1:index+1]=[start,end]

def select(obj, rule):
    results=[(i,c,t,p) for i,c,t,p in obj.elements() if rule(c,t,p)]
    require(len(results)==1, f"Expected one layout element, found {len(results)}")
    return results[0]

def edit_layout(data, kind, name):
    obj=BinaryXml(data)
    if name in ("res/layout/activity_main.xml","res/layout/activity_image_enhancer_settings.xml",
                "res/layout-land/activity_image_enhancer_settings.xml"):
        index,root,_,_=select(obj,lambda c,t,p:not p)
        _,content,_,_=select(obj,lambda c,t,p:len(p)==1)
        require(obj.get(root,"orientation")==1,"Expected vertical activity root")
        set_attr(obj,content,"layout_height",5,dp(0))
        set_attr(obj,content,"layout_weight",4,0x3f800000)
        add_title(obj,index,0x7f0b0043 if kind=="whitebalance" else 0x7f10004b)
    elif kind=="whitebalance" and name.endswith("/fragment_main.xml"):
        _,bar,_,_=select(obj,lambda c,t,p:t=="com.sonymobile.whitebalance.SwitchBar")
        remove_attr(obj,bar,"theme")
        # Supply the original custom margin attributes directly after removing the fixed theme.
        custom_attr(obj,bar,"switchBarMarginStart",0x7f0300da,dp(28))
        custom_attr(obj,bar,"switchBarMarginEnd",0x7f0300d9,dp(26))
        set_attr(obj,bar,"layout_height",5,dp(68))
        if name.startswith("res/layout/"):
            _,block,_,_=select(obj,lambda c,t,p:t=="include" and obj.get(c,"layout_marginStart") is not None)
            set_attr(obj,block,"layout_marginStart",5,dp(0))
    elif name.endswith("/seekbar_block.xml"):
        _,root,_,_=select(obj,lambda c,t,p:not p)
        for attr,value in (("paddingStart",16),("paddingEnd",16),("paddingTop",8),("paddingBottom",8)):
            set_attr(obj,root,attr,5,dp(value))
        for _,c,t,p in obj.elements():
            if t=="TextView":
                set_attr(obj,c,"textColor",2,ATTR["textColorPrimary"])
                set_attr(obj,c,"textSize",5,sp(14))
    elif name.endswith("/switch_bar.xml"):
        _,label,_,_=select(obj,lambda c,t,p:t=="TextView")
        set_attr(obj,label,"textColor",2,ATTR["textColorPrimary"])
        set_attr(obj,label,"textSize",5,sp(16))
        _,sw,_,_=select(obj,lambda c,t,p:t=="Switch")
        if kind=="whitebalance":
            for attr in ("thumbTint","trackTint"):
                set_attr(obj,sw,attr,1,0)
        elif obj.get(sw,"theme") is not None:
            remove_attr(obj,sw,"theme")
    elif name.endswith(("/preference_item_view.xml","/radio_button_preference.xml")):
        for _,c,t,p in obj.elements():
            if t=="TextView":
                is_title=obj.get(c,"id")==0x01020016
                set_attr(obj,c,"textSize",5,sp(16 if is_title else 14))
                set_attr(obj,c,"textColor",2,ATTR["textColorPrimary" if is_title else "textColorSecondary"])
    elif name.endswith(("/preference_switch.xml","/preference_switch_post_nagara.xml")):
        texts=[c for _,c,t,p in obj.elements() if t=="TextView"]
        require(len(texts)==2 and obj.get(texts[0],"textAppearance") is not None,
                "Unexpected switch title and description layout")
        for index,c in enumerate(texts):
            set_attr(obj,c,"textSize",5,sp(16 if index==0 else 14))
            set_attr(obj,c,"textColor",2,ATTR["textColorPrimary" if index==0 else "textColorSecondary"])
    elif name.endswith("/preference_category_material_settings.xml"):
        _,c,_,_=select(obj,lambda c,t,p:t=="TextView" and obj.get(c,"id")==0x01020016)
        set_attr(obj,c,"textSize",5,sp(14))
        set_attr(obj,c,"textColor",2,ATTR["textColorPrimary"])
    elif name.endswith(("/preference_footer.xml","/switch_text.xml")):
        for _,c,t,p in obj.elements():
            if t=="TextView":
                set_attr(obj,c,"textSize",5,sp(14))
                set_attr(obj,c,"textColor",2,ATTR["textColorSecondary"])
            elif t=="ImageView":
                set_attr(obj,c,"tint",2,ATTR["textColorSecondary"])
    else:
        raise RuntimeError("Unknown layout " + name)
    result=obj.finish()
    check=BinaryXml(result)
    nodes=list(check.elements())
    require(nodes,"Empty modified layout")
    return result

def dex_methods(data):
    # Locate original method bodies without changing DEX offsets or reference tables.
    require(data[:4]==b"dex\n","Unexpected DEX header")
    def leb(p):
        val=0
        for shift in range(0,35,7):
            b=data[p]; p+=1; val|=(b&127)<<shift
            if not b&128: return val,p
        raise RuntimeError("Invalid DEX LEB128")
    def string(i):
        _,p=leb(u32(data,u32(data,60)+i*4))
        return bytes(data[p:data.index(0,p)]).decode("utf8",errors="replace")
    def type_desc(i): return string(u32(data,u32(data,68)+i*4))
    result={}
    for i in range(u32(data,96)):
        p=u32(data,100)+32*i
        cls=type_desc(u32(data,p))
        if cls not in ("Lcom/sonymobile/whitebalance/WhiteBalanceActivity;",
                       "Lcom/sonymobile/whitebalance/PresetSeekBar;"):
            continue
        p=u32(data,p+24)
        counts=[]
        for _ in range(4):
            n,p=leb(p); counts.append(n)
        for n in counts[:2]:
            for _ in range(n): _,p=leb(p); _,p=leb(p)
        for n in counts[2:]:
            idx=0
            for _ in range(n):
                delta,p=leb(p); idx+=delta
                _,p=leb(p); code,p=leb(p)
                name=string(u32(data,u32(data,92)+8*idx+4))
                if (cls.endswith("WhiteBalanceActivity;") and name=="setupActionBar") or (cls.endswith("PresetSeekBar;") and name=="init"):
                    require(name not in result and code,"Unexpected overloaded UI method")
                    result[name]=code
    return result

def patch_wb_dex(data):
    d=bytearray(data); methods=dex_methods(d)
    require(set(methods)=={"setupActionBar","init"},"Missing audited white balance methods")
    bar=methods["setupActionBar"]
    require(u32(d,bar+12)==12 and u16(d,bar+6)==0,"Unexpected action bar code")
    require(u16(d,bar+16+12)==0x0113 and u16(d,bar+16+14)==0x000c,
            "Unexpected action bar display options")
    put16(d,bar+16+14,4)
    code=methods["init"]
    old=[0x0022,0x00d6,0x1070,0x03e9,0x0000,0x205b,0x6f5d,
         0x2054,0x6f5d,0x0115,0xff00,0x206e,0x03f7,0x0010,
         0x2054,0x6f5d,0x0115,0x4080,0x206e,0x0400,0x0010,
         0x2054,0x6f5d,0x1112,0x206e,0x03f6,0x0010,
         0x2054,0x6f5d,0x0115,0x41f0,0x206e,0x0402,0x0010,0x000e]
    require(u32(d,code+12)==len(old) and u16(d,code+6)==0 and
            u16(d,code)==4 and u16(d,code+2)==2 and
            struct.unpack_from("<"+"H"*len(old),d,code+16)==tuple(old),
            "Unexpected preset tick drawing implementation")
    # Resolve the already themed preset color through Context.getColor instead of hard-coded black.
    # Reuse the Paint register to keep the original method's bytecode size.
    new=old[:9]+[
        0x0114,0x004e,0x7f05,
        0x206e,0x0274,0x0013,0x010a,
        0x206e,0x03f7,0x0010,
        0x0115,0x4080,0x206e,0x0400,0x0010,
        0x1112,0x206e,0x03f6,0x0010,
        0x0115,0x41f0,0x206e,0x0402,0x0010,
        0x000e,0x0000]
    require(len(new)==len(old),"Unexpected patched method size")
    struct.pack_into("<"+"H"*len(new),d,code+16,*new)
    put32(d,code+8,0)
    d[12:32]=hashlib.sha1(d[32:]).digest()
    put32(d,8,zlib.adler32(d[12:]))
    return bytes(d)

LAYOUTS={
    "whitebalance": [
        "res/layout/activity_main.xml","res/layout/fragment_main.xml","res/layout-land/fragment_main.xml",
        "res/layout/seekbar_block.xml","res/layout/switch_bar.xml","res/layout/preference_item_view.xml",
        "res/layout/switch_text.xml","res/layout/preference_footer.xml"],
    "colorgamut": [
        "res/layout/activity_image_enhancer_settings.xml","res/layout-land/activity_image_enhancer_settings.xml",
        "res/layout/radio_button_preference.xml","res/layout/preference_switch.xml",
        "res/layout/preference_switch_post_nagara.xml","res/layout/switch_bar.xml",
        "res/layout/preference_category_material_settings.xml","res/layout/preference_footer.xml"],
}

SOURCE_ENTRIES = {'whitebalance': {'res/layout/activity_main.xml': ('811d381a327adc158fd5192ca024c7bf90b2af4be4510f2549c63b1321524ce2',
                                                   '082a592ef7192abc3f6a55acb9989b00ade72b6bcc947ac15de08b0f21a7b98f'),
                  'res/layout/fragment_main.xml': ('c2ff77b325d26c93c3c6263c770ef0423ff77a7a852f2e4762338c301c0079ef',
                                                   '1b6aeae36834cb42e22cc2b7c73c952936843751383dc46407ad406e8fac59c9'),
                  'res/layout-land/fragment_main.xml': ('907b203dc55d2fd57d9b1f193b300a3fb5b284efeb4b172fae8f6636b6c7be45',
                                                        '9e99adc59b894efd28035d73684731f6c19eec24a46efe4f3ea72a2cdb401d60'),
                  'res/layout/seekbar_block.xml': ('3f3a72bca51e369ad79aff7cc237b69b83dd96e46ac14c74770be5e0dc819b86',
                                                   '6c9c53de6368fd570714dcc8d00599f635cb57aa913cb64b7b10d6d079108497'),
                  'res/layout/switch_bar.xml': ('ca31531fa547a9481ddc2959ff3de77012a272fa404ee2cb1b681a6330a05165',
                                                '1fa500e85cc77c0d4e464a1a2cbfaa7ad5b7bce1ee431df027709c7eb4c6867a'),
                  'res/layout/preference_item_view.xml': ('9d7f067d5096852f96545844176281d4ce5dd8d58f906deca9281685332ac7f9',
                                                          '7ab9a7f2b146eab35b90c98d1a51e6be7b436b990f9ae69fd977696725c902f7'),
                  'res/layout/switch_text.xml': ('70a23c55e14d38dbebf793167e15530ae4f6ef9ffb6feac4203dce5923cc0559',
                                                 '2c864259061e8a363dde37700e3742893ec55922d29383dae06707ed95f9dfe8'),
                  'res/layout/preference_footer.xml': ('95a5f680c79ee9ae11625234fc871f9e4102e844b5347a7282511aef11cdbb47',
                                                       '7dc782e3d2d1fc05e7ca9709fc72d462f8ec3b2b7652892502649554134f5066'),
                  'classes.dex': ('b87ed2472e6442a43c72d6b516295c7eb463edf9a6d06104ddb65f180e896b49',
                                  '470a6829d0749e5185ee710ce3fc001db2d925787e2dd63ef7e122c32e1e8551')},
 'colorgamut': {'res/layout/activity_image_enhancer_settings.xml': ('78784a2abf164de36f674661195a9e8ef39cd82512661c6a2d03f49de6368ecf',
                                                                    'b35b5bf9374ba9979c743587468909f8f770cfc601816c2d350f5771421d6127'),
                'res/layout-land/activity_image_enhancer_settings.xml': ('b4935bc66cd6dd2895f492cc764955c18edc02eda2ae5d4c8335bbe3db04504d',
                                                                         'ed3727e6d40be1a085277d8884b8747ebcbc374f65caafd46fdcf056d28152a1'),
                'res/layout/radio_button_preference.xml': ('453f28ccf9542e2c1d7d77e1360cd6e3d35478c62a1c763fefb4666434ff3c5e',
                                                           '33839e1519caeda339ee3a66eb29b969b10384dd52167b44cdba892e79bec94c'),
                'res/layout/preference_switch.xml': ('a2a99d9af2f20e00027056c035561ff218ca30d144ec0c52e629ac8668e0d870',
                                                     'c5597807e22b695664189464fe89103e1eea3e8eabe2af6a5ec12514c2ac2f59'),
                'res/layout/preference_switch_post_nagara.xml': ('6a65a824013fffaedafb34b6ca3db004c5b0d650769c84fe987608b04bda6fe3',
                                                                 '07f63ba8a8ae48a583d0007b76effa135ee42b6ede72c17f2fb4eab3d082ad17'),
                'res/layout/switch_bar.xml': ('c6888f44c8826d5b4cc738deac970f6e2da940d5bf0a161f743013dc664b069e',
                                              '366617ad8eeb751b0e3ff506166100bbb1a26f006311890820a6d865e53a14ae'),
                'res/layout/preference_category_material_settings.xml': ('fb41f79410ac00cfc555835d4e3fb9cdfd5f98cb60b54779c8fb57c48ecf6c1c',
                                                                         'cc1ab3b93b199ecd82c0d8ed794bee0b874f8d0f6b31dbf93b67057d302138fc'),
                'res/layout/preference_footer.xml': ('bcea249d49f4164dcc4a9ef5f42b8d67220d48d907a3f0cef5234cb79549bb71',
                                                     'd83e6c013246ae60dff5d0439db7f26307337481657acaac20b0ab43f23c2edd')}}

WB_SPACING = {
    "res/layout/fragment_main.xml": "818de60ff5b289a18831b38b67aacbda4a46e8148c0252e74658b43efb37ffba",
    "res/layout-land/fragment_main.xml": "08ef1963760e4d32d4efcd7256842aa7cff350e964461919e8c3e329e654e93a",
    "res/layout/preference_footer.xml": "3e76ed3b49cb3a7781a4ae4cd8a499e768857e5b9d574ad3ebf21931b71186e5",
}

def collect_apk(root, kind):
    path=VEND/APPS[kind][0]
    source=(root/path).read_bytes()
    with zipfile.ZipFile(io.BytesIO(source)) as old:
        require(old.testzip() is None and len(old.namelist())==len(set(old.namelist())),"Invalid APK")
        require(sha(old.read("resources.arsc"))==APPS[kind][1], "Unexpected donor resource table: "+str(path))
        entries={}
        for filename,(before,after) in SOURCE_ENTRIES[kind].items():
            data=old.read(filename)
            if kind=="whitebalance" and filename in WB_SPACING:
                expected=WB_SPACING[filename]
                if sha(data)==expected:
                    continue
                if sha(data)==before:
                    data=edit_layout(data,kind,filename)
                require(sha(data)==after,"Unexpected spacing source: "+filename)
                obj=BinaryXml(data)
                footer=filename.endswith("preference_footer.xml")
                layout=0x7f0a0026 if footer else 0x7f0a0029
                _,node,_,_=select(obj,lambda c,t,p:t=="include" and obj.get(c,"layout")==layout)
                if footer:
                    obj.android_attr(node,"visibility",0x010100dc,0x10,1)
                else:
                    obj.android_attr(node,"layout_marginTop",0x010100f8,5,dp(8))
                result=obj.finish()
                require(sha(result)==expected,"Unexpected spacing output: "+filename)
                entries[filename]=result
                continue
            if sha(data)==after:
                continue
            require(sha(data)==before, "Unexpected existing entry: "+str(path)+"/"+filename+" (SHA-256: "+sha(data)+")")
            result=patch_wb_dex(data) if filename=="classes.dex" else edit_layout(data,kind,filename)
            require(sha(result)==after, "Unexpected output: "+filename)
            entries[filename]=result
        if not entries:
            return path,source,False
        buf=io.BytesIO()
        with zipfile.ZipFile(buf,"w") as new:
            new.comment=old.comment
            for entry in old.infolist():
                if SIGNATURE.fullmatch(entry.filename):
                    continue
                new.writestr(copy.copy(entry),entries.get(entry.filename,old.read(entry.filename)))
        result=buf.getvalue()
        with zipfile.ZipFile(io.BytesIO(result)) as new:
            require(new.testzip() is None,"Patched APK CRC failure")
            for n in new.namelist():
                if n not in entries:
                    require(old.read(n)==new.read(n),"Unrelated entry changed: "+n)
            require(new.read("AndroidManifest.xml")==old.read("AndroidManifest.xml") and
                    new.read("resources.arsc")==old.read("resources.arsc"),"Unexpected metadata change")
        print(kind+": "+str(len(entries))+" UI entries updated.")
        return path,result,True

def get_public_ids(root):
    ids={}
    for f in sorted((root/"frameworks/base/core/res/res/values").glob("public*.xml")):
        for el in ET.parse(f).getroot():
            if el.tag=="public" and all(el.get(k) for k in ("type","name","id")):
                ids[el.get("type")+"/"+el.get("name")]=int(el.get("id"),0)
    return ids

def theme_files(root,kind):
    base=DISP/"themes"/kind
    changes={}
    def add(name,data):
        changes[base/name]=data.encode() if isinstance(data,str) else data
    def xml(name):
        return ET.parse(root/base/name).getroot()
    mapping=xml("res/xml/overlays.xml")
    mapped={i.get("target"):i for i in mapping}
    require("style/AppTheme" in mapped,"Previous display theme not installed")
    def map_resource(target,value):
        if target in mapped:
            mapped[target].set("value",value)
        else:
            mapped[target]=ET.SubElement(mapping,"item",{"target":target,"value":value})
    if kind=="whitebalance":
        map_resource("style/AppTheme","@style/Pdx217ExpressiveMain")
    else:
        map_resource("style/AppTheme.Light","@style/Pdx217ExpressiveMain")
        map_resource("style/Switch.SettingsLib","@style/Pdx217Switch")
        map_resource("style/ActionPrimaryButton","@style/Pdx217PrimaryButton")
        map_resource("style/ActionPrimaryButtonPostNagara","@style/Pdx217PrimaryButton")
    add("res/xml/overlays.xml",xml_bytes(mapping))
    ids=get_public_ids(root)
    for night in (False,True):
        mode="dark" if night else "light"
        folder="res/values-night" if night else "res/values"
        colors=xml(folder+"/colors.xml")
        values={i.get("name"):i for i in colors}
        for key,fallback in (("on_surface_variant","on_surface"),("outline","on_surface_variant")):
            name="pdx217_"+key
            dynamic="system_"+key+"_"+mode
            value="@android:color/"+dynamic if "color/"+dynamic in ids else "@color/pdx217_"+fallback
            if name not in values: values[name]=ET.SubElement(colors,"color",{"name":name})
            values[name].text=value
        add(folder+"/colors.xml",xml_bytes(colors))
        styles=xml(folder+"/styles.xml")
        display=next((s for s in styles if s.get("name")=="Pdx217ExpressiveDisplay"),None)
        require(display is not None,"Expected existing expressive style")
        def upsert(style,name,value):
            item=next((n for n in style if n.get("name")==name),None)
            if item is None: item=ET.SubElement(style,"item",{"name":name})
            item.text=value
        def style(name,parent,items):
            el=next((e for e in styles if e.get("name")==name),None)
            if el is None:
                el=ET.SubElement(styles,"style",{"name":name,"parent":parent})
            else:
                el.set("parent",parent)
            for n,v in items.items(): upsert(el,n,v)
        for key,value in {
            "android:textColorPrimary":"@color/pdx217_text_primary",
            "android:textColorSecondary":"@color/pdx217_on_surface_variant",
            "android:colorControlNormal":"@color/pdx217_on_surface_variant",
            "android:actionBarStyle":"@style/Pdx217ActionBar",
            "android:actionBarSize":"56dp",
            "android:homeAsUpIndicator":"@drawable/pdx217_back",
            "android:switchStyle":"@style/Pdx217Switch",
            "android:textAppearanceLarge":"@style/Pdx217DisplayHeading",
            "android:listPreferredItemHeight":"64dp",
        }.items(): upsert(display,key,value)
        style("Pdx217ExpressiveMain","Pdx217ExpressiveDisplay",{
            "android:actionBarStyle":"@style/Pdx217MainActionBar",
            "android:actionBarSize":"48dp",
        })
        style("Pdx217ActionBar","@android:style/Widget.DeviceDefault.Light.ActionBar.Solid",{
            "android:background":"@color/pdx217_surface",
            "android:elevation":"0dp",
            "android:titleTextStyle":"@style/Pdx217ActionBarTitle",
        })
        style("Pdx217MainActionBar","Pdx217ActionBar",{
            "android:displayOptions":"homeAsUp",
        })
        style("Pdx217ActionBarTitle","@android:style/TextAppearance.DeviceDefault.Large",{
            "android:textSize":"20sp","android:textColor":"@color/pdx217_on_surface",
        })
        style("Pdx217Switch","@android:style/Widget.CompoundButton",{
            "android:button":"@null",
            "android:thumb":"@drawable/pdx217_thumb",
            "android:track":"@drawable/pdx217_track",
            "android:thumbTint":"@null","android:trackTint":"@null",
            "android:switchMinWidth":"52dp",
            "android:splitTrack":"false",
            "android:showText":"false",
        })
        if kind=="colorgamut":
            style("Pdx217PrimaryButton","@android:style/Widget.DeviceDefault.Button",{
                "android:background":"@drawable/pdx217_button",
                "android:textColor":"@color/pdx217_button_text",
                "android:textAllCaps":"false",
                "android:textSize":"14sp","android:minHeight":"48dp",
                "android:paddingStart":"20dp","android:paddingEnd":"20dp",
            })
        add(folder+"/styles.xml",xml_bytes(styles))
    for folder,size in (("res/values","32sp"),("res/values-land","22sp")):
        add(folder+"/pdx217_heading.xml",f'''<resources>
    <style name="Pdx217DisplayHeading" parent="@android:style/TextAppearance.DeviceDefault.Large">
        <item name="android:textSize">{size}</item>
        <item name="android:textColor">?android:attr/textColorPrimary</item>
        <item name="android:textStyle">normal</item>
    </style>
</resources>
''')
    add("res/color/pdx217_text_primary.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false" android:color="@color/pdx217_on_surface_variant" />
    <item android:color="@color/pdx217_on_surface" />
</selector>
''')
    add("res/drawable/pdx217_back.xml",'''<layer-list xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:width="40dp" android:height="40dp" android:gravity="center">
        <shape android:shape="oval"><solid android:color="@color/pdx217_container" /></shape>
    </item>
    <item android:width="24dp" android:height="24dp" android:gravity="center" android:drawable="@drawable/pdx217_back_arrow" />
</layer-list>
''')
    add("res/drawable/pdx217_back_arrow.xml",'''<vector xmlns:android="http://schemas.android.com/apk/res/android" android:width="24dp" android:height="24dp"
    android:viewportWidth="24" android:viewportHeight="24" android:autoMirrored="true">
    <path android:fillColor="@color/pdx217_on_surface" android:pathData="M20,11H7.83l5.59,-5.59L12,4l-8,8 8,8 1.42,-1.41L7.83,13H20z" />
</vector>
''')
    add("res/drawable/pdx217_track.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false"><shape><size android:width="52dp" android:height="32dp" /><corners android:radius="16dp" /><solid android:color="@color/pdx217_container" /><stroke android:width="2dp" android:color="@color/pdx217_container_high" /></shape></item>
    <item android:state_checked="true"><shape><size android:width="52dp" android:height="32dp" /><corners android:radius="16dp" /><solid android:color="@color/pdx217_primary" /></shape></item>
    <item><shape><size android:width="52dp" android:height="32dp" /><corners android:radius="16dp" /><solid android:color="@color/pdx217_container_high" /><stroke android:width="2dp" android:color="@color/pdx217_outline" /></shape></item>
</selector>
''')
    add("res/drawable/pdx217_thumb.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android" android:constantSize="true">
    <item android:state_enabled="false"><inset android:inset="5dp"><shape android:shape="oval"><size android:width="18dp" android:height="18dp" /><solid android:color="@color/pdx217_on_surface_variant" /></shape></inset></item>
    <item android:state_checked="true"><inset android:inset="3dp"><shape android:shape="oval"><size android:width="22dp" android:height="22dp" /><solid android:color="@color/pdx217_on_primary" /></shape></inset></item>
    <item><inset android:inset="6dp"><shape android:shape="oval"><size android:width="16dp" android:height="16dp" /><solid android:color="@color/pdx217_outline" /></shape></inset></item>
</selector>
''')
    add("res/drawable/pdx217_switchbar.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false">
        <inset android:insetLeft="12dp" android:insetRight="12dp" android:insetTop="4dp" android:insetBottom="4dp">
            <shape><solid android:color="@color/pdx217_container" /><corners android:radius="32dp" /></shape>
        </inset>
    </item>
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
        add("res/color/pdx217_button_text.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false" android:color="@color/pdx217_on_surface_variant" />
    <item android:color="@color/pdx217_on_primary" />
</selector>
''')
        add("res/drawable/pdx217_button.xml",'''<selector xmlns:android="http://schemas.android.com/apk/res/android">
    <item android:state_enabled="false"><shape><solid android:color="@color/pdx217_container_high" /><corners android:radius="24dp" /></shape></item>
    <item><ripple android:color="@color/pdx217_ripple"><item><shape><solid android:color="@color/pdx217_primary" /><corners android:radius="24dp" /></shape></item></ripple></item>
</selector>
''')
    return changes

def plan(root):
    require((root/DISP/"display-v.mk").is_file() and (root/VEND/"Android.bp").is_file(),
            "Run in the existing pdx217 YAAP source tree")
    changes={}
    all_themes={}
    for kind in APPS:
        path,data,changed=collect_apk(root,kind)
        if changed: changes[path]=data
        all_themes.update(theme_files(root,kind))
    changes.update({p:data for p,data in all_themes.items() if not (root/p).is_file() or (root/p).read_bytes()!=data})
    prepared=DISP/"prepared-sha256.json"
    if (root/prepared).is_file():
        hashes=json.loads((root/prepared).read_text())
        for kind,(name,_) in APPS.items():
            path=VEND/name
            hashes[name]=sha(changes[path] if path in changes else (root/path).read_bytes())
        new=(json.dumps(hashes,indent=2)+"\n").encode()
        if new!=(root/prepared).read_bytes(): changes[prepared]=new
    script=DISP/"patch-display-expressive.py"
    data=Path(__file__).read_bytes()
    if not (root/script).is_file() or (root/script).read_bytes()!=data:
        changes[script]=data
    return changes,all_themes

def validate(root,changes,all_themes,work):
    aapt=root/"out/host/linux-x86/bin/aapt2"
    framework=root/"out/target/product/pdx217/system/framework/framework-res.apk"
    if not framework.is_file():
        framework=root/"out/soong/.intermediates/frameworks/base/core/res/framework-res/android_common/package-res.apk"
    require(aapt.is_file() and framework.is_file(),"Existing built aapt2/framework-res.apk required for resource validation")
    ids=get_public_ids(root)
    for attr,expected in ATTR.items():
        if "attr/"+attr in ids:
            require(ids["attr/"+attr]==expected,"Framework attr mismatch: "+attr)
    def run(*args):
        cmd=[str(aapt),*map(str,args)]
        result=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        require(result.returncode==0,"aapt2 validation failed:\n"+result.stdout)
    with tempfile.TemporaryDirectory(prefix="pdx217-display-validation-",dir=work) as tmp:
        tmp=Path(tmp)
        for kind in APPS:
            overlay=DISP/"themes"/kind
            dest=tmp/kind
            shutil.copytree(root/overlay,dest)
            for p,data in all_themes.items():
                if p.is_relative_to(overlay):
                    f=dest/p.relative_to(overlay); f.parent.mkdir(parents=True,exist_ok=True); f.write_bytes(data)
            compiled=dest/"compiled.zip"
            run("compile","--dir",dest/"res","-o",compiled)
            run("link","-o",dest/"test.apk","--manifest",dest/"AndroidManifest.xml",
                "-I",framework,"--auto-add-overlay","--min-sdk-version","35","--target-sdk-version","37",compiled)
            apk=tmp/APPS[kind][0]; path=VEND/APPS[kind][0]
            apk.write_bytes(changes[path] if path in changes else (root/path).read_bytes())
            for name in LAYOUTS[kind]:
                run("dump","xmltree","--file",name,apk)
            print("AAPT2 compile/link and compiled layout validation:",kind)

def install(root,changes,work):
    if not changes:
        print("Already applied; no changes."); return
    stamp=datetime.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    backup=work/("display-expressive-backup-"+stamp)
    original={}
    for p in changes:
        require(p.is_relative_to(DEV) or p.is_relative_to(VEND),"Unexpected target "+str(p))
        dest=root/p
        require(not dest.is_symlink() and not any(q.is_symlink() for q in dest.parents if q!=root),
                "Refusing to write through symlink: "+str(p))
        original[p]=dest.read_bytes() if dest.is_file() else None
        if original[p] is not None:
            saved=backup/p; saved.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(dest,saved)
            require(saved.read_bytes()==original[p],"Backup validation failed")
    backup.mkdir(parents=True,exist_ok=True)
    (backup/"changes.json").write_text(json.dumps({str(p):{"before":sha(v) if v is not None else None,
                                                        "after":sha(changes[p])}
                                                  for p,v in original.items()},indent=2)+"\n")
    applied=[]
    try:
        for p,data in changes.items():
            f=root/p
            require((f.read_bytes() if f.is_file() else None)==original[p],"Concurrent change: "+str(p))
            f.parent.mkdir(parents=True,exist_ok=True)
            staged=f.with_name("."+f.name+"."+stamp)
            try:
                staged.write_bytes(data)
                staged.chmod(f.stat().st_mode & 0o777 if f.exists() else 0o644)
                staged.replace(f)
                applied.append(p)
            finally:
                staged.unlink(missing_ok=True)
            require(f.read_bytes()==data,"Write validation failed")
            print("Updated:",p)
    except BaseException:
        for p in reversed(applied):
            f=root/p
            if original[p] is None: f.unlink(missing_ok=True)
            else: shutil.copy2(backup/p,f)
        raise
    print("Backups:",backup)
    print("Display UI only. No ADB, common source or build changes.")

def main():
    p=argparse.ArgumentParser(description="Refine existing Xperia display UI")
    p.add_argument("--yaap",type=Path,default=Path.cwd())
    p.add_argument("--work",type=Path,required=True)
    p.add_argument("--check",action="store_true")
    a=p.parse_args()
    root=a.yaap.resolve(); work=a.work.resolve()
    require(work.is_dir(),"Work directory must exist")
    changes,themes=plan(root)
    validate(root,changes,themes,work)
    if a.check:
        print("Validation passed:",len(changes),"planned changes; nothing written.")
    else:
        install(root,changes,work)

if __name__=="__main__":
    try:
        main()
    except (OSError,RuntimeError,ValueError,zipfile.BadZipFile) as e:
        sys.exit(str(e))
