#include "common.hpp"
#include <vector>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#ifdef FC
#include <fontconfig/fontconfig.h>
#endif
int main(){std::vector<unsigned>px(1920*34);
 std::string file="/usr/share/fonts/noto/NotoSans-Regular.ttf";
#ifdef FC
 auto*p=FcNameParse((const FcChar8*)"Noto Sans");FcConfigSubstitute(nullptr,p,FcMatchPattern);FcDefaultSubstitute(p);FcResult r;auto*m=FcFontMatch(nullptr,p,&r);FcChar8*f;FcPatternGetString(m,FC_FILE,0,&f);file=(char*)f;
#endif
 FT_Library ft;FT_Init_FreeType(&ft);FT_Face face;if(FT_New_Face(ft,file.c_str(),0,&face)){puts("no font");return 1;}FT_Set_Char_Size(face,0,11*64,96,96);
 auto*hf=hb_ft_font_create_referenced(face);auto*b=hb_buffer_create();hb_buffer_add_utf8(b,"Thu 24 Dec  10:31  main.cpp - editor",-1,0,-1);hb_buffer_guess_segment_properties(b);hb_shape(hf,b,nullptr,0);
 unsigned n;auto*gi=hb_buffer_get_glyph_infos(b,&n);auto*gp=hb_buffer_get_glyph_positions(b,&n);int x=0;
 for(unsigned i=0;i<n;i++){FT_Load_Glyph(face,gi[i].codepoint,FT_LOAD_RENDER);auto&bm=face->glyph->bitmap;for(unsigned yy=0;yy<bm.rows;yy++)for(unsigned xx=0;xx<bm.width;xx++){int Y=24-face->glyph->bitmap_top+yy,X=(x>>6)+face->glyph->bitmap_left+xx;if(X>=0&&X<1920&&Y>=0&&Y<34)px[Y*1920+X]=bm.buffer[yy*bm.pitch+xx]*0x01010101u;}x+=gp[i].x_advance;}
#ifdef FC
 mem("HarfBuzz + FreeType + Fontconfig: one line");
#else
 mem("HarfBuzz + FreeType, font path given");
#endif
}
