#include "../mem/common.hpp"
#include <nlohmann/json.hpp>
#include <yyjson.h>
#include <functional>
#include <vector>
#include <algorithm>
using J=nlohmann::json;static double med(std::function<void()>f){std::vector<double>t;f();double e=now()+300;while(now()<e){double a=now();f();t.push_back((now()-a)*1000);}std::sort(t.begin(),t.end());return t[t.size()/2];}
int main(){J w=J::array();for(int i=0;i<30;i++)w.push_back({{"window_id",i+100},{"app_id","org.example.app"+std::to_string(i)},{"title","A fairly normal window title, number "+std::to_string(i)},{"icon_name",nullptr},{"workspace_id",i%10+1},{"mapped",true},{"focused",i==3},{"floating",false},{"fullscreen",false},{"maximized",false},{"pinned",false}});std::string big=J{{"v",1},{"id",7},{"ok",true},{"result",{{"windows",w}}}}.dump(),small=J{{"v",1},{"event","window.focused"},{"seq",912},{"data",{{"window_id",104},{"workspace_id",3}}}}.dump();
 for(auto*s:{&big,&small}){size_t h=mallinfo2().uordblks;{auto j=J::parse(*s);h=mallinfo2().uordblks-h;}size_t h2=mallinfo2().uordblks;auto*d=yyjson_read(s->data(),s->size(),0);h2=mallinfo2().uordblks-h2;yyjson_doc_free(d);
  printf("%6zu bytes: parse nlohmann %6.1f us (%zu B heap)   yyjson %5.1f us (%zu B heap)\n",s->size(),med([&]{auto j=J::parse(*s);}),h,med([&]{auto*q=yyjson_read(s->data(),s->size(),0);yyjson_doc_free(q);}),h2);}}
