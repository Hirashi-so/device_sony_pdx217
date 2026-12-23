import struct,zipfile,re,sys
def inspect(d,pat,method,detail):
 u=lambda x: struct.unpack_from('<I',d,x)[0]
 h=lambda x: struct.unpack_from('<H',d,x)[0]
 def leb(o):
  v=0;b=0
  while True:
   x=d[o];o+=1;v|=(x&127)<<b
   if not x&128:return v,o
   b+=7
 st=[]
 for i in range(u(56)):
  _,o=leb(u(u(60)+i*4));st.append(d[o:d.index(0,o)].decode('utf8','replace'))
 ty=[st[u(u(68)+4*i)] for i in range(u(64))]
 proto=[]
 for i in range(u(72)):
  o=u(76)+12*i;p=u(o+8);proto.append('('+''.join(ty[h(p+4+2*j)] for j in range(u(p)))+')'+ty[u(o+4)] if p else '()'+ty[u(o+4)])
 met=[ty[h(o)]+'->'+st[u(o+4)]+proto[h(o+2)] for o in range(u(92),u(92)+8*u(88),8)]
 fld=[ty[h(o)]+'->'+st[u(o+4)]+':'+ty[h(o+2)] for o in range(u(84),u(84)+8*u(80),8)]
 def length(op,v,pc,units):
  if op==0:
   if v==0x100:return 4+units[pc+1]*2
   if v==0x200:return 2+units[pc+1]*4
   if v==0x300:return 4+(units[pc+1]*(units[pc+2]+(units[pc+3]<<16))+1)//2
   return 1
  if op==0x18:return 5
  if op in (0xfa,0xfb):return 4
  if op in (0x03,0x06,0x09,0x14,0x17,0x1b,0x24,0x25,0x26,0x2a,0x2b,0x2c,0xfc,0xfd) or 0x6e<=op<=0x72 or 0x74<=op<=0x78:return 3
  if op in (0x02,0x05,0x08,0x13,0x15,0x16,0x19,0x1a,0x1c,0x1f,0x20,0x22,0x23,0x29,0xfe,0xff) or 0x2d<=op<=0x3d or 0x44<=op<=0x6d or 0x90<=op<=0xaf or 0xd0<=op<=0xe2:return 2
  return 1
 for i in range(u(96)):
  o=u(100)+32*i;name=ty[u(o)];off=u(o+24)
  if not off or not re.search(pat,name):continue
  print('CLASS',name);counts=[]
  for j in range(4):v,off=leb(off);counts.append(v)
  for count in counts[:2]:
   idx=0
   for j in range(count):v,off=leb(off);idx+=v;v,off=leb(off)
  for count in counts[2:]:
   idx=0
   for j in range(count):
    v,off=leb(off);idx+=v;access,off=leb(off);code,off=leb(off)
    if not re.search(method,met[idx]):continue
    if detail==0:print('METHOD',met[idx]);continue
    if not code:continue
    n=u(code+12);units=struct.unpack_from('<'+'H'*n,d,code+16);pc=0
    print('METHOD',met[idx])
    while pc<n:
     v=units[pc];op=v&255;l=length(op,v,pc,units);annotation=''
     if op in (0x1a,0x1b):annotation=st[units[pc+1] if op==0x1a else units[pc+1]+(units[pc+2]<<16)]
     if 0x6e<=op<=0x72 or 0x74<=op<=0x78:annotation=met[units[pc+1]]
     if 0x52<=op<=0x6d:annotation=fld[units[pc+1]]
     if op in (0x1c,0x1f,0x20,0x22,0x23,0x24,0x25):annotation=ty[units[pc+1]]
     if annotation or detail==2:print(f'{pc:04x}:',' '.join(f'{q:04x}' for q in units[pc:pc+l]),annotation)
     pc+=l
if __name__=='__main__':
 with zipfile.ZipFile(sys.argv[1]) as z:
  for n in z.namelist():
   if re.fullmatch(r'classes\d*\.dex',n):
    inspect(z.read(n),sys.argv[2],sys.argv[3] if len(sys.argv)>3 else '.',int(sys.argv[4]) if len(sys.argv)>4 else 0)
