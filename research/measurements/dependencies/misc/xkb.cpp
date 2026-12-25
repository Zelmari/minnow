#include "../mem/common.hpp"
#include <xkbcommon/xkbcommon.h>
int main(){mem("before");auto*c=xkb_context_new(XKB_CONTEXT_NO_FLAGS);xkb_rule_names n{};auto*k=xkb_keymap_new_from_names(c,&n,XKB_KEYMAP_COMPILE_NO_FLAGS);char*s=xkb_keymap_get_as_string(k,XKB_KEYMAP_FORMAT_TEXT_V1);std::string t=s;free(s);xkb_keymap_unref(k);xkb_context_unref(c);malloc_trim(0);mem("reset");
 c=xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);double a=now();k=xkb_keymap_new_from_string(c,t.c_str(),XKB_KEYMAP_FORMAT_TEXT_V1,XKB_KEYMAP_COMPILE_NO_FLAGS);printf("keymap text %zu KB, compile %.2f ms\n",t.size()/1024,now()-a);mem("keymap loaded (as a Wayland client does)");}
