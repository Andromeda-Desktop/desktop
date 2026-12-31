#include "software_vulkan.h"

#include <atomic>
#include <cstdint>

#ifdef __linux__
#include "core/log.h"

#include <dlfcn.h>
#include <vulkan/vulkan_core.h>
#endif

namespace {
#ifdef __linux__
  constexpr Logger kLog("vulkan");

  template <typename T> T instanceCall(PFN_vkGetInstanceProcAddr get, VkInstance instance, const char* name) {
    return reinterpret_cast<T>(get(instance, name));
  }

  bool firstDeviceIsProcessor() {
    // The loader stays open for the process: mpv uses it next.
    void* loader = ::dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (loader == nullptr) {
      return false;
    }
    const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(loader, "vkGetInstanceProcAddr"));
    if (get == nullptr) {
      return false;
    }
    const auto create = instanceCall<PFN_vkCreateInstance>(get, nullptr, "vkCreateInstance");
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance instance = VK_NULL_HANDLE;
    if (create == nullptr || create(&info, nullptr, &instance) != VK_SUCCESS) {
      return false;
    }
    const auto enumerate = instanceCall<PFN_vkEnumeratePhysicalDevices>(get, instance, "vkEnumeratePhysicalDevices");
    const auto describe =
        instanceCall<PFN_vkGetPhysicalDeviceProperties>(get, instance, "vkGetPhysicalDeviceProperties");
    const auto destroy = instanceCall<PFN_vkDestroyInstance>(get, instance, "vkDestroyInstance");
    VkPhysicalDevice first = VK_NULL_HANDLE;
    std::uint32_t count = 1;
    bool processor = false;
    // VK_INCOMPLETE, more devices than the one asked for, is a success code as well.
    if (enumerate(instance, &count, &first) >= VK_SUCCESS && count > 0) {
      VkPhysicalDeviceProperties properties{};
      describe(first, &properties);
      processor = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
      if (processor) {
        kLog.info("Vulkan runs on the processor ({}): videos are decoded without it", properties.deviceName);
      }
    }
    destroy(instance, nullptr);
    return processor;
  }
#else
  bool firstDeviceIsProcessor() { return false; }
#endif

  enum class Answer { None, Card, Processor };
  std::atomic<Answer> g_answer = Answer::None;
} // namespace

namespace software_vulkan {
  bool ask() {
    static const bool processor = firstDeviceIsProcessor();
    g_answer = processor ? Answer::Processor : Answer::Card;
    return processor;
  }

  std::optional<bool> known() noexcept {
    const Answer answer = g_answer;
    return answer == Answer::None ? std::nullopt : std::optional(answer == Answer::Processor);
  }
} // namespace software_vulkan
