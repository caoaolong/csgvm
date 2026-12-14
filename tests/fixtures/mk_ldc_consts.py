import struct, pathlib
def u1(x): return bytes([x & 255])
def u2(x): return struct.pack(">H", x)
def u4(x): return struct.pack(">I", x)
# CP: 1 Utf8 main, 2 Utf8 ([Ljava/lang/String;)V, 3 Utf8 Code, 4 Utf8 LdcConsts,
# 5 Utf8 java/lang/Object, 6 Class#5, 7 Class#4, 8 Utf8 (I)V, 9 MethodType#8,
# 10 Utf8 java/lang/Math, 11 Class#10, 12 Utf8 abs, 13 Utf8 (I)I, 14 NAT#12,#13,
# 15 Methodref#11,#14, 16 MH kind=6 ref=#15, 17 Utf8 java/lang/System,
# 18 Class#17, 19 Utf8 out, 20 Utf8 Ljava/io/PrintStream;, 21 Fieldref#18,#NAT out
# 22 NAT#19,#20, 23 Utf8 java/io/PrintStream, 24 Class#23, 25 Utf8 println,
# 26 Utf8 (Ljava/lang/Object;)V, 27 Methodref#24,#NAT println, 28 NAT#25,#26
cp = [None]
def utf8(s):
    b = s.encode(); cp.append(("utf8", b)); return len(cp)-1
def cls(i):
    cp.append(("class", i)); return len(cp)-1
def nat(n,d):
    cp.append(("nat", n, d)); return len(cp)-1
def mref(c,n):
    cp.append(("mref", c, n)); return len(cp)-1
def fref(c,n):
    cp.append(("fref", c, n)); return len(cp)-1
def mt(i):
    cp.append(("mt", i)); return len(cp)-1
def mh(k,i):
    cp.append(("mh", k, i)); return len(cp)-1

u_main = utf8("main")
u_desc = utf8("([Ljava/lang/String;)V")
u_code = utf8("Code")
u_this = utf8("LdcConsts")
u_obj = utf8("java/lang/Object")
c_obj = cls(u_obj)
c_this = cls(u_this)
u_mtd = utf8("(I)V")
c_mt = mt(u_mtd)
u_math = utf8("java/lang/Math")
c_math = cls(u_math)
u_abs = utf8("abs")
u_absd = utf8("(I)I")
n_abs = nat(u_abs, u_absd)
r_abs = mref(c_math, n_abs)
c_mh = mh(6, r_abs)  # REF_invokeStatic
u_sys = utf8("java/lang/System")
c_sys = cls(u_sys)
u_out = utf8("out")
u_ps = utf8("Ljava/io/PrintStream;")
n_out = nat(u_out, u_ps)
f_out = fref(c_sys, n_out)
u_pstream = utf8("java/io/PrintStream")
c_ps = cls(u_pstream)
u_println = utf8("println")
u_objd = utf8("(Ljava/lang/Object;)V")
n_println = nat(u_println, u_objd)
m_println = mref(c_ps, n_println)

# code: getstatic out; ldc MT; invokevirtual println; getstatic out; ldc MH; invokevirtual println; return
code = b""
code += b"\xb2" + u2(f_out)
code += b"\x12" + u1(c_mt)
code += b"\xb6" + u2(m_println)
code += b"\xb2" + u2(f_out)
code += b"\x12" + u1(c_mh)
code += b"\xb6" + u2(m_println)
code += b"\xb1"

# assemble CP
body = u2(len(cp))
for i in range(1, len(cp)):
    e = cp[i]
    if e[0]=="utf8":
        body += u1(1)+u2(len(e[1]))+e[1]
    elif e[0]=="class":
        body += u1(7)+u2(e[1])
    elif e[0]=="nat":
        body += u1(12)+u2(e[1])+u2(e[2])
    elif e[0]=="mref":
        body += u1(10)+u2(e[1])+u2(e[2])
    elif e[0]=="fref":
        body += u1(9)+u2(e[1])+u2(e[2])
    elif e[0]=="mt":
        body += u1(16)+u2(e[1])
    elif e[0]=="mh":
        body += u1(15)+u1(e[1])+u2(e[2])

cf = b"\xca\xfe\xba\xbe" + u2(0) + u2(52)  # major 52
cf += body
cf += u2(0x0021)  # public super
cf += u2(c_this)+u2(c_obj)
cf += u2(0)  # interfaces
cf += u2(0)  # fields
# methods: main
code_attr = u2(u_code)+u4(12+len(code))+u2(2)+u2(1)+u4(len(code))+code+u2(0)+u2(0)
meth = u2(0x0009)+u2(u_main)+u2(u_desc)+u2(1)+code_attr
cf += u2(1)+meth
cf += u2(0)  # attrs
path = pathlib.Path(r"D:\csgvm\build\tmp_l3\LdcConsts.class")
path.write_bytes(cf)
print("wrote", path, "len", len(cf))

