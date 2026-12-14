#include "wayland/dsk_surface_client.h"
#include "dsk-surface-v1-client-protocol.h"
#include "dsk-surface-v1-server-protocol.h"
#include <wayland-client.h>
#include <wayland-server.h>
#include <sys/socket.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
static std::atomic<int> role;
static void drop(wl_client*,wl_resource* r) { wl_resource_destroy(r); }
static const struct wl_surface_interface surf{.destroy=drop};
static const struct wl_compositor_interface comp{
 .create_surface=[](wl_client* c,wl_resource*,uint32_t id) {
    auto* r=wl_resource_create(c,&wl_surface_interface,1,id);
    wl_resource_set_implementation(r,&surf,nullptr,nullptr);
 }
};
static const struct dsk_surface_v1_interface dsk{
  .destroy=drop,
  .watch_frame=[](wl_client*,wl_resource* r,uint32_t card){
    assert(wl_resource_get_version(r)>=28); assert(role.exchange(card)==-1);
    dsk_surface_v1_send_frame_radius(r,card?24:12);
    dsk_surface_v1_send_frame_radius(r,0);
    dsk_surface_v1_send_frame_radius(r,card?23:11);
  }
};
static const struct dsk_surface_manager_v1_interface mgr{
 .destroy=drop,
 .get_surface=[](wl_client* c,wl_resource* manager,uint32_t id,wl_resource*){
   auto* r=wl_resource_create(c,&dsk_surface_v1_interface,wl_resource_get_version(manager),id);
   wl_resource_set_implementation(r,&dsk,nullptr,nullptr);
 }
};
struct Peers{ int cap; wl_compositor* compositor; dsk_surface_manager_v1* manager; };
static const wl_registry_listener reg{
 .global=[](void* p,wl_registry* r,uint32_t n,const char* name,uint32_t version){
  auto& peers=*static_cast<Peers*>(p);
  if(!strcmp(name,"wl_compositor")) peers.compositor=(wl_compositor*)wl_registry_bind(r,n,&wl_compositor_interface,1);
  if(!strcmp(name,"dsk_surface_manager_v1")) peers.manager=(dsk_surface_manager_v1*)wl_registry_bind(r,n,&dsk_surface_manager_v1_interface,std::min<int>(version,peers.cap));
 },
 .global_remove=[](void*,wl_registry*,uint32_t){}
};
int main(){
 for(int server:{27,28}) for(int client:{27,28}) for(int mode:{-1,0,1}){
  role=-1; int f[2]; assert(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,f)==0);
  auto* s=wl_display_create(); assert(s);
  assert(wl_global_create(s,&wl_compositor_interface,1,nullptr,[](wl_client* c,void*,uint32_t v,uint32_t id){
    wl_resource_set_implementation(wl_resource_create(c,&wl_compositor_interface,v,id),&comp,nullptr,nullptr);
  }));
  assert(wl_global_create(s,&dsk_surface_manager_v1_interface,server,nullptr,[](wl_client* c,void*,uint32_t v,uint32_t id){
    wl_resource_set_implementation(wl_resource_create(c,&dsk_surface_manager_v1_interface,v,id),&mgr,nullptr,nullptr);
  }));
  assert(wl_client_create(s,f[0]));
  std::atomic<bool> running=true;
  std::thread thread([&](){while(running){wl_event_loop_dispatch(wl_display_get_event_loop(s),5);wl_display_flush_clients(s);}});
  auto* c=wl_display_connect_to_fd(f[1]); assert(c);
  Peers peers{client};
  auto* r=wl_display_get_registry(c); wl_registry_add_listener(r,&reg,&peers);
  assert(wl_display_roundtrip(c)>=0 && peers.manager && peers.compositor);
  auto* surface=wl_compositor_create_surface(peers.compositor);
  {
    DskSurfaceClient d(peers.manager,surface); std::vector<int> got;
    if(mode<0) d.watchFrame(false,{}); else d.watchFrame(mode,[&](int radius){got.push_back(radius);});
    assert(wl_display_roundtrip(c)>=0);
    bool subscribed=client>=28 && server>=28 && mode>=0;
    assert(role==(subscribed?mode:-1));
    assert(got==(subscribed?std::vector<int>{mode?24:12,0,mode?23:11}:std::vector<int>{}));
  }
  wl_surface_destroy(surface); dsk_surface_manager_v1_destroy(peers.manager);wl_compositor_destroy(peers.compositor);wl_registry_destroy(r);
  assert(wl_display_roundtrip(c)>=0);
  running=false; thread.join(); wl_display_disconnect(c); wl_display_destroy_clients(s); wl_display_destroy(s);
  printf("PASS client=%d server=%d mode=%d\n",client,server,mode);
 }
}
