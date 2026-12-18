// Overlay pictures handed to SteamVR as Vulkan textures (SetOverlayTexture).
//
// Why not SetOverlayRaw: on the Frame (SteamVR 2.19, 2026-12-17) the compositor reads raw overlay pictures from a
// shared file and dies with SIGBUS when the program that set them stops or restarts: every stop of handpeek took
// SteamVR down. Vulkan textures are what overlay apps normally use and are imported by the compositor.
//
// Vulkan is loaded at run time (libvulkan.so.1), so nothing extra is linked. Pictures are small (the hand discs,
// ~200 px; the panel, once in a while): each upload copies RGBA through a mapped buffer into the image and waits for
// it before handing the image to SteamVR.
#pragma once
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <openvr.h>
#include <vulkan/vulkan.h>

#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace handpeek {

class VkTextures {
public:
    struct Target {
        int w = 0, h = 0;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory image_mem = VK_NULL_HANDLE;
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory buf_mem = VK_NULL_HANDLE;
        void* map = nullptr;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        bool used = false;
    };

    ~VkTextures() { destroy(); }

    bool init(std::string& error) {
        lib_ = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib_) return fail(error, "can't load libvulkan.so.1");
        gipa_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib_, "vkGetInstanceProcAddr"));
        if (!gipa_) return fail(error, "no vkGetInstanceProcAddr");
        auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa_(nullptr, "vkCreateInstance"));

        std::vector<std::string> iext = split(required_instance_extensions());
        std::vector<const char*> iext_c;
        for (auto& s : iext) iext_c.push_back(s.c_str());
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "handpeek";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = static_cast<uint32_t>(iext_c.size());
        ici.ppEnabledExtensionNames = iext_c.data();
        if (createInstance(&ici, nullptr, &instance_) != VK_SUCCESS) return fail(error, "vkCreateInstance failed");
#define HP_VK_I(n) n = reinterpret_cast<PFN_##n>(gipa_(instance_, #n))
        HP_VK_I(vkDestroyInstance);
        HP_VK_I(vkEnumeratePhysicalDevices);
        HP_VK_I(vkGetPhysicalDeviceQueueFamilyProperties);
        HP_VK_I(vkGetPhysicalDeviceMemoryProperties);
        HP_VK_I(vkCreateDevice);
        HP_VK_I(vkGetDeviceProcAddr);

        // The GPU the headset is on (there's one on the Frame).
        uint64_t hmd_dev = 0;
        vr::VRSystem()->GetOutputDevice(&hmd_dev, vr::TextureType_Vulkan, instance_);
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(instance_, &n, nullptr);
        std::vector<VkPhysicalDevice> pds(n);
        vkEnumeratePhysicalDevices(instance_, &n, pds.data());
        if (pds.empty()) return fail(error, "no Vulkan device");
        phys_ = pds[0];
        for (auto p : pds)
            if (reinterpret_cast<uint64_t>(p) == hmd_dev) phys_ = p;

        vkGetPhysicalDeviceQueueFamilyProperties(phys_, &n, nullptr);
        std::vector<VkQueueFamilyProperties> qf(n);
        vkGetPhysicalDeviceQueueFamilyProperties(phys_, &n, qf.data());
        family_ = UINT32_MAX;
        for (uint32_t i = 0; i < n; ++i)
            if (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT)) {
                family_ = i;
                if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
            }
        if (family_ == UINT32_MAX) return fail(error, "no Vulkan queue");

        std::vector<std::string> dext = split(required_device_extensions(phys_));
        std::vector<const char*> dext_c;
        for (auto& s : dext) dext_c.push_back(s.c_str());
        float prio = 0.5f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = family_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<uint32_t>(dext_c.size());
        dci.ppEnabledExtensionNames = dext_c.data();
        if (vkCreateDevice(phys_, &dci, nullptr, &device_) != VK_SUCCESS) return fail(error, "vkCreateDevice failed");
#define HP_VK_D(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(device_, #n))
        HP_VK_D(vkDestroyDevice);
        HP_VK_D(vkGetDeviceQueue);
        HP_VK_D(vkDeviceWaitIdle);
        HP_VK_D(vkCreateImage);
        HP_VK_D(vkDestroyImage);
        HP_VK_D(vkGetImageMemoryRequirements);
        HP_VK_D(vkAllocateMemory);
        HP_VK_D(vkFreeMemory);
        HP_VK_D(vkBindImageMemory);
        HP_VK_D(vkCreateBuffer);
        HP_VK_D(vkDestroyBuffer);
        HP_VK_D(vkGetBufferMemoryRequirements);
        HP_VK_D(vkBindBufferMemory);
        HP_VK_D(vkMapMemory);
        HP_VK_D(vkCreateCommandPool);
        HP_VK_D(vkDestroyCommandPool);
        HP_VK_D(vkAllocateCommandBuffers);
        HP_VK_D(vkFreeCommandBuffers);
        HP_VK_D(vkBeginCommandBuffer);
        HP_VK_D(vkEndCommandBuffer);
        HP_VK_D(vkCmdPipelineBarrier);
        HP_VK_D(vkCmdCopyBufferToImage);
        HP_VK_D(vkQueueSubmit);
        HP_VK_D(vkCreateFence);
        HP_VK_D(vkDestroyFence);
        HP_VK_D(vkWaitForFences);
        HP_VK_D(vkResetFences);
        vkGetDeviceQueue(device_, family_, 0, &queue_);
        vkGetPhysicalDeviceMemoryProperties(phys_, &memprops_);

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = family_;
        if (vkCreateCommandPool(device_, &pci, nullptr, &pool_) != VK_SUCCESS) return fail(error, "no command pool");
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (vkCreateFence(device_, &fci, nullptr, &fence_) != VK_SUCCESS) return fail(error, "no fence");
        notes_ = std::to_string(iext.size()) + " instance + " + std::to_string(dext.size()) + " device extensions for SteamVR";
        return true;
    }

    const std::string& notes() const { return notes_; }

    // Copies `rgba` (w x h) into the target's image and gives it to SteamVR as `overlay`'s picture.
    bool upload(Target& t, const uint8_t* rgba, int w, int h, vr::IVROverlay* ov, vr::VROverlayHandle_t overlay) {
        if (!device_) return false;
        if (t.w != w || t.h != h) {
            release(t);
            if (!create(t, w, h)) return false;
        }
        std::memcpy(t.map, rgba, static_cast<size_t>(w) * h * 4);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(t.cmd, &bi);
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.oldLayout = t.used ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(t.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        vkCmdCopyBufferToImage(t.cmd, t.buf, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        // SteamVR expects submitted Vulkan textures in TRANSFER_SRC_OPTIMAL.
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(t.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        vkEndCommandBuffer(t.cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &t.cmd;
        vkResetFences(device_, 1, &fence_);
        if (vkQueueSubmit(queue_, 1, &si, fence_) != VK_SUCCESS) return false;
        vkWaitForFences(device_, 1, &fence_, VK_TRUE, 100'000'000);
        t.used = true;

        vr::VRVulkanTextureData_t vk{};
        vk.m_nImage = reinterpret_cast<uint64_t>(t.image);
        vk.m_pDevice = device_;
        vk.m_pPhysicalDevice = phys_;
        vk.m_pInstance = instance_;
        vk.m_pQueue = queue_;
        vk.m_nQueueFamilyIndex = family_;
        vk.m_nWidth = static_cast<uint32_t>(w);
        vk.m_nHeight = static_cast<uint32_t>(h);
        vk.m_nFormat = VK_FORMAT_R8G8B8A8_UNORM;
        vk.m_nSampleCount = 1;
        vr::Texture_t tex{&vk, vr::TextureType_Vulkan, vr::ColorSpace_Auto};
        return ov->SetOverlayTexture(overlay, &tex) == vr::VROverlayError_None;
    }

    void release(Target& t) {
        if (!device_) return;
        if (t.image || t.buf) vkDeviceWaitIdle(device_);
        if (t.cmd) vkFreeCommandBuffers(device_, pool_, 1, &t.cmd);
        if (t.image) vkDestroyImage(device_, t.image, nullptr);
        if (t.image_mem) vkFreeMemory(device_, t.image_mem, nullptr);
        if (t.buf) vkDestroyBuffer(device_, t.buf, nullptr);
        if (t.buf_mem) vkFreeMemory(device_, t.buf_mem, nullptr);
        t = Target{};
    }

    // After VR_Shutdown (SteamVR must be done with the images).
    void destroy() {
        if (device_) {
            vkDeviceWaitIdle(device_);
            for (Target* t : owned_) release(*t);
            if (fence_) vkDestroyFence(device_, fence_, nullptr);
            if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
            vkDestroyDevice(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (instance_) vkDestroyInstance(instance_, nullptr), instance_ = VK_NULL_HANDLE;
        if (lib_) dlclose(lib_), lib_ = nullptr;
    }

    void own(Target& t) { owned_.push_back(&t); }

private:
    static bool fail(std::string& e, const char* m) {
        e = std::string("Vulkan: ") + m;
        return false;
    }
    static std::vector<std::string> split(const std::string& s) {
        std::vector<std::string> v;
        std::istringstream in(s);
        for (std::string w; in >> w;) v.push_back(w);
        return v;
    }
    static std::string required_instance_extensions() {
        if (!vr::VRCompositor()) return "";
        char b[4096] = {};
        vr::VRCompositor()->GetVulkanInstanceExtensionsRequired(b, sizeof(b));
        return b;
    }
    static std::string required_device_extensions(VkPhysicalDevice p) {
        if (!vr::VRCompositor()) return "";
        char b[4096] = {};
        vr::VRCompositor()->GetVulkanDeviceExtensionsRequired(p, b, sizeof(b));
        return b;
    }
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        for (uint32_t i = 0; i < memprops_.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (memprops_.memoryTypes[i].propertyFlags & want) == want) return i;
        return UINT32_MAX;
    }
    bool create(Target& t, int w, int h) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = VK_FORMAT_R8G8B8A8_UNORM;
        ii.extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        ii.mipLevels = ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device_, &ii, nullptr, &t.image) != VK_SUCCESS) return false;
        VkMemoryRequirements r;
        vkGetImageMemoryRequirements(device_, t.image, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = r.size;
        ai.memoryTypeIndex = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = memory_type(r.memoryTypeBits, 0);
        if (vkAllocateMemory(device_, &ai, nullptr, &t.image_mem) != VK_SUCCESS) return false;
        vkBindImageMemory(device_, t.image, t.image_mem, 0);

        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = static_cast<VkDeviceSize>(w) * h * 4;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(device_, &bci, nullptr, &t.buf) != VK_SUCCESS) return false;
        vkGetBufferMemoryRequirements(device_, t.buf, &r);
        ai.allocationSize = r.size;
        ai.memoryTypeIndex =
            memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device_, &ai, nullptr, &t.buf_mem) != VK_SUCCESS)
            return false;
        vkBindBufferMemory(device_, t.buf, t.buf_mem, 0);
        if (vkMapMemory(device_, t.buf_mem, 0, VK_WHOLE_SIZE, 0, &t.map) != VK_SUCCESS) return false;

        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool_;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device_, &cai, &t.cmd) != VK_SUCCESS) return false;
        t.w = w, t.h = h, t.used = false;
        return true;
    }

    void* lib_ = nullptr;
    PFN_vkGetInstanceProcAddr gipa_ = nullptr;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memprops_{};
    std::vector<Target*> owned_;
    std::string notes_;

    PFN_vkDestroyInstance vkDestroyInstance = nullptr;
    PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkCreateDevice vkCreateDevice = nullptr;
    PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = nullptr;
    PFN_vkDestroyDevice vkDestroyDevice = nullptr;
    PFN_vkGetDeviceQueue vkGetDeviceQueue = nullptr;
    PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
    PFN_vkCreateImage vkCreateImage = nullptr;
    PFN_vkDestroyImage vkDestroyImage = nullptr;
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory = nullptr;
    PFN_vkFreeMemory vkFreeMemory = nullptr;
    PFN_vkBindImageMemory vkBindImageMemory = nullptr;
    PFN_vkCreateBuffer vkCreateBuffer = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
    PFN_vkMapMemory vkMapMemory = nullptr;
    PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool vkDestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
    PFN_vkFreeCommandBuffers vkFreeCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = nullptr;
    PFN_vkQueueSubmit vkQueueSubmit = nullptr;
    PFN_vkCreateFence vkCreateFence = nullptr;
    PFN_vkDestroyFence vkDestroyFence = nullptr;
    PFN_vkWaitForFences vkWaitForFences = nullptr;
    PFN_vkResetFences vkResetFences = nullptr;
};

}  // namespace handpeek
