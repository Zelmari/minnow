#include "../mem/common.hpp"
#include <systemd/sd-bus.h>
int main(){mem("before");sd_bus*b=nullptr;int r=sd_bus_open_user(&b);sd_bus_message*m=nullptr;sd_bus_error e=SD_BUS_ERROR_NULL;double a=now();r=sd_bus_call_method(b,"org.freedesktop.DBus","/","org.freedesktop.DBus","ListNames",&e,&m,"");printf("result %d, call %.2f ms\n",r,now()-a);mem("sd-bus connected, one call");}
