#include "flex.hpp"
#include "../mem/common.hpp"
#include <yoga/Yoga.h>
#include <random>
#include <functional>
struct T{float w,h;};static YGSize ms(YGNodeConstRef n,float w,YGMeasureMode wm,float h,YGMeasureMode hm){auto*t=(T*)YGNodeGetContext(n);return{wm==YGMeasureModeExactly?w:wm==YGMeasureModeAtMost?std::min(w,t->w):t->w,hm==YGMeasureModeExactly?h:hm==YGMeasureModeAtMost?std::min(h,t->h):t->h};}
struct Pair{YGNodeRef y;Flex*f;};
static std::vector<Pair>all;static std::vector<T*>ts;
static YGConfigRef cfg;
static Pair mk(){Pair p{YGNodeNewWithConfig(cfg),new Flex};all.push_back(p);return p;}
static void add(Pair a,Pair b){YGNodeInsertChild(a.y,b.y,YGNodeGetChildCount(a.y));a.f->kids.push_back(b.f);b.f->parent=a.f;}
static Pair rnd(std::mt19937&g,int depth){auto R=[&](int n){return int(g()%n);};Pair p=mk();if(depth==0||R(4)==0){auto*t=new T{float(5+R(90)),float(8+R(20))};ts.push_back(t);YGNodeSetContext(p.y,t);YGNodeSetMeasureFunc(p.y,ms);p.f->leaf=true;p.f->tw=t->w;p.f->th=t->h;}
 else{int d=R(2);p.f->dir=d;YGNodeStyleSetFlexDirection(p.y,d?YGFlexDirectionColumn:YGFlexDirectionRow);int j=R(4);p.f->just=(Just)j;YGNodeStyleSetJustifyContent(p.y,(YGJustify[]){YGJustifyFlexStart,YGJustifyCenter,YGJustifyFlexEnd,YGJustifySpaceBetween}[j]);int a=R(4);p.f->align=(Al)a;YGNodeStyleSetAlignItems(p.y,(YGAlign[]){YGAlignStretch,YGAlignFlexStart,YGAlignCenter,YGAlignFlexEnd}[a]);if(R(2)){p.f->gap=4;YGNodeStyleSetGap(p.y,YGGutterAll,4);}if(R(2)){for(auto&x:p.f->pad)x=6;YGNodeStyleSetPadding(p.y,YGEdgeAll,6);}int n=1+R(5);for(int i=0;i<n;i++)add(p,rnd(g,depth-1));}
 if(R(4)==0){float w=20+R(100);p.f->size[0]=w;YGNodeStyleSetWidth(p.y,w);}if(R(5)==0){float h=20+R(40);p.f->size[1]=h;YGNodeStyleSetHeight(p.y,h);}if(R(3)==0){p.f->grow=1;YGNodeStyleSetFlexGrow(p.y,1);}if(R(3)==0){p.f->shrink=1;YGNodeStyleSetFlexShrink(p.y,1);}if(R(8)==0){p.f->mx[0]=60;YGNodeStyleSetMaxWidth(p.y,60);}if(R(8)==0){p.f->mn[0]=30;YGNodeStyleSetMinWidth(p.y,30);}return p;}
static size_t heap(){return mallinfo2().uordblks;}
static double med(std::function<void()>f){std::vector<double>t;f();double e=now()+400;while(t.size()<15||(now()<e&&t.size()<5000)){double a=now();f();t.push_back((now()-a)*1000);}std::sort(t.begin(),t.end());return t[t.size()/2];}
int main(){cfg=YGConfigNew();YGConfigSetPointScaleFactor(cfg,0);YGConfigSetUseWebDefaults(cfg,false);const float full[2]={1920,34};const Mode ex[2]={Exact,Exact};float r[2];
 // agreement on random trees
 int trees=0,same=0;long nodes=0,bad=0;for(int seed=0;seed<4000;seed++){all.clear();std::mt19937 g(seed);auto p=rnd(g,1+seed%4);p.f->size[0]=p.f->size[1]=p.f->mx[0]=p.f->mn[0]=AUTO;YGNodeStyleSetMaxWidth(p.y,YGUndefined);YGNodeStyleSetMinWidth(p.y,YGUndefined);YGNodeStyleSetWidth(p.y,400);YGNodeStyleSetHeight(p.y,200);const float a[2]={400,200};YGNodeCalculateLayout(p.y,400,200,YGDirectionLTR);flex(*p.f,a,ex,true,r);long b=0;for(auto&q:all){nodes++;b+=std::fabs(YGNodeLayoutGetLeft(q.y)-(q.f==p.f?0:q.f->pos[0]))>.6||std::fabs(YGNodeLayoutGetTop(q.y)-(q.f==p.f?0:q.f->pos[1]))>.6||std::fabs(YGNodeLayoutGetWidth(q.y)-q.f->out[0])>.6||std::fabs(YGNodeLayoutGetHeight(q.y)-q.f->out[1])>.6;}bad+=b;trees++;same+=b==0;YGNodeFreeRecursive(p.y);for(auto&q:all)delete q.f;}
 printf("agreement with Yoga: %d of %d random trees identical, %ld of %ld elements differ\n",same,trees,bad,nodes);
 auto build=[&](int groups,int per,bool yoga,std::vector<YGNodeRef>&yl,std::vector<Flex*>&fl)->std::pair<YGNodeRef,Flex*>{if(yoga){auto*root=YGNodeNewWithConfig(cfg);YGNodeStyleSetFlexDirection(root,YGFlexDirectionRow);for(int i=0;i<groups;i++){auto*g=YGNodeNewWithConfig(cfg);YGNodeStyleSetFlexDirection(g,YGFlexDirectionRow);YGNodeStyleSetGap(g,YGGutterAll,4);YGNodeStyleSetAlignItems(g,YGAlignCenter);if(i==1)YGNodeStyleSetFlexGrow(g,1);YGNodeInsertChild(root,g,i);for(int k=0;k<per;k++){auto*b=YGNodeNewWithConfig(cfg);YGNodeStyleSetPadding(b,YGEdgeAll,4);YGNodeInsertChild(g,b,k);auto*l=YGNodeNewWithConfig(cfg);static T t{40,14};YGNodeSetContext(l,&t);YGNodeSetMeasureFunc(l,ms);YGNodeInsertChild(b,l,0);yl.push_back(l);}}return{root,nullptr};}
  auto*root=new Flex;for(int i=0;i<groups;i++){auto*g=new Flex;g->gap=4;g->align=Center;if(i==1)g->grow=1;g->parent=root;root->kids.push_back(g);for(int k=0;k<per;k++){auto*b=new Flex;b->dir=1;for(auto&x:b->pad)x=4;b->parent=g;g->kids.push_back(b);auto*l=new Flex;l->leaf=true;l->tw=40;l->th=14;l->parent=b;b->kids.push_back(l);fl.push_back(l);}}return{nullptr,root};};
 for(auto[g,p]:{std::pair{3,8},{20,50}}){std::vector<YGNodeRef>yl;std::vector<Flex*>fl;size_t h0=heap();auto y=build(g,p,true,yl,fl).first;YGNodeCalculateLayout(y,1920,34,YGDirectionLTR);size_t h1=heap();auto f=build(g,p,false,yl,fl).second;flex(*f,full,ex,true,r);size_t h2=heap();int n=1+g+g*p*2;int k=0;
  printf("%5d elements: memory each  yoga %4zu B  own %4zu B\n",n,(h1-h0)/n,(h2-h1)/n);
  double yf=med([&]{for(auto*l:yl)YGNodeMarkDirty(l);YGNodeCalculateLayout(y,1920,34,YGDirectionLTR);}),of=med([&]{for(auto*l:fl)l->mark();flex(*f,full,ex,true,r);});
  double y1=med([&]{YGNodeMarkDirty(yl[k++%yl.size()]);YGNodeCalculateLayout(y,1920,34,YGDirectionLTR);}),o1=med([&]{fl[k++%fl.size()]->mark();flex(*f,full,ex,true,r);});
  printf("      everything changed: yoga %7.1f us  own %7.1f us     one label changed: yoga %6.1f us  own %6.1f us\n",yf,of,y1,o1);}
 printf("sizeof(own node) = %zu\n",sizeof(Flex));}
