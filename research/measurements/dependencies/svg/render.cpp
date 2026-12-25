// render every icon in the list at 48px, write raw premultiplied pixels; print timing and memory
#include "../mem/common.hpp"
#include <vector>
#include <cstdint>
#include <algorithm>
#if defined(RSVG)
#include <librsvg/rsvg.h>
static bool draw(const char*f,uint32_t*px){GError*e=nullptr;auto*h=rsvg_handle_new_from_file(f,&e);if(!h){g_clear_error(&e);return false;}auto*s=cairo_image_surface_create_for_data((unsigned char*)px,CAIRO_FORMAT_ARGB32,48,48,192);auto*c=cairo_create(s);RsvgRectangle v{0,0,48,48};bool ok=rsvg_handle_render_document(h,c,&v,&e);g_clear_error(&e);cairo_destroy(c);cairo_surface_destroy(s);g_object_unref(h);return ok;}
#elif defined(PLUTO)
#include <plutosvg.h>
static bool draw(const char*f,uint32_t*px){auto*d=plutosvg_document_load_from_file(f,-1,-1);if(!d)return false;plutovg_color_t k{0,0,0,1};auto*s=plutosvg_document_render_to_surface(d,nullptr,48,48,&k,nullptr,nullptr);if(s){int st=plutovg_surface_get_stride(s);for(int y=0;y<48;y++)memcpy(px+y*48,plutovg_surface_get_data(s)+y*st,192);plutovg_surface_destroy(s);}plutosvg_document_destroy(d);return s;}
#else
#include <lunasvg.h>
static bool draw(const char*f,uint32_t*px){auto d=lunasvg::Document::loadFromFile(f);if(!d||d->width()<=0)return false;lunasvg::Bitmap b((uint8_t*)px,48,48,192);float s=std::min(48/d->width(),48/d->height());lunasvg::Matrix m(s,0,0,s,(48-d->width()*s)/2,(48-d->height()*s)/2);d->render(b,m);return true;}
#endif
#include <csignal>
#include <csetjmp>
static sigjmp_buf jb;static void al(int){siglongjmp(jb,1);}
int main(int c,char**v){int sh=c>3?atoi(v[3]):0,ns=c>4?atoi(v[4]):1;signal(SIGALRM,al);std::vector<std::string>fs;std::ifstream in(v[1]);{int i=0;for(std::string s;std::getline(in,s);)if(i++%ns==sh)fs.push_back(s);}FILE*o=fopen(v[2],"wb");std::vector<uint32_t>px(48*48);std::vector<double>t;int fail=0;bool first=true;double t0=now();
 for(auto&f:fs){std::fill(px.begin(),px.end(),0);double a=now();bool ok=false;if(sigsetjmp(jb,1)==0){alarm(2);ok=draw(f.c_str(),px.data());alarm(0);}else{printf("HANG %s\n",f.c_str());std::fill(px.begin(),px.end(),0);}t.push_back(now()-a);fail+=!ok;fwrite(px.data(),4,px.size(),o);if(first){printf("first icon %.1f ms\n",now()-t0);mem(" after 1 icon");first=false;}if(t.size()==40)mem(" after 40 icons");}
 std::sort(t.begin(),t.end());printf(" median %.0f us  95%% %.0f us  slowest %.1f ms  failed to load %d of %zu\n",t[t.size()/2]*1e3,t[t.size()*95/100]*1e3,t.back(),fail,t.size());fclose(o);}
