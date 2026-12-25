local src=io.open("gpu.lua"):read("*a")
-- keep the display/context reachable for teardown
src=src.."\nreturn E,d,c"
local E,d,c=load(src,"gpu")()
local m=dofile("mem.lua") local ffi=require"ffi"
ffi.cdef[[unsigned eglDestroyContext(void*,void*);unsigned eglTerminate(void*);unsigned eglReleaseThread(void);void* dlopen(const char*,int);int dlclose(void*);int malloc_trim(size_t);]]
E.eglMakeCurrent(d,nil,nil,nil) E.eglDestroyContext(d,c) E.eglTerminate(d) E.eglReleaseThread() ffi.C.malloc_trim(0) m.mem("after destroying context + terminate + trim") print("  threads "..m.threads())
for _,n in ipairs{"libEGL.so.1","libGLESv2.so.2"} do local h=ffi.C.dlopen(n,1) ffi.C.dlclose(h) ffi.C.dlclose(h) end
ffi.C.malloc_trim(0) m.mem("after also closing the libraries") print("  still mapped: "..m.maps("libgallium").."  "..m.maps("libLLVM"))
os.exit(true,false)
