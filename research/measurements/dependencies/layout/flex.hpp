// Prototype single-line flexbox: direction, justify, align, grow, shrink, basis, padding, margin-free gap, min/max, fixed size, measured leaves.
#pragma once
#include <vector>
#include <cmath>
#include <algorithm>
#include <cstdint>
constexpr float AUTO=NAN;inline bool set(float v){return !std::isnan(v);}
enum Mode:uint8_t{Exact,AtMost,Undef};enum Just:uint8_t{JStart,JCenter,JEnd,JBetween};enum Al:uint8_t{Stretch,Start,Center,End};
struct Flex{float size[2]{AUTO,AUTO},mn[2]{AUTO,AUTO},mx[2]{AUTO,AUTO};float grow=0,shrink=0,gap=0,pad[4]{};/*l t r b*/uint8_t dir=0;Just just=JStart;Al align=Stretch;bool leaf=false,dirty=true;float tw=0,th=0;
 float pos[2]{},out[2]{};struct Cache{float a[2];Mode m[2];float r[2];};Cache cache[4];uint8_t nc=0;Flex*parent=nullptr;std::vector<Flex*>kids;
 float clampd(int d,float v)const{if(set(mx[d]))v=std::min(v,mx[d]);if(set(mn[d]))v=std::max(v,mn[d]);return std::max(v,pad[d]+pad[d+2]);}
 void mark(){for(auto*n=this;n&&(!n->dirty||n->nc);n=n->parent){n->dirty=true;n->nc=0;}}
};
inline long flex_calls=0;
// place=false only measures. Result in r[2]
inline void flex(Flex&n,const float av[2],const Mode md[2],bool place,float r[2]){
 flex_calls++;
 for(int i=0;i<n.nc&&!place;i++){auto&c=n.cache[i];bool ok=true;for(int d=0;d<2;d++)ok&=c.m[d]==md[d]&&(md[d]==Undef||c.a[d]==av[d]);if(ok){r[0]=c.r[0];r[1]=c.r[1];return;}}
 if(place&&!n.dirty&&md[0]==Exact&&md[1]==Exact&&n.out[0]==av[0]&&n.out[1]==av[1]){r[0]=av[0];r[1]=av[1];return;}
 if(n.leaf){float c[2]={n.tw+n.pad[0]+n.pad[2],n.th+n.pad[1]+n.pad[3]};for(int d=0;d<2;d++)r[d]=md[d]==Exact?av[d]:n.clampd(d,md[d]==AtMost?std::min(c[d],av[d]):c[d]);}
 else{const int M=n.dir,X=1-M;const float pm=n.pad[M]+n.pad[M+2],px=n.pad[X]+n.pad[X+2];const float im=md[M]==Undef?INFINITY:std::max(0.f,av[M]-pm),ix=md[X]==Undef?INFINITY:std::max(0.f,av[X]-px);
  auto limit=[](Flex&c,float a[2],Mode m[2]){for(int d=0;d<2;d++)if(set(c.mx[d])){if(m[d]==Undef){a[d]=c.mx[d];m[d]=AtMost;}else a[d]=std::min(a[d],c.mx[d]);}};
  const size_t k=n.kids.size();float small[2][16];std::vector<float>big;float*base=small[0],*fin=small[1];if(k>16){big.resize(k*2);base=big.data();fin=base+k;}
  float sum=n.gap*(k?k-1:0),tg=0,ts=0;
  auto child_cross=[&](Flex&c,float a[2],Mode m[2]){if(set(c.size[X])){a[X]=c.clampd(X,c.size[X]);m[X]=Exact;}else if(md[X]==Exact&&n.align==Stretch){a[X]=c.clampd(X,ix);m[X]=Exact;}else if(md[X]==Undef){a[X]=0;m[X]=Undef;}else{a[X]=ix;m[X]=AtMost;}};
  for(size_t i=0;i<k;i++){Flex&c=*n.kids[i];if(set(c.size[M]))base[i]=std::max(c.size[M],c.pad[M]+c.pad[M+2]);else{float a[2],s[2];Mode m[2];child_cross(c,a,m);a[M]=im;m[M]=im==INFINITY?Undef:AtMost;limit(c,a,m);flex(c,a,m,false,s);base[i]=s[M];}
   fin[i]=c.clampd(M,base[i]);sum+=fin[i];tg+=c.grow;ts+=c.shrink*base[i];}
  if(im!=INFINITY&&md[M]!=Undef){float freeb=im-n.gap*(k?k-1:0);for(size_t i=0;i<k;i++)freeb-=base[i];bool growing=im-sum>0;
   if((growing&&tg>0&&md[M]==Exact)||(!growing&&im-sum<0&&ts>0)){uint64_t froz[8]{};auto F=[&](size_t i)->bool{return i<512&&(froz[i>>6]>>(i&63)&1);};for(int pass=0;pass<8;pass++){float fr=im-n.gap*(k?k-1:0),g=0,sh=0;for(size_t i=0;i<k;i++){auto&c=*n.kids[i];if(F(i)){fr-=fin[i];}else{fr-=base[i];g+=c.grow;sh+=c.shrink*base[i];}}
     if(growing?g<=0:sh<=0)break;if(growing&&g<1)fr*=g;float viol=0;float want[1];for(int step=0;step<2;step++){bool any=false;for(size_t i=0;i<k;i++)if(!F(i)){auto&c=*n.kids[i];float w=growing?base[i]+fr*c.grow/g:base[i]+fr*c.shrink*base[i]/sh;float cl=c.clampd(M,w);if(!step){viol+=cl-w;}else{fin[i]=cl;if(viol==0||(viol>0&&cl>w)||(viol<0&&cl<w)){if(i<512)froz[i>>6]|=1ull<<(i&63);any=any||viol!=0;}}}(void)any;}(void)want;if(viol==0)break;}
    }}
  sum=n.gap*(k?k-1:0);float cross=0;for(size_t i=0;i<k;i++)sum+=fin[i];
  float cs[16];std::vector<float>csb;float*cx=cs;if(k>16){csb.resize(k);cx=csb.data();}
  for(size_t i=0;i<k;i++){Flex&c=*n.kids[i];float a[2],s[2];Mode m[2];child_cross(c,a,m);limit(c,a,m);a[M]=fin[i];m[M]=Exact;if(m[X]==Exact)cx[i]=a[X];else{flex(c,a,m,false,s);cx[i]=s[X];}cross=std::max(cross,cx[i]);}
  r[M]=md[M]==Exact?av[M]:n.clampd(M,md[M]==AtMost?std::min(sum+pm,std::max(av[M],0.f)):sum+pm);r[X]=md[X]==Exact?av[X]:n.clampd(X,md[X]==AtMost?std::min(cross+px,av[X]):cross+px);
  if(place){float ic=r[X]-px,rem=r[M]-pm-sum,p=n.pad[M],g=n.gap;if(n.just==JCenter)p+=rem/2;else if(n.just==JEnd)p+=rem;else if(n.just==JBetween&&k>1&&rem>0)g+=rem/(k-1);
   for(size_t i=0;i<k;i++){Flex&c=*n.kids[i];float f[2],s[2];const Mode e[2]={Exact,Exact};f[M]=fin[i];f[X]=n.align==Stretch&&!set(c.size[X])?c.clampd(X,ic):cx[i];flex(c,f,e,true,s);c.pos[M]=p;c.pos[X]=n.pad[X]+(n.align==Center?(ic-f[X])/2:n.align==End?ic-f[X]:0);p+=fin[i]+g;}}}
 if(place){n.out[0]=r[0];n.out[1]=r[1];n.dirty=false;}else{auto&c=n.cache[n.nc<4?n.nc++:3];c={{av[0],av[1]},{md[0],md[1]},{r[0],r[1]}};}
}
