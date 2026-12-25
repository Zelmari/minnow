#include "common.hpp"
#include <pango/pangocairo.h>
int main(int c,char**v){auto*s=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,1920,34);auto*cr=cairo_create(s);cairo_paint(cr);
 auto*l=pango_cairo_create_layout(cr);auto*d=pango_font_description_from_string("Noto Sans 11");pango_layout_set_font_description(l,d);
 pango_layout_set_text(l,"Thu 24 Dec  10:31  main.cpp - editor",-1);cairo_set_source_rgb(cr,1,1,1);pango_cairo_show_layout(cr,l);cairo_surface_flush(s);mem("Pango + Cairo: one line");
 pango_layout_set_text(l,"مرحبا בעולם नमस्ते Ελλάδα Жизнь",-1);pango_cairo_show_layout(cr,l);cairo_surface_flush(s);mem("  + Arabic, Hebrew, Hindi, Greek, Cyrillic");}
