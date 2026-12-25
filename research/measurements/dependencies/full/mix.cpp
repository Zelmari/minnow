// One minimal shell-like process: Lua, keyboard map, Wayland and D-Bus libraries, two bar buffers, 51 elements, 10 buttons, 6 labels.
// PANGO+CAIRO+YOGA = library build;  OWN = our painter and layout on HarfBuzz+FreeType.
#include <numbers>
#include "../draw/own.hpp"
#include "../mem/common.hpp"
#include <lua.hpp>
#include <xkbcommon/xkbcommon.h>
#include <wayland-client-core.h>
#include <systemd/sd-bus.h>
#include <sys/mman.h>
#include <map>
#ifdef OWN
#include <yoga/Yoga.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#include <fontconfig/fontconfig.h>
struct G{std::vector<uint8_t>m;int w,h,l,t;};
#else
#include <pango/pangocairo.h>
#include <yoga/Yoga.h>
#endif
static uint32_t*buf(){int fd=memfd_create("b",0);size_t n=1920*34*4;if(ftruncate(fd,n))abort();return(uint32_t*)mmap(nullptr,n,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);}
int main(int argc,char**argv){(void)argc;auto*L=luaL_newstate();luaL_openlibs(L);if(luaL_dostring(L,"t={} for i=1,60 do t[i]={type='button',text='item '..i,padding=4,onclick=function() return i end,style={color='#fff',radius=8}} end"))return 1;
 auto*xc=xkb_context_new(XKB_CONTEXT_NO_FLAGS);xkb_rule_names rn{};auto*km=xkb_keymap_new_from_names(xc,&rn,XKB_KEYMAP_COMPILE_NO_FLAGS);(void)km;
 volatile void*keep[]={(void*)wl_display_connect_to_fd,(void*)sd_bus_new};(void)keep;
 uint32_t*b[2]={buf(),buf()};const char*lab[6]={"1  2  3  4  5","main.cpp - editor","Thu 24 Dec  10:31","Volume 40%","Wi-Fi","82%"};int n=0;
#ifdef OWN
 std::string file;if(argc>1)file=argv[1];else{auto*p=FcNameParse((const FcChar8*)"Noto Sans");FcConfigSubstitute(nullptr,p,FcMatchPattern);FcDefaultSubstitute(p);FcResult r;auto*m=FcFontMatch(nullptr,p,&r);FcChar8*f;FcPatternGetString(m,FC_FILE,0,&f);file=(char*)f;FcPatternDestroy(p);FcPatternDestroy(m);FcFini();malloc_trim(0);}
 FT_Library ft;FT_Init_FreeType(&ft);FT_Face face;if(FT_New_Face(ft,file.c_str(),0,&face))return 2;FT_Set_Char_Size(face,0,11*64,96,96);auto*hf=hb_ft_font_create_referenced(face);auto*hb=hb_buffer_create();std::map<unsigned,G>cache;
 auto*root=YGNodeNew();YGNodeStyleSetFlexDirection(root,YGFlexDirectionRow);YGNodeStyleSetGap(root,YGGutterAll,8);std::vector<YGNodeRef>leaf;for(int i=0;i<25;i++){auto*x=YGNodeNew();YGNodeStyleSetPadding(x,YGEdgeAll,4);YGNodeInsertChild(root,x,i);auto*l=YGNodeNew();YGNodeStyleSetWidth(l,40);YGNodeStyleSetHeight(l,14);YGNodeInsertChild(x,l,0);leaf.push_back(l);}
 auto frame=[&]{YGNodeStyleSetWidth(leaf[n%25],40+n%3);YGNodeCalculateLayout(root,1920,34,YGDirectionLTR);Surf s{b[n++&1],1920,34};rect(s,0,0,1920,34,0xff181820);for(int i=0;i<10;i++){rrect(s,10+i*180,4,120,26,8,premul(.3,.5,.8,.8));border(s,10+i*180,4,120,26,8,1,0x80808080);}
  for(int i=0;i<6;i++){hb_buffer_clear_contents(hb);hb_buffer_add_utf8(hb,lab[i],-1,0,-1);hb_buffer_guess_segment_properties(hb);hb_shape(hf,hb,nullptr,0);unsigned k;auto*gi=hb_buffer_get_glyph_infos(hb,&k);auto*gp=hb_buffer_get_glyph_positions(hb,&k);int x=16+i*300;x<<=6;for(unsigned j=0;j<k;j++){auto it=cache.find(gi[j].codepoint);if(it==cache.end()){FT_Load_Glyph(face,gi[j].codepoint,FT_LOAD_RENDER|FT_LOAD_TARGET_LIGHT);auto*g=face->glyph;G q{{},(int)g->bitmap.width,(int)g->bitmap.rows,g->bitmap_left,g->bitmap_top};for(int y=0;y<q.h;y++)q.m.insert(q.m.end(),g->bitmap.buffer+y*g->bitmap.pitch,g->bitmap.buffer+y*g->bitmap.pitch+q.w);it=cache.emplace(gi[j].codepoint,std::move(q)).first;}auto&q=it->second;for(int y=0;y<q.h;y++)row_mask(s.px+(22-q.t+y)*1920+(x>>6)+q.l,q.m.data()+y*q.w,q.w,0xffffffff);x+=gp[j].x_advance;}}};
#else
 cairo_surface_t*cs[2];cairo_t*c[2];PangoLayout*pl[2][6];auto*fd=pango_font_description_from_string("Noto Sans 11");for(int q=0;q<2;q++){cs[q]=cairo_image_surface_create_for_data((unsigned char*)b[q],CAIRO_FORMAT_ARGB32,1920,34,7680);c[q]=cairo_create(cs[q]);for(int i=0;i<6;i++){pl[q][i]=q?pl[0][i]:pango_cairo_create_layout(c[q]);pango_layout_set_font_description(pl[q][i],fd);pango_layout_set_text(pl[q][i],lab[i],-1);}}
 auto*root=YGNodeNew();YGNodeStyleSetFlexDirection(root,YGFlexDirectionRow);YGNodeStyleSetGap(root,YGGutterAll,8);std::vector<YGNodeRef>leaf;for(int i=0;i<25;i++){auto*x=YGNodeNew();YGNodeStyleSetPadding(x,YGEdgeAll,4);YGNodeInsertChild(root,x,i);auto*l=YGNodeNew();YGNodeStyleSetWidth(l,40);YGNodeStyleSetHeight(l,14);YGNodeInsertChild(x,l,0);leaf.push_back(l);}
 auto frame=[&]{YGNodeStyleSetWidth(leaf[n%25],40+n%3);YGNodeCalculateLayout(root,1920,34,YGDirectionLTR);int q=n++&1;auto*k=c[q];cairo_set_source_rgb(k,.1,.1,.12);cairo_paint(k);const double p=std::numbers::pi;for(int i=0;i<10;i++){double x=10+i*180,y=4,w=120,h=26,r=8;auto P=[&]{cairo_new_sub_path(k);cairo_arc(k,x+w-r,y+r,r,-p/2,0);cairo_arc(k,x+w-r,y+h-r,r,0,p/2);cairo_arc(k,x+r,y+h-r,r,p/2,p);cairo_arc(k,x+r,y+r,r,p,1.5*p);cairo_close_path(k);};P();cairo_set_source_rgba(k,.3,.5,.8,.8);cairo_fill(k);P();cairo_set_line_width(k,1);cairo_set_source_rgba(k,1,1,1,.5);cairo_stroke(k);}cairo_set_source_rgb(k,1,1,1);for(int i=0;i<6;i++){pango_layout_set_text(pl[q][i],lab[i],-1);cairo_move_to(k,16+i*300,7);pango_cairo_show_layout(k,pl[q][i]);}cairo_surface_flush(cs[q]);};
#endif
 frame();double first=proc_ms();frame();std::vector<double>t;for(int i=0;i<2000;i++){double a=now();frame();t.push_back(now()-a);}std::sort(t.begin(),t.end());malloc_trim(0);mem("whole process, after 2000 redraws");printf("   first frame after %.1f ms of CPU; each full redraw %.0f us\n",first,t[1000]*1e3);}
