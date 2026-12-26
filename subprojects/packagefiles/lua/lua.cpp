// All of Lua as one file, which compiles smaller. Left out are the parts a config must not have:
// loading C modules (loadlib.c) and the debug library (ldblib.c). At the end is one addition.
#define LUA_CORE
#define LUA_LIB
#define ltable_c
#define lvm_c

#include "src/lprefix.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Declares the functions that programs use with C names, as they expect.
#include "lua-minnow.hpp"

// Our patch calls this in every loop that a script can make as long as it likes. A hook is only set
// to stop a script that has run for too long, and raises an error.
static void checktime(lua_State *L) {
    if (__builtin_expect(lua_gethookmask(L) != 0, 0))
        lua_gethook(L)(L, nullptr);
}

#include "src/lapi.c"
#include "src/lcode.c"
#include "src/lctype.c"
#include "src/ldebug.c"
#include "src/ldo.c"
#include "src/ldump.c"
#include "src/lfunc.c"
#include "src/lgc.c"
#include "src/llex.c"
#include "src/lmem.c"
#include "src/lobject.c"
#include "src/lopcodes.c"
#include "src/lparser.c"
#include "src/lstate.c"
#include "src/lstring.c"
#include "src/ltable.c"
#include "src/ltm.c"
#include "src/lundump.c"
#include "src/lvm.c"
#include "src/lzio.c"

#include "src/lauxlib.c"

#include "src/lbaselib.c"
#include "src/lcorolib.c"
#include "src/liolib.c"
#include "src/lmathlib.c"
#include "src/loslib.c"
#include "src/lstrlib.c"
#include "src/ltablib.c"
#include "src/lutf8lib.c"

// Exchanges the contents of two tables without a metatable, in no time and without copies. That
// turns a table into another one while everybody who has it keeps it.
void lua_swaptables(lua_State *L, int first, int second) {
    Table *a = hvalue(index2value(L, first));
    Table *b = hvalue(index2value(L, second));
    lu_byte flags = a->flags;
    a->flags = b->flags;
    b->flags = flags;
    lu_byte lsizenode = a->lsizenode;
    a->lsizenode = b->lsizenode;
    b->lsizenode = lsizenode;
    unsigned int asize = a->asize;
    a->asize = b->asize;
    b->asize = asize;
    Value *array = a->array;
    a->array = b->array;
    b->array = array;
    Node *node = a->node;
    a->node = b->node;
    b->node = node;
    invalidateTMcache(a);
    invalidateTMcache(b);
    // The garbage collector has to look at both again.
    if (isblack(obj2gco(a)))
        luaC_barrierback_(L, obj2gco(a));
    if (isblack(obj2gco(b)))
        luaC_barrierback_(L, obj2gco(b));
}
