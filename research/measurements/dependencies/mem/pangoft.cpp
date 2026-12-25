#include "common.hpp"
#include <vector>
#include <pango/pangoft2.h>
int main(){auto*fm=pango_ft2_font_map_new();pango_ft2_font_map_set_resolution(PANGO_FT2_FONT_MAP(fm),96,96);auto*x=pango_font_map_create_context(fm);auto*l=pango_layout_new(x);pango_layout_set_font_description(l,pango_font_description_from_string("Noto Sans 11"));pango_layout_set_text(l,"Thu 24 Dec  10:31  main.cpp - editor",-1);std::vector<unsigned char>b(1920*34);FT_Bitmap bm{};bm.rows=34;bm.width=1920;bm.pitch=1920;bm.buffer=b.data();bm.num_grays=256;bm.pixel_mode=FT_PIXEL_MODE_GRAY;pango_ft2_render_layout(&bm,l,0,0);mem("Pango without Cairo: one line");}
