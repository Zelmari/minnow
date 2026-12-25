// Prototype CPU painter: premultiplied ARGB32, analytic anti-aliasing, vectorised rows.
#pragma once
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <vector>
#include <numbers>
#define MULTI __attribute__((target_clones("avx2","default"),optimize("O3")))
struct Surf{uint32_t*px;int w,h;};
inline uint32_t premul(float r,float g,float b,float a){auto q=[&](float v){return uint32_t(v*a*255+.5f);};return uint32_t(a*255+.5f)<<24|q(r)<<16|q(g)<<8|q(b);}
MULTI inline void row_fill(uint32_t*d,int n,uint32_t c){for(int i=0;i<n;i++)d[i]=c;}
MULTI inline void row_over(uint32_t*__restrict d,int n,uint32_t c){ // solid over
 uint32_t ia=255-(c>>24);uint32_t rb=c&0xff00ff,ag=(c>>8)&0xff00ff;
 for(int i=0;i<n;i++){uint32_t p=d[i],x=(p&0xff00ff)*ia+0x800080,y=((p>>8)&0xff00ff)*ia+0x800080;x=((x+((x>>8)&0xff00ff))>>8)&0xff00ff;y=((y+((y>>8)&0xff00ff))>>8)&0xff00ff;d[i]=(x+rb)|((y+ag)<<8);}}
MULTI inline void row_mask(uint32_t*__restrict d,const uint8_t*__restrict m,int n,uint32_t c){ // solid * mask over (glyphs, corners)
 uint32_t rb=c&0xff00ff,ag=(c>>8)&0xff00ff;
 for(int i=0;i<n;i++){uint32_t k=m[i];uint32_t sx=rb*k+0x800080,sy=ag*k+0x800080;sx=((sx+((sx>>8)&0xff00ff))>>8)&0xff00ff;sy=((sy+((sy>>8)&0xff00ff))>>8)&0xff00ff;
  uint32_t ia=255-(sy>>16),p=d[i],x=(p&0xff00ff)*ia+0x800080,y=((p>>8)&0xff00ff)*ia+0x800080;x=((x+((x>>8)&0xff00ff))>>8)&0xff00ff;y=((y+((y>>8)&0xff00ff))>>8)&0xff00ff;d[i]=(x+sx)|((y+sy)<<8);}}
MULTI inline void row_src(uint32_t*__restrict d,const uint32_t*__restrict s,int n){ // image over
 for(int i=0;i<n;i++){uint32_t c=s[i],ia=255-(c>>24),p=d[i],x=(p&0xff00ff)*ia+0x800080,y=((p>>8)&0xff00ff)*ia+0x800080;x=((x+((x>>8)&0xff00ff))>>8)&0xff00ff;y=((y+((y>>8)&0xff00ff))>>8)&0xff00ff;d[i]=(x+(c&0xff00ff))|((y+((c>>8)&0xff00ff))<<8);}}
inline void rect(Surf&s,int x,int y,int w,int h,uint32_t c){int x0=std::max(x,0),x1=std::min(x+w,s.w);if(x1<=x0)return;for(int j=std::max(y,0);j<std::min(y+h,s.h);j++)(c>>24)==255?row_fill(s.px+j*s.w+x0,x1-x0,c):row_over(s.px+j*s.w+x0,x1-x0,c);}
// signed distance coverage of a rounded box; inner>0 leaves a border ring
inline float sd(float px,float py,float hw,float hh,float r){float qx=std::fabs(px)-hw+r,qy=std::fabs(py)-hh+r;return std::hypot(std::max(qx,0.f),std::max(qy,0.f))+std::min(std::max(qx,qy),0.f)-r;}
template<class RowColor> void rrect_c(Surf&s,float x,float y,float w,float h,float r,RowColor col){
 int y0=std::max(0,(int)std::floor(y)),y1=std::min(s.h,(int)std::ceil(y+h)),x0=std::max(0,(int)std::floor(x)),x1=std::min(s.w,(int)std::ceil(x+w));float cx=x+w/2,cy=y+h/2;uint8_t m[512];int R=std::min<int>(std::ceil(r)+1,(x1-x0+1)/2);
 for(int j=y0;j<y1;j++){uint32_t c=col(j);uint32_t*d=s.px+j*s.w;bool edge=j<y+r||j+1>y+h-r;if(!edge&&x==std::floor(x)&&w==std::floor(w)){(c>>24)==255?row_fill(d+x0,x1-x0,c):row_over(d+x0,x1-x0,c);continue;}
  auto cov=[&](int i){return (uint8_t)(std::clamp(.5f-sd(i+.5f-cx,j+.5f-cy,w/2,h/2,r),0.f,1.f)*255+.5f);};
  for(int i=0;i<R;i++)m[i]=cov(x0+i);row_mask(d+x0,m,R,c);
  int a=x0+R,b=x1-R;if(b>a){uint8_t k=cov((a+b)/2);if(k==255)(c>>24)==255?row_fill(d+a,b-a,c):row_over(d+a,b-a,c);else for(int i=a;i<b;i++)row_mask(d+i,&k,1,c);}
  for(int i=0;i<R&&x1-R+i>=a;i++)m[i]=cov(x1-R+i);if(b>=a)row_mask(d+x1-R,m,R,c);}}
inline void rrect(Surf&s,float x,float y,float w,float h,float r,uint32_t c){rrect_c(s,x,y,w,h,r,[=](int){return c;});}
inline void border(Surf&s,float x,float y,float w,float h,float r,float t,uint32_t c){float cx=x+w/2,cy=y+h/2;int R=std::ceil(std::max(r,t))+1;uint8_t m[512];
 for(int j=std::max(0,(int)y);j<std::min(s.h,(int)std::ceil(y+h));j++){uint32_t*d=s.px+j*s.w;auto cov=[&](int i){float a=sd(i+.5f-cx,j+.5f-cy,w/2,h/2,r),b=sd(i+.5f-cx,j+.5f-cy,w/2-t,h/2-t,std::max(0.f,r-t));return (uint8_t)((std::clamp(.5f-a,0.f,1.f)-std::clamp(.5f-b,0.f,1.f))*255+.5f);};
  int x0=x,x1=std::ceil(x+w);for(int i=0;i<R;i++)m[i]=cov(x0+i);row_mask(d+x0,m,R,c);uint8_t k=cov((x0+x1)/2);if(k==255)row_over(d+x0+R,x1-x0-2*R,c);else if(k)for(int i=x0+R;i<x1-R;i++)row_mask(d+i,&k,1,c);for(int i=0;i<R;i++)m[i]=cov(x1-R+i);row_mask(d+x1-R,m,R,c);}}
// Gaussian-like box shadow, separable erf approximation, no blur buffer
inline void shadow(Surf&s,float x,float y,float w,float h,float r,float sigma,uint32_t c){int e=std::ceil(sigma*3);int x0=std::max(0,(int)x-e),x1=std::min(s.w,(int)(x+w)+e),y0=std::max(0,(int)y-e),y1=std::min(s.h,(int)(y+h)+e);
 static thread_local std::vector<uint8_t>m;m.resize(x1-x0);static thread_local std::vector<float>ex;ex.resize(x1-x0);float k=1/(sigma*std::numbers::sqrt2_v<float>);(void)r;
 for(int i=x0;i<x1;i++)ex[i-x0]=.5f*(std::erf((i+.5f-x)*k)-std::erf((i+.5f-x-w)*k));
 for(int j=y0;j<y1;j++){float v=.5f*(std::erf((j+.5f-y)*k)-std::erf((j+.5f-y-h)*k))*255;for(int i=0;i<x1-x0;i++)m[i]=uint8_t(ex[i]*v+.5f);row_mask(s.px+j*s.w+x0,m.data(),x1-x0,c);}}
