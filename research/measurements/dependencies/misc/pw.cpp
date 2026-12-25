#include "../mem/common.hpp"
#include <filesystem>
#include <pipewire/pipewire.h>
int main(int c,char**v){mem("before");pw_init(&c,&v);mem("pw_init");auto*l=pw_loop_new(nullptr);auto*x=pw_context_new(l,nullptr,0);printf("context %s, threads %ld\n",x?"ok":"failed",std::distance(std::filesystem::directory_iterator("/proc/self/task"),{}));mem("PipeWire context, not connected");}
