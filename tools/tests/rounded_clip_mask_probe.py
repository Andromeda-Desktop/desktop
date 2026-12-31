"""Opt-in software GLES proof of a deep rounded-clip coverage-mask approach.

Uses the current clip coverage function and an all-clips test-only shader as the
oracle. No production GPU state is changed. The probe deliberately forces
llvmpipe; it is not a native driver or whole-renderer acceptance test.
"""
import argparse
import ctypes as C
import math
import os
from pathlib import Path
import random
import re
import tomllib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[2])
args = parser.parse_args()
repo = args.repo
os.environ['EGL_PLATFORM']='surfaceless'
os.environ['LIBGL_ALWAYS_SOFTWARE']='1'
E=C.CDLL('libEGL.so.1'); G=C.CDLL('libGLESv2.so.2')
P=C.c_void_p; I=C.c_int; U=C.c_uint; F=C.c_float
def bind(lib,name,ret,args):
    f=getattr(lib,name);f.restype=ret;f.argtypes=args;return f
def eg(n,r,a):return bind(E,n,r,a)
def gl(n,r,a):return bind(G,n,r,a)
ints=lambda *x:(I*len(x))(*x)
d=eg('eglGetDisplay',P,[P])(None)
a,b=I(),I()
assert eg('eglInitialize',U,[P,C.POINTER(I),C.POINTER(I)])(d,C.byref(a),C.byref(b))
assert eg('eglBindAPI',U,[U])(0x30A0)
cfg=P();n=I()
assert eg('eglChooseConfig',U,[P,C.POINTER(I),C.POINTER(P),I,C.POINTER(I)])(d,ints(0x3033,1,0x3040,4,0x3024,8,0x3023,8,0x3022,8,0x3021,8,0x3038),C.byref(cfg),1,C.byref(n)) and n.value
s=eg('eglCreatePbufferSurface',P,[P,P,C.POINTER(I)])(d,cfg,ints(0x3057,64,0x3056,64,0x3038))
c=eg('eglCreateContext',P,[P,P,P,C.POINTER(I)])(d,cfg,None,ints(0x3098,2,0x3038))
assert s and c and eg('eglMakeCurrent',U,[P,P,P,P])(d,s,s,c)
print('renderer:',gl('glGetString',C.c_char_p,[U])(0x1F01).decode())
print('version:',gl('glGetString',C.c_char_p,[U])(0x1F02).decode())
def compile_shader(ty,src):
    sh=gl('glCreateShader',U,[U])(ty); t=C.c_char_p(src.encode())
    gl('glShaderSource',None,[U,I,C.POINTER(C.c_char_p),C.POINTER(I)])(sh,1,C.byref(t),None)
    gl('glCompileShader',None,[U])(sh);status=I()
    gl('glGetShaderiv',None,[U,U,C.POINTER(I)])(sh,0x8B81,C.byref(status))
    log=C.create_string_buffer(16384);gl('glGetShaderInfoLog',None,[U,I,C.POINTER(I),P])(sh,len(log),None,log)
    assert status.value,log.value
    return sh
vs=compile_shader(0x8B31,'attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}')
def make_program(src):
    fs=compile_shader(0x8B30,src)
    prog=gl('glCreateProgram',U,[])()
    for sh in vs,fs: gl('glAttachShader',None,[U,U])(prog,sh)
    gl('glBindAttribLocation',None,[U,U,C.c_char_p])(prog,0,b'p')
    gl('glLinkProgram',None,[U])(prog);status=I()
    gl('glGetProgramiv',None,[U,U,C.POINTER(I)])(prog,0x8B82,C.byref(status))
    log=C.create_string_buffer(16384);gl('glGetProgramInfoLog',None,[U,I,C.POINTER(I),P])(prog,len(log),None,log)
    assert status.value,log.value
    return prog
# Match the current shared shader and design token; do not copy the SDF into a second implementation.
shader = (repo / "andromeda-ui/src/render/core/shader_program.cpp").read_text()
smooth = (repo / "andromeda-ui/src/render/programs/smooth_corner_glsl.h").read_text()
smoothing = tomllib.loads((repo / "protocol/design-tokens.toml").read_text())["radius"]["smoothing"]
clip_glsl = re.search(r'constexpr std::string_view kClipGlsl = R"\(([\s\S]*?)\)";', shader).group(1)
smooth_glsl = re.search(r'inline constexpr std::string_view kGlsl = R"\(([\s\S]*?)\)";', smooth).group(1)
prefix = (
    "#extension GL_OES_standard_derivatives : enable\n"
    "precision highp float;\nuniform vec4 u_color;\n"
    "void unclipped_main(){gl_FragColor=u_color;}\n"
    f"#define CORNER_SMOOTHING {smoothing:.4f}\n"
    "#define smooth_rounded_box clip_rounded_box\n" + smooth_glsl
)
source = prefix + "\n#define CLIP_MASK_SUPPORTED 0\n" + clip_glsl
base = source[:source.index("void main() {")]
assert "u_clip_axes[3]" in base, "Update this diagnostic for the new shader clip layout."
# A coverage product in [0,1] stays float32 across passes, not an alpha8 approximation.
# Encode exponent/mantissa in four exact bytes. A subnormal product is below any
# visible RGBA8 result; the prototype uses zero for it. Requires float32-like highp.
packer='''
uniform highp sampler2D u_previous;
uniform int u_has_previous;
precision highp float;
vec4 encodeCoverage(float v) {
    if (v < 1.17549435e-38) return vec4(0.0);
    float e = floor(log2(v));
    float m = v * exp2(-e);
    if (m < 1.0) { m *= 2.0; e -= 1.0; }
    else if (m >= 2.0) { m *= 0.5; e += 1.0; }
    float mant = floor((m - 1.0)*8388608.0);
    float hi = floor(mant / 65536.0);
    float mid = floor((mant - hi*65536.0) / 256.0);
    float lo = mant - hi*65536.0 - mid*256.0;
    return vec4(e+127.0, hi, mid, lo)/255.0;
}
float decodeCoverage(vec4 rgba) {
    vec4 b = floor(rgba*255.0+0.5);
    if (b.r == 0.0) return 0.0;
    float mant = dot(b.gba,vec3(65536.0,256.0,1.0));
    return (1.0 + mant / 8388608.0) * exp2(b.r-127.0);
}
'''
maxcount=40
def body(n):
    return '\n'.join('    if (u_clip_count > %d) coverage *= clip_coverage(u_clip_axes[%d], u_clip_boxes[%d], u_clip_radii[%d]);'%(i,i,i,i) for i in range(n))
oracle_src=base.replace('[3]','[%d]'%maxcount)+'\nvoid main(){float coverage=1.0;\n'+body(maxcount)+'\nunclipped_main();gl_FragColor*=coverage;\n}'
mask_src=base+packer+'\nvoid main(){float coverage=1.0; if(u_has_previous!=0) coverage=decodeCoverage(texture2D(u_previous, gl_FragCoord.xy/64.0));\n'+body(3)+'\ngl_FragColor=encodeCoverage(coverage);\n}'
paint_src=base+packer+'\nvoid main(){unclipped_main();gl_FragColor*=decodeCoverage(texture2D(u_previous,gl_FragCoord.xy/64.0));}'
legacy=make_program(source)  # Force the legacy three-uniform oracle, independent of the candidate overflow branch.
oracle=make_program(oracle_src)
mask=make_program(mask_src)
paint=make_program(paint_src)
print('compiled GLES100 clip oracle and mask programs')
vertices=(F*6)(-1,-1,3,-1,-1,3)
gl('glVertexAttribPointer',None,[U,I,U,C.c_ubyte,I,P])(0,2,0x1406,0,0,C.cast(vertices,P))
gl('glEnableVertexAttribArray',None,[U])(0)
gl('glViewport',None,[I,I,I,I])(0,0,64,64)
tex=(U*2)();fb=(U*2)()
gl('glGenTextures',None,[I,C.POINTER(U)])(2,tex)
gl('glGenFramebuffers',None,[I,C.POINTER(U)])(2,fb)
for t,f in zip(tex,fb):
    gl('glBindTexture',None,[U,U])(0xDE1,t)
    for p,v in [(0x2801,0x2600),(0x2800,0x2600),(0x2802,0x812F),(0x2803,0x812F)]:
        gl('glTexParameteri',None,[U,U,I])(0xDE1,p,v)
    gl('glTexImage2D',None,[U,I,I,I,I,I,U,U,P])(0xDE1,0,0x1908,64,64,0,0x1908,0x1401,None)
    gl('glBindFramebuffer',None,[U,U])(0x8D40,f)
    gl('glFramebufferTexture2D',None,[U,U,U,U,I])(0x8D40,0x8CE0,0xDE1,t,0)
    assert gl('glCheckFramebufferStatus',U,[U])(0x8D40)==0x8CD5
gl('glBindFramebuffer',None,[U,U])(0x8D40,0)
def uniform(prog,n,v):
    loc=gl('glGetUniformLocation',I,[U,C.c_char_p])(prog,n.encode())
    if isinstance(v,int): gl('glUniform1i',None,[I,I])(loc,v)
    elif isinstance(v,tuple): gl('glUniform4f',None,[I,F,F,F,F])(loc,*v)
    else: gl('glUniform4fv',None,[I,I,C.POINTER(F)])(loc,len(v)//4,(F*len(v))(*v))
def clips_uniforms(prog,clips):
    uniform(prog,'u_clip_count',len(clips))
    for i,n in enumerate(('u_clip_axes','u_clip_boxes','u_clip_radii')):
        if clips: uniform(prog,n,[x for q in clips for x in q[i]])
def draw_mask(clips):
    # Each mask pass covers the same derivative quad grid as the target.
    gl('glVertexAttribPointer',None,[U,I,U,C.c_ubyte,I,P])(0,2,0x1406,0,0,C.cast(vertices,P))
    for j in range(0,len(clips),3):
        i=(j//3)%2
        gl('glBindFramebuffer',None,[U,U])(0x8D40,fb[i])
        gl('glDisable',None,[U])(0x0C11)
        gl('glDisable',None,[U])(0x0BE2)
        gl('glDisable',None,[U])(0x0BD0) # dither
        gl('glUseProgram',None,[U])(mask)
        clips_uniforms(mask,clips[j:j+3])
        gl('glBindTexture',None,[U,U])(0xDE1,tex[1-i])
        uniform(mask,'u_previous',0);uniform(mask,'u_has_previous',int(j>0))
        gl('glDrawArrays',None,[U,I,I])(4,0,3)
    gl('glBindFramebuffer',None,[U,U])(0x8D40,0)
    return tex[i]
def render(prog,clips,scissors,colors,masked=False,background=(.10,.20,.30,.50),vary_geometry=True):
    if masked:
        t=draw_mask(clips)
        gl('glBindTexture',None,[U,U])(0xDE1,t)
    gl('glUseProgram',None,[U])(prog)
    if masked:uniform(prog,'u_previous',0)
    else: clips_uniforms(prog,clips)
    gl('glDisable',None,[U])(0x0C11)
    gl('glDisable',None,[U])(0x0BE2)
    gl('glDisable',None,[U])(0x0BD0)
    gl('glClearColor',None,[F,F,F,F])(*background)
    gl('glClear',None,[U])(0x4000)
    gl('glEnable',None,[U])(0x0BE2)
    gl('glBlendFunc',None,[U,U])(1,0x0303)
    shapes = [vertices, (F*6)(-1,-1,1,-1,-1,1), (F*6)(-.8,-.8,.8,-.7,.1,.9)]
    for j,(sc,color) in enumerate(zip(scissors,colors)):
        geometry = shapes[j % len(shapes)] if vary_geometry else vertices
        gl('glVertexAttribPointer',None,[U,I,U,C.c_ubyte,I,P])(0,2,0x1406,0,0,C.cast(geometry,P))
        gl('glEnable',None,[U])(0x0C11); gl('glScissor',None,[I,I,I,I])(*sc)
        uniform(prog,'u_color',color)
        gl('glDrawArrays',None,[U,I,I])(4,0,3)
    buf=(C.c_ubyte*(64*64*4))()
    gl('glReadPixels',None,[I,I,I,I,U,U,P])(0,0,64,64,0x1908,0x1401,buf)
    err=gl('glGetError',U,[])()
    assert err==0,hex(err)
    return bytes(buf)
def clip(x,y,w,h,r,angle=0,sx=1,sy=1):
    cos,sin=math.cos(angle),math.sin(angle)
    # GL bottom-left to local top-left, inverse rotation/scale around rectangle center
    ax,ay=cos/sx,-sin/sy
    bx,by=-sin/sx,-cos/sy
    cx,cy=x+w*sx/2, y+h*sy/2
    ox,oy=-(cos*cx+sin*cy)/sx+w/2, (sin*cx-cos*cy)/sy+h/2
    ox+=64*sin/sx
    oy+=64*cos/sy
    return [(ax,ay,bx,by),(ox,oy,w,h),r if isinstance(r,tuple) else (r,)*4]
outer=clip(0,0,64,64,32);same=[outer]+[clip(0,0,64,64,1)]*3
# Reproduce the existing inner-three truncation before evaluating the candidate math.
full=[(0,0,64,64)]; white=[(1.,1.,1.,1.)]
r=render(oracle,same,full,white,background=(0.,0.,0.,0.),vary_geometry=False)
control=render(oracle,same[:3],full,white,background=(0.,0.,0.,0.),vary_geometry=False)
assert control == r, "Same-bounds inner radius-1 clip must not change the outer radius-32 reference."
assert r[(58*64+5)*4+3] == 0 and r[(47*64+16)*4+3] == 255
m=render(legacy,same[-3:],full,white,background=(0.,0.,0.,0.),vary_geometry=False)
print("existing truncation:",sum(x!=y for x,y in zip(r[3::4],m[3::4])),
      "different alpha pixels,",sum(x==0 and y==255 for x,y in zip(r[3::4],m[3::4])),
      "fully leaked")
assert any(x==0 and y==255 for x,y in zip(r[3::4],m[3::4]))
sc=[(0,0,64,64),(0,48,16,16),(24,24,16,16)]
colors=[(.6,.45,.45,.75),(.1,.2,.3,.5),(.1,.4,.2,.6)]
rng=random.Random(20261231)
cases=[same, same[:3], [outer]+[clip(i,i,64-2*i,64-2*i,1) for i in range(1,4)]]
for z in range(300):
    n=rng.choice([4,5,7,8,12,20,33,40])
    a=[]
    for i in range(n):
        x=rng.uniform(-4,7);y=rng.uniform(-4,7);w=rng.uniform(42,74);h=rng.uniform(42,74)
        r=tuple(rng.uniform(.2,min(w,h)/2) for j in range(4))
        a.append(clip(x,y,w,h,r,rng.uniform(-.22,.22),rng.uniform(.85,1.2),rng.uniform(.85,1.2)))
    cases.append(a)
bad=0;maxdiff=0;nbytes=0;firstbad=None
for i,a in enumerate(cases):
    r=render(oracle,a,sc,colors)
    m=render(paint,a,sc,colors,True)
    count=sum(x!=y for x,y in zip(r,m));nbytes+=count
    maxdiff=max(maxdiff,max(abs(x-y) for x,y in zip(r,m)))
    if count:
        bad+=1
        if firstbad is None:firstbad=(i,len(a),count)
print('cases',len(cases),'different cases',bad,'different bytes',nbytes,'max channel diff',maxdiff,'firstbad',firstbad)
assert bad==0
