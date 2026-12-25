#include <numbers>
#include "own.hpp"
#include "../mem/common.hpp"
#include <functional>
#include <map>
#include <pango/pangocairo.h>
#include <plutovg.h>
#include <blend2d/blend2d.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
static double med(std::function<void()>f){std::vector<double>t;double end=now()+120;f();while(t.size()<15||(now()<end&&t.size()<3000)){double a=now();f();t.push_back(now()-a);}std::sort(t.begin(),t.end());return t[t.size()/2]*1000;}
constexpr int W=1920,H=1080;
static void rr(cairo_t*c,double x,double y,double w,double h,double r){const double p=std::numbers::pi;cairo_new_sub_path(c);cairo_arc(c,x+w-r,y+r,r,-p/2,0);cairo_arc(c,x+w-r,y+h-r,r,0,p/2);cairo_arc(c,x+r,y+h-r,r,p/2,p);cairo_arc(c,x+r,y+r,r,p,1.5*p);cairo_close_path(c);}
struct Glyph{std::vector<uint8_t>m;int w,h,l,t;};
int main(){
 std::vector<uint32_t>A(W*H),B(W*H),C(W*H),D(W*H);Surf o{A.data(),W,H};
 auto*cs=cairo_image_surface_create_for_data((unsigned char*)B.data(),CAIRO_FORMAT_ARGB32,W,H,W*4);auto*c=cairo_create(cs);
 auto*ps=plutovg_surface_create_for_data((unsigned char*)C.data(),W,H,W*4);auto*p=plutovg_canvas_create(ps);
 BLImage bi;bi.create_from_data(W,H,BL_FORMAT_PRGB32,D.data(),W*4);BLContext b(bi);
 auto show=[&](const char*n,double own,double ca,double pl,double bl){auto f=[](double v){char s[32];v<0?snprintf(s,32,"       -"):snprintf(s,32,"%8.1f",v);return std::string(s);};printf("%-40s %s %s %s %s\n",n,f(own).c_str(),f(ca).c_str(),f(pl).c_str(),f(bl).c_str());};
 printf("%-40s %8s %8s %8s %8s   (microseconds, median)\n","","own","cairo","plutovg","blend2d");
 auto src=[&](double r,double g,double bb,double a){cairo_set_source_rgba(c,r,g,bb,a);plutovg_canvas_set_rgba(p,r,g,bb,a);b.set_fill_style(BLRgba(r,g,bb,a));b.set_stroke_style(BLRgba(r,g,bb,a));return premul(r,g,bb,a);};
 uint32_t k=src(.1,.1,.12,1);
 show("clear a bar 1920x34, opaque",med([&]{rect(o,0,0,1920,34,k);}),med([&]{cairo_rectangle(c,0,0,1920,34);cairo_fill(c);}),med([&]{plutovg_canvas_rect(p,0,0,1920,34);plutovg_canvas_fill(p);}),med([&]{b.fill_rect(0,0,1920,34);b.flush(BL_CONTEXT_FLUSH_SYNC);}));
 k=src(.3,.5,.8,.8);
 auto RR=[&](const char*n,double x,double y,double w,double h,double r){show(n,med([&]{rrect(o,x,y,w,h,r,k);}),med([&]{rr(c,x,y,w,h,r);cairo_fill(c);}),med([&]{plutovg_canvas_round_rect(p,x,y,w,h,r,r);plutovg_canvas_fill(p);}),med([&]{b.fill_round_rect(x,y,w,h,r);b.flush(BL_CONTEXT_FLUSH_SYNC);}));};
 RR("button 120x26, rounded, see-through",10,4,120,26,8);RR("panel 400x600, rounded, see-through",100,100,400,600,16);
 show("border 1px on 120x26",med([&]{border(o,10,4,120,26,8,1,k);}),med([&]{rr(c,10.5,4.5,119,25,7.5);cairo_set_line_width(c,1);cairo_stroke(c);}),med([&]{plutovg_canvas_round_rect(p,10.5,4.5,119,25,7.5,7.5);plutovg_canvas_set_line_width(p,1);plutovg_canvas_stroke(p);}),med([&]{b.set_stroke_width(1);b.stroke_round_rect(10.5,4.5,119,25,7.5);b.flush(BL_CONTEXT_FLUSH_SYNC);}));
 {auto*g=cairo_pattern_create_linear(0,100,0,700);cairo_pattern_add_color_stop_rgba(g,0,.2,.2,.3,.9);cairo_pattern_add_color_stop_rgba(g,1,.05,.05,.1,.9);
  BLGradient bg(BLLinearGradientValues(0,100,0,700));bg.add_stop(0.0,BLRgba32(51,51,77,230));bg.add_stop(1.0,BLRgba32(13,13,26,230));
  double ca=med([&]{cairo_set_source(c,g);rr(c,100,100,400,600,16);cairo_fill(c);}),bl=med([&]{b.set_fill_style(bg);b.fill_round_rect(100,100,400,600,16);b.flush(BL_CONTEXT_FLUSH_SYNC);});
  show("panel 400x600, vertical gradient",med([&]{rrect_c(o,100,100,400,600,16,[](int j){float t=(j-100)/600.f;return premul(.2f-.15f*t,.2f-.15f*t,.3f-.2f*t,.9f);});}),ca,-1,bl);}
 // text: same string, 6 lines, cached glyphs/layouts
 {const char*txt="Workspace 1  12:34  Volume 40%";PangoLayout*L=pango_cairo_create_layout(c);auto*fd=pango_font_description_from_string("Noto Sans 11");pango_layout_set_font_description(L,fd);pango_layout_set_text(L,txt,-1);cairo_set_source_rgb(c,1,1,1);
  double ca=med([&]{for(int i=0;i<6;i++){cairo_move_to(c,10+i*300,6);pango_cairo_show_layout(c,L);}});
  FT_Library ft;FT_Init_FreeType(&ft);FT_Face face;FT_New_Face(ft,"/usr/share/fonts/noto/NotoSans-Regular.ttf",0,&face);FT_Set_Char_Size(face,0,11*64,96,96);auto*hf=hb_ft_font_create_referenced(face);std::map<unsigned,Glyph>cache;
  struct Pos{Glyph*g;int x;};std::vector<Pos>run;hb_buffer_t*hb=hb_buffer_create();
  auto shape=[&](const char*t){hb_buffer_clear_contents(hb);hb_buffer_add_utf8(hb,t,-1,0,-1);hb_buffer_guess_segment_properties(hb);hb_shape(hf,hb,nullptr,0);unsigned n;auto*gi=hb_buffer_get_glyph_infos(hb,&n);auto*gp=hb_buffer_get_glyph_positions(hb,&n);run.clear();int x=0;for(unsigned i=0;i<n;i++){auto it=cache.find(gi[i].codepoint);if(it==cache.end()){FT_Load_Glyph(face,gi[i].codepoint,FT_LOAD_RENDER|FT_LOAD_TARGET_LIGHT);auto*s=face->glyph;Glyph g{{},(int)s->bitmap.width,(int)s->bitmap.rows,s->bitmap_left,s->bitmap_top};for(int y=0;y<g.h;y++)g.m.insert(g.m.end(),s->bitmap.buffer+y*s->bitmap.pitch,s->bitmap.buffer+y*s->bitmap.pitch+g.w);it=cache.emplace(gi[i].codepoint,std::move(g)).first;}run.push_back({&it->second,x>>6});x+=gp[i].x_advance;}};
  shape(txt);double ow=med([&]{for(int i=0;i<6;i++)for(auto&q:run)for(int y=0;y<q.g->h;y++)row_mask(A.data()+(24-q.g->t+y)*W+10+i*300+q.x+q.g->l,q.g->m.data()+y*q.g->w,q.g->w,0xffffffff);});
  show("draw 6 short labels, already laid out",ow,ca,-1,-1);
  char tb[64];int n=0;double ps_=med([&]{snprintf(tb,64,"12:34:%02d  Volume %d%%",n%60,n%100);n++;pango_layout_set_text(L,tb,-1);int w,h;pango_layout_get_pixel_size(L,&w,&h);});n=0;
  double hs=med([&]{snprintf(tb,64,"12:34:%02d  Volume %d%%",n%60,n%100);n++;shape(tb);});show("lay out one changed label (Pango vs HarfBuzz)",hs,ps_,-1,-1);}
 {std::vector<uint32_t>img(48*48);for(int i=0;i<48*48;i++)img[i]=premul((i%48)/48.f,.5f,.3f,(i/48)/48.f);auto*is=cairo_image_surface_create_for_data((unsigned char*)img.data(),CAIRO_FORMAT_ARGB32,48,48,192);BLImage im;im.create_from_data(48,48,BL_FORMAT_PRGB32,img.data(),192);
  show("icon 48x48, same size",med([&]{for(int y=0;y<48;y++)row_src(A.data()+(100+y)*W+100,img.data()+y*48,48);}),med([&]{cairo_set_source_surface(c,is,100,100);cairo_paint(c);}),-1,med([&]{b.blit_image(BLPoint(100,100),im);b.flush(BL_CONTEXT_FLUSH_SYNC);}));}
 {uint32_t sc=premul(0,0,0,.5);auto bl=[&](std::vector<uint8_t>&m,int w,int h,int r){std::vector<uint8_t>t(m.size());for(int pass=0;pass<3;pass++){for(int y=0;y<h;y++){int s=0;for(int x=-r;x<w;x++){if(x+r<w)s+=m[y*w+x+r];if(x-r-1>=0)s-=m[y*w+x-r-1];if(x>=0)t[y*w+x]=s/(2*r+1);}}for(int x=0;x<w;x++){int s=0;for(int y=-r;y<h;y++){if(y+r<h)s+=t[(y+r)*w+x];if(y-r-1>=0)s-=t[(y-r-1)*w+x];if(y>=0)m[y*w+x]=s/(2*r+1);}}}};
  auto*ms=cairo_image_surface_create(CAIRO_FORMAT_A8,472,672);int st=cairo_image_surface_get_stride(ms);
  double ca=med([&]{cairo_surface_flush(ms);auto*d=cairo_image_surface_get_data(ms);memset(d,0,st*672);auto*mc=cairo_create(ms);rr(mc,36,36,400,600,16);cairo_fill(mc);cairo_destroy(mc);cairo_surface_flush(ms);std::vector<uint8_t>v(d,d+st*672);bl(v,st,672,12);memcpy(d,v.data(),v.size());cairo_surface_mark_dirty(ms);cairo_set_source_rgba(c,0,0,0,.5);cairo_mask_surface(c,ms,64,64);});
  show("shadow for a 400x600 panel, blur 12",med([&]{shadow(o,100,100,400,600,16,12,sc);}),ca,-1,-1);}
 // edge quality: rounded box drawn by own vs cairo
 {std::fill(A.begin(),A.end(),0);std::fill(B.begin(),B.end(),0);cairo_surface_mark_dirty(cs);cairo_set_source_rgba(c,1,1,1,1);cairo_set_antialias(c,CAIRO_ANTIALIAS_BEST);rr(c,20,20,300,80,14);cairo_fill(c);cairo_surface_flush(cs);rrect(o,20,20,300,80,14,0xffffffff);int mx=0,cnt=0;for(int i=0;i<W*H;i++){int d=std::abs(int(A[i]>>24)-int(B[i]>>24));mx=std::max(mx,d);cnt+=d>8;}printf("\nrounded corner vs Cairo's best quality: largest difference %d of 255, pixels differing by more than 8: %d\n",mx,cnt);}
}
