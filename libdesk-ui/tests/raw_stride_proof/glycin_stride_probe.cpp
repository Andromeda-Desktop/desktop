// Diagnostic-only: same shipped Glycin conversion/request contract as andromeda-preview/src/image_loader.cpp.
#include <glycin-2/glycin.h>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string_view>
#include <cstdlib>
template<typename T> struct GObjectDeleter {void operator()(T* p) const noexcept {if(p)g_object_unref(p);}};
template<typename T> using GPtr=std::unique_ptr<T,GObjectDeleter<T>>;
int main(int argc,char** argv){
 if(argc<3){std::fprintf(stderr,"usage: probe scale_limit file...\n");return 2;}
 const auto max=static_cast<std::uint32_t>(std::strtoul(argv[1],nullptr,10));
 if(!max)return 2;
 unsigned decoded=0,eligible=0;
 for(int i=2;i<argc;i++){
  GPtr<GFile> file(g_file_new_for_path(argv[i]));GPtr<GlyLoader> loader(gly_loader_new(file.get()));
  gly_loader_set_accepted_memory_formats(loader.get(),GLY_MEMORY_SELECTION_R8G8B8A8);
  GError* error=nullptr;
  GPtr<GlyImage> image(gly_loader_load(loader.get(),&error));
  if(!image){std::printf("DECODE_UNAVAILABLE scale=%u file=%s error=%s\n",max,argv[i],error?error->message:"unknown");g_clear_error(&error);continue;}
  GPtr<GlyFrameRequest> request(gly_frame_request_new());gly_frame_request_set_scale(request.get(),max,max);
  GPtr<GlyFrame> frame(gly_image_get_specific_frame(image.get(),request.get(),&error));
  if(!frame){std::printf("FRAME_UNAVAILABLE scale=%u file=%s error=%s\n",max,argv[i],error?error->message:"unknown");g_clear_error(&error);continue;}
  if(gly_frame_get_memory_format(frame.get())!=GLY_MEMORY_R8G8B8A8){std::printf("UNEXPECTED_FORMAT scale=%u file=%s\n",max,argv[i]);continue;}
  GBytes* bytes=gly_frame_get_buf_bytes(frame.get());gsize size=0;(void)g_bytes_get_data(bytes,&size);
  auto width=gly_frame_get_width(frame.get()),height=gly_frame_get_height(frame.get()),stride=gly_frame_get_stride(frame.get());
  const auto tight=static_cast<std::uint64_t>(width)*4,need=static_cast<std::uint64_t>(stride)*height;
  const bool hit=stride>tight&&stride%4U==0&&need<=size;
  ++decoded;eligible+=hit?1U:0U;
  std::printf("DECODED scale=%u file=%s w=%u h=%u stride=%llu tight=%llu size=%llu path=%s\n",max,argv[i],static_cast<unsigned>(width),static_cast<unsigned>(height),static_cast<unsigned long long>(stride),static_cast<unsigned long long>(tight),static_cast<unsigned long long>(size),hit?"padded-eligible":stride==tight?"tight":"existing-fallback");
 }
 std::printf("SUMMARY scale=%u decoded=%u padded-eligible=%u\n",max,decoded,eligible);
 return decoded?0:1;
}
