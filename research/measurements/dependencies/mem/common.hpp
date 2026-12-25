#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <string>
#include <malloc.h>
#include <unistd.h>
#include <fstream>
inline double now(){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();}
inline double proc_ms(){ // since process start
 timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t); return t.tv_sec*1e3+t.tv_nsec/1e6;}
inline void mem(const char*l){long pss=0,rss=0,pc=0,pd=0,v;char k[64];std::ifstream f("/proc/self/smaps_rollup");std::string s;
 while(std::getline(f,s))if(sscanf(s.c_str(),"%63[^:]: %ld kB",k,&v)==2){if(!strcmp(k,"Rss"))rss=v;if(!strcmp(k,"Pss"))pss=v;if(!strcmp(k,"Private_Clean"))pc=v;if(!strcmp(k,"Private_Dirty"))pd=v;}
 int libs=0;std::string last;std::ifstream m("/proc/self/maps");while(std::getline(m,s)){auto p=s.find('/');if(p!=s.npos&&s.find(".so",p)!=s.npos&&s.substr(p)!=last){last=s.substr(p);libs++;}}
 printf("%-44s RSS %6.2f  PSS %5.2f  private %5.2f  dirty %5.2f MiB  libs %2d  cpu %5.1f ms\n",l,rss/1024.,pss/1024.,(pc+pd)/1024.,pd/1024.,libs,proc_ms());}
