#include "common.hpp"
#include <cairo/cairo.h>
int main(){auto*s=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,1920,34);auto*cr=cairo_create(s);cairo_paint(cr);cairo_arc(cr,20,17,10,0,6.28);cairo_set_source_rgb(cr,1,0,0);cairo_fill(cr);cairo_surface_flush(s);mem("Cairo alone: shapes, no text");}
