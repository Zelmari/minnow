local m=dofile("mem.lua") local ffi=require"ffi"
m.mem("luajit process, before loading EGL")
ffi.cdef[[void* eglGetPlatformDisplay(unsigned,void*,void*);unsigned eglInitialize(void*,int*,int*);unsigned eglBindAPI(unsigned);unsigned eglChooseConfig(void*,const int*,void**,int,int*);void* eglCreateContext(void*,void*,void*,const int*);unsigned eglMakeCurrent(void*,void*,void*,void*);
const char* glGetString(unsigned);void glGenTextures(int,unsigned*);void glBindTexture(unsigned,unsigned);void glTexImage2D(unsigned,int,int,int,int,int,unsigned,unsigned,void*);void glGenFramebuffers(int,unsigned*);void glBindFramebuffer(unsigned,unsigned);void glFramebufferTexture2D(unsigned,unsigned,unsigned,unsigned,int);unsigned glCheckFramebufferStatus(unsigned);unsigned glCreateShader(unsigned);void glShaderSource(unsigned,int,const char**,void*);void glCompileShader(unsigned);unsigned glCreateProgram(void);void glAttachShader(unsigned,unsigned);void glLinkProgram(unsigned);void glUseProgram(unsigned);int glGetAttribLocation(unsigned,const char*);void glVertexAttribPointer(unsigned,int,unsigned,unsigned char,int,void*);void glEnableVertexAttribArray(unsigned);void glViewport(int,int,int,int);void glDrawArrays(unsigned,int,int);void glFinish(void);unsigned glGetError(void);
typedef struct{long s,n;} ts;int clock_gettime(int,ts*);]]
local function now() local t=ffi.new"ts" ffi.C.clock_gettime(1,t) return tonumber(t.s)*1e3+tonumber(t.n)/1e6 end
local t0=now()
local E=ffi.load("libEGL.so.1") local G=ffi.load("libGLESv2.so.2")
local d=E.eglGetPlatformDisplay(0x31DD,nil,nil) assert(E.eglInitialize(d,nil,nil)==1) m.mem("eglInitialize (surfaceless)") local t1=now()
E.eglBindAPI(0x30A0)
local cfg=ffi.new("void*[1]") local n=ffi.new("int[1]") E.eglChooseConfig(d,ffi.new("int[5]",{0x3033,0,0x3040,4,0x3038}),cfg,1,n)
local c=E.eglCreateContext(d,n[0]>0 and cfg[0] or nil,nil,ffi.new("int[3]",{0x3098,2,0x3038})) assert(c~=nil) assert(E.eglMakeCurrent(d,nil,nil,c)==1)
m.mem("GLES2 context current") local t2=now()
print("  renderer: "..ffi.string(G.glGetString(0x1F01)).." | "..ffi.string(G.glGetString(0x1F02)))
local id=ffi.new("unsigned[1]") G.glGenTextures(1,id) G.glBindTexture(0x0DE1,id[0]) G.glTexImage2D(0x0DE1,0,0x1908,1920,34,0,0x1908,0x1401,nil)
local fb=ffi.new("unsigned[1]") G.glGenFramebuffers(1,fb) G.glBindFramebuffer(0x8D40,fb[0]) G.glFramebufferTexture2D(0x8D40,0x8CE0,0x0DE1,id[0],0)
assert(G.glCheckFramebufferStatus(0x8D40)==0x8CD5)
local function sh(k,s) local x=G.glCreateShader(k) G.glShaderSource(x,1,ffi.new("const char*[1]",{s}),nil) G.glCompileShader(x) return x end
local P=G.glCreateProgram() G.glAttachShader(P,sh(0x8B31,"attribute vec2 p;varying vec2 v;void main(){v=p;gl_Position=vec4(p,0,1);}")) G.glAttachShader(P,sh(0x8B30,"precision highp float;varying vec2 v;void main(){float d=length(max(abs(v)-0.5,0.0))-0.1;gl_FragColor=vec4(1.0-smoothstep(0.0,0.02,d));}")) G.glLinkProgram(P) G.glUseProgram(P)
local q=ffi.new("float[8]",{-1,-1,1,-1,-1,1,1,1}) local a=G.glGetAttribLocation(P,"p") G.glVertexAttribPointer(a,2,0x1406,0,0,q) G.glEnableVertexAttribArray(a) G.glViewport(0,0,1920,34)
for i=1,10 do G.glDrawArrays(5,0,4) end G.glFinish() m.mem("one shader + 10 draws, 1920x34 target") local t3=now()
print(string.format("  init %.1f ms, context %.1f ms, first draw %.1f ms, glerr %d, threads %d",t1-t0,t2-t1,t3-t2,G.glGetError(),m.threads()))
print("  LLVM: "..m.maps("libLLVM").."  gallium: "..m.maps("libgallium"))
