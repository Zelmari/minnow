local ffi=require"ffi"
ffi.cdef[[typedef struct{long s,n;} ts;int clock_gettime(int,ts*);void* cairo_image_surface_create(int,int,int);void* cairo_create(void*);void cairo_destroy(void*);void cairo_surface_flush(void*);void cairo_scale(void*,double,double);void cairo_set_operator(void*,int);void cairo_set_source_rgba(void*,double,double,double,double);void cairo_paint(void*);void cairo_fill(void*);void cairo_new_sub_path(void*);void cairo_arc(void*,double,double,double,double,double);void cairo_close_path(void*);void cairo_move_to(void*,double,double);void* pango_cairo_create_layout(void*);void* pango_font_description_from_string(const char*);void pango_layout_set_font_description(void*,void*);void pango_layout_set_text(void*,const char*,int);void pango_cairo_show_layout(void*,void*);void cairo_rectangle(void*,double,double,double,double);void cairo_clip(void*);void cairo_reset_clip(void*);]]
local C,PC,P=ffi.load("libcairo.so.2"),ffi.load("libpangocairo-1.0.so.0"),ffi.load("libpango-1.0.so.0")
local function now() local t=ffi.new"ts" ffi.C.clock_gettime(1,t) return tonumber(t.s)*1e3+tonumber(t.n)/1e6 end
local font=P.pango_font_description_from_string("sans 10") local pi=math.pi
local function rr(c,x,y,w,h,r) C.cairo_new_sub_path(c) C.cairo_arc(c,x+w-r,y+r,r,-pi/2,0) C.cairo_arc(c,x+w-r,y+h-r,r,0,pi/2) C.cairo_arc(c,x+r,y+h-r,r,pi/2,pi) C.cairo_arc(c,x+r,y+r,r,pi,1.5*pi) C.cairo_close_path(c) end
local function run(name,w,h,scale,boxes,lines,clip)
 local s=C.cairo_image_surface_create(0,w*scale,h*scale) local c=C.cairo_create(s) C.cairo_scale(c,scale,scale)
 local L={} for i=1,lines do L[i]=PC.pango_cairo_create_layout(c) P.pango_layout_set_font_description(L[i],font) P.pango_layout_set_text(L[i],"Workspace "..i.."  12:34  Volume 40%",-1) end
 local t={} for n=1,120 do local a=now()
  if clip then C.cairo_reset_clip(c) C.cairo_rectangle(c,clip[1],clip[2],clip[3],clip[4]) C.cairo_clip(c) end
  C.cairo_set_operator(c,1) C.cairo_set_source_rgba(c,.1,.1,.12,.9) C.cairo_paint(c) C.cairo_set_operator(c,2)
  for i=1,boxes do rr(c,6+((i-1)%10)*(w/10.5),4+math.floor((i-1)/10)*40,w/12,math.min(22,h-8),8) C.cairo_set_source_rgba(c,.3,.5,.8,.8) C.cairo_fill(c) end
  C.cairo_set_source_rgba(c,1,1,1,1) for i=1,lines do C.cairo_move_to(c,10+(h<60 and (i-1)*w/lines or 0),h<60 and 6 or 8+(i-1)*(h/lines)) PC.pango_cairo_show_layout(c,L[i]) end
  C.cairo_surface_flush(s) t[n]=now()-a end
 table.sort(t) print(string.format("%-46s median %6.2f ms  p95 %6.2f ms  buffer %5.1f MiB",name,t[60],t[114],w*h*scale*scale*4/1048576))
end
run("bar 1920x30, everything redrawn",1920,30,1,10,6) run("bar 1920x30, only the clock redrawn",1920,30,1,10,6,{900,0,120,30})
run("bar at 2x scale (3840x60)",1920,30,2,10,6) run("popup 400x600",400,600,1,20,20) run("popup 400x600 at 2x scale",400,600,2,20,20)
run("full screen 1920x1080",1920,1080,1,40,40) run("full screen 4K (3840x2160)",1920,1080,2,40,40)
