// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#pragma once
// Dynamic Vulkan VK_KHR_cooperative_matrix (Intel Arc XMX DPAS) + DX12 Shared-Memory / Timeline-Fence Bridge.
// Zero static Vulkan SDK or vulkan-1.lib dependency — vulkan-1.dll is loaded dynamically via LoadLibraryA
// so objdump -p remains 100% standard Windows system DLLs only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <atomic>
#include <string>
#include <vector>
#include <unordered_map>

namespace intel_xmx {

using LogFn = void (*)(const char* fmt, ...);

static constexpr uint32_t PACK_MAGIC_IXMX = 0x584D5849u; // 'IXMX'

enum TileVariant : int {
    TILE_NONE     = -1,
    TILE_8x16x16  = 0, // Intel Arc Battlemage / Lunar Lake / Panther Lake / Alchemist SIMD16
    TILE_8x8x16   = 1, // Intel Arc Alchemist SIMD8 fallback
    TILE_16x16x16 = 2, // AMD RDNA 3 (ForceVulkanXMX=1) & 16x16x16-capable GPUs
    TILE_COMMON   = 3, // Tile-agnostic shaders (e.g. border zeroers)
};

static inline uint32_t makePackKey(int tileVariant, int passId) {
    return ((uint32_t)(tileVariant & 0xFF) << 16u) | ((uint32_t)passId & 0xFFFFu);
}

static inline const char* tileVariantName(int tv) {
    switch (tv) {
        case TILE_8x16x16:  return "8x16x16";
        case TILE_8x8x16:   return "8x8x16";
        case TILE_16x16x16: return "16x16x16";
        default:            return "none";
    }
}

// PCI Device ID classifier for Intel Arc XMX GPUs (Alchemist, Battlemage, Lunar Lake Xe2, Panther Lake Xe3)
static inline bool isIntelArcXmxPci(uint32_t vendorId, uint32_t deviceId) {
    if (vendorId != 0x8086u) return false;
    if (deviceId >= 0x5690u && deviceId <= 0x56CFu) return true; // Alchemist (A-series discrete & mobile)
    if (deviceId >= 0xE200u && deviceId <= 0xE22Fu) return true; // Battlemage (B-series discrete)
    if (deviceId >= 0x64A0u && deviceId <= 0x64AFu) return true; // Lunar Lake (Xe2 Arc 130V/140V)
    if (deviceId >= 0xB080u && deviceId <= 0xB0BFu) return true; // Panther Lake (Xe3)
    return false;
}

static inline bool isIntelVendor(uint32_t vendorId) {
    return vendorId == 0x8086u;
}

// ============================================================================
// Minimal Self-Contained Vulkan 1.3 + KHR Win32 / CoopMat ABI
// ============================================================================
typedef uint32_t VkFlags;
typedef uint32_t VkBool32;
typedef uint64_t VkDeviceSize;
typedef int32_t  VkResult;

typedef struct VkInstance_T*            VkInstance;
typedef struct VkPhysicalDevice_T*      VkPhysicalDevice;
typedef struct VkDevice_T*              VkDevice;
typedef struct VkQueue_T*               VkQueue;
typedef struct VkCommandPool_T*         VkCommandPool;
typedef struct VkCommandBuffer_T*       VkCommandBuffer;
typedef struct VkBuffer_T*              VkBuffer;
typedef struct VkDeviceMemory_T*        VkDeviceMemory;
typedef struct VkSemaphore_T*           VkSemaphore;
typedef struct VkShaderModule_T*        VkShaderModule;
typedef struct VkDescriptorSetLayout_T* VkDescriptorSetLayout;
typedef struct VkDescriptorPool_T*      VkDescriptorPool;
typedef struct VkDescriptorSet_T*       VkDescriptorSet;
typedef struct VkPipelineLayout_T*      VkPipelineLayout;
typedef struct VkPipelineCache_T*       VkPipelineCache;
typedef struct VkPipeline_T*            VkPipeline;
typedef struct VkFence_T*               VkFence;

static constexpr VkResult VK_OK = 0;

enum : uint32_t {
    VK_STYPE_APPLICATION_INFO                               = 0,
    VK_STYPE_INSTANCE_CREATE_INFO                           = 1,
    VK_STYPE_DEVICE_QUEUE_CREATE_INFO                       = 2,
    VK_STYPE_DEVICE_CREATE_INFO                             = 3,
    VK_STYPE_SUBMIT_INFO                                    = 4,
    VK_STYPE_MEMORY_ALLOCATE_INFO                           = 5,
    VK_STYPE_SEMAPHORE_CREATE_INFO                          = 9,
    VK_STYPE_BUFFER_CREATE_INFO                             = 12,
    VK_STYPE_SHADER_MODULE_CREATE_INFO                      = 16,
    VK_STYPE_PIPELINE_SHADER_STAGE_CREATE_INFO              = 18,
    VK_STYPE_COMPUTE_PIPELINE_CREATE_INFO                   = 29,
    VK_STYPE_PIPELINE_LAYOUT_CREATE_INFO                    = 30,
    VK_STYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO              = 32,
    VK_STYPE_DESCRIPTOR_POOL_CREATE_INFO                    = 33,
    VK_STYPE_DESCRIPTOR_SET_ALLOCATE_INFO                   = 34,
    VK_STYPE_WRITE_DESCRIPTOR_SET                           = 35,
    VK_STYPE_COMMAND_POOL_CREATE_INFO                       = 39,
    VK_STYPE_COMMAND_BUFFER_ALLOCATE_INFO                   = 40,
    VK_STYPE_COMMAND_BUFFER_BEGIN_INFO                      = 42,
    VK_STYPE_MEMORY_BARRIER                                 = 46,
    VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES            = 49,
    VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES            = 51,
    VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES            = 53,
    VK_STYPE_PHYSICAL_DEVICE_PROPERTIES_2                   = 1000059001,
    VK_STYPE_PHYSICAL_DEVICE_ID_PROPERTIES                  = 1000071004,
    VK_STYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO             = 1000072000,
    VK_STYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR            = 1000073000,
    VK_STYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR             = 1000073001,
    VK_STYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR         = 1000078000,
    VK_STYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES            = 1000094000,
    VK_STYPE_MEMORY_DEDICATED_ALLOCATE_INFO                 = 1000127000,
    VK_STYPE_SEMAPHORE_TYPE_CREATE_INFO                     = 1000207002,
    VK_STYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO                 = 1000207003,
    VK_STYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPS    = 1000225000,
    VK_STYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE   = 1000225001,
    VK_STYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES    = 1000506000,
    VK_STYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR              = 1000506001,
};

struct VkApplicationInfo {
    uint32_t sType; const void* pNext;
    const char* pApplicationName; uint32_t applicationVersion;
    const char* pEngineName; uint32_t engineVersion; uint32_t apiVersion;
};
struct VkInstanceCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    const VkApplicationInfo* pApplicationInfo;
    uint32_t enabledLayerCount; const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount; const char* const* ppEnabledExtensionNames;
};
struct VkPhysicalDeviceProperties {
    uint32_t apiVersion, driverVersion, vendorID, deviceID, deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint32_t padAlign;
    uint64_t limitsAndSparse[80];
};
struct VkPhysicalDeviceProperties2 {
    uint32_t sType; void* pNext;
    VkPhysicalDeviceProperties properties;
};
struct VkPhysicalDeviceIDProperties {
    uint32_t sType; void* pNext;
    uint8_t deviceUUID[16], driverUUID[16], deviceLUID[8];
    uint32_t deviceNodeMask; VkBool32 deviceLUIDValid;
};
struct VkPhysicalDeviceSubgroupProperties {
    uint32_t sType; void* pNext;
    uint32_t subgroupSize;
    VkFlags supportedStages, supportedOperations;
    VkBool32 quadOperationsInAllStages;
};
struct VkPhysicalDeviceSubgroupSizeControlProperties {
    uint32_t sType; void* pNext;
    uint32_t minSubgroupSize, maxSubgroupSize, maxComputeWorkgroupSubgroups;
    VkFlags requiredSubgroupSizeStages;
};
struct VkCooperativeMatrixPropertiesKHR {
    uint32_t sType; void* pNext;
    uint32_t MSize, NSize, KSize;
    uint32_t AType, BType, CType, ResultType;
    VkBool32 saturatingAccumulation;
    uint32_t scope;
};
struct VkExtensionProperties { char extensionName[256]; uint32_t specVersion; };
struct VkQueueFamilyProperties {
    VkFlags queueFlags; uint32_t queueCount, timestampValidBits; uint32_t minImageTransferGranularity[3];
};
struct VkDeviceQueueCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    uint32_t queueFamilyIndex, queueCount; const float* pQueuePriorities;
};
struct VkDeviceCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    uint32_t queueCreateInfoCount; const VkDeviceQueueCreateInfo* pQueueCreateInfos;
    uint32_t enabledLayerCount; const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount; const char* const* ppEnabledExtensionNames;
    const void* pEnabledFeatures;
};
struct VkPhysicalDeviceVulkan11Features {
    uint32_t sType; void* pNext;
    VkBool32 storageBuffer16BitAccess;
    VkBool32 uniformAndStorageBuffer16BitAccess;
    VkBool32 storagePushConstant16;
    VkBool32 storageInputOutput16;
    VkBool32 multiview;
    VkBool32 multiviewGeometryShader;
    VkBool32 multiviewTessellationShader;
    VkBool32 variablePointersStorageBuffer;
    VkBool32 variablePointers;
    VkBool32 protectedMemory;
    VkBool32 samplerYcbcrConversion;
    VkBool32 shaderDrawParameters;
};
struct VkPhysicalDeviceVulkan12Features {
    uint32_t sType; void* pNext;
    VkBool32 samplerMirrorClampToEdge;
    VkBool32 drawIndirectCount;
    VkBool32 storageBuffer8BitAccess;
    VkBool32 uniformAndStorageBuffer8BitAccess;
    VkBool32 storagePushConstant8;
    VkBool32 shaderBufferInt64Atomics;
    VkBool32 shaderSharedInt64Atomics;
    VkBool32 shaderFloat16;
    VkBool32 shaderInt8;
    VkBool32 descriptorIndexing;
    VkBool32 shaderInputAttachmentArrayDynamicIndexing;
    VkBool32 shaderUniformTexelBufferArrayDynamicIndexing;
    VkBool32 shaderStorageTexelBufferArrayDynamicIndexing;
    VkBool32 shaderUniformBufferArrayNonUniformIndexing;
    VkBool32 shaderSampledImageArrayNonUniformIndexing;
    VkBool32 shaderStorageBufferArrayNonUniformIndexing;
    VkBool32 shaderStorageImageArrayNonUniformIndexing;
    VkBool32 shaderInputAttachmentArrayNonUniformIndexing;
    VkBool32 shaderUniformTexelBufferArrayNonUniformIndexing;
    VkBool32 shaderStorageTexelBufferArrayNonUniformIndexing;
    VkBool32 descriptorBindingUniformBufferUpdateAfterBind;
    VkBool32 descriptorBindingSampledImageUpdateAfterBind;
    VkBool32 descriptorBindingStorageImageUpdateAfterBind;
    VkBool32 descriptorBindingStorageBufferUpdateAfterBind;
    VkBool32 descriptorBindingUniformTexelBufferUpdateAfterBind;
    VkBool32 descriptorBindingStorageTexelBufferUpdateAfterBind;
    VkBool32 descriptorBindingUpdateUnusedWhilePending;
    VkBool32 descriptorBindingPartiallyBound;
    VkBool32 descriptorBindingVariableDescriptorCount;
    VkBool32 runtimeDescriptorArray;
    VkBool32 samplerFilterMinmax;
    VkBool32 scalarBlockLayout;
    VkBool32 imagelessFramebuffer;
    VkBool32 uniformBufferStandardLayout;
    VkBool32 shaderSubgroupExtendedTypes;
    VkBool32 separateDepthStencilLayouts;
    VkBool32 hostQueryReset;
    VkBool32 timelineSemaphore;
    VkBool32 bufferDeviceAddress;
    VkBool32 bufferDeviceAddressCaptureReplay;
    VkBool32 bufferDeviceAddressMultiDevice;
    VkBool32 vulkanMemoryModel;
    VkBool32 vulkanMemoryModelDeviceScope;
    VkBool32 vulkanMemoryModelAvailabilityVisibilityChains;
    VkBool32 shaderOutputViewportIndex;
    VkBool32 shaderOutputLayer;
    VkBool32 subgroupBroadcastDynamicId;
};
struct VkPhysicalDeviceVulkan13Features {
    uint32_t sType; void* pNext;
    VkBool32 robustImageAccess;
    VkBool32 inlineUniformBlock;
    VkBool32 descriptorBindingInlineUniformBlockUpdateAfterBind;
    VkBool32 pipelineCreationCacheControl;
    VkBool32 privateData;
    VkBool32 shaderDemoteToHelperInvocation;
    VkBool32 shaderTerminateInvocation;
    VkBool32 subgroupSizeControl;
    VkBool32 computeFullSubgroups;
    VkBool32 synchronization2;
    VkBool32 textureCompressionASTC_HDR;
    VkBool32 shaderZeroInitializeWorkgroupMemory;
    VkBool32 dynamicRendering;
    VkBool32 shaderIntegerDotProduct;
    VkBool32 maintenance4;
};
struct VkPhysicalDeviceCooperativeMatrixFeaturesKHR {
    uint32_t sType; void* pNext;
    VkBool32 cooperativeMatrix;
    VkBool32 cooperativeMatrixRobustBufferAccess;
};
struct VkExternalMemoryBufferCreateInfo { uint32_t sType; const void* pNext; VkFlags handleTypes; };
struct VkBufferCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags; VkDeviceSize size;
    VkFlags usage; uint32_t sharingMode; uint32_t queueFamilyIndexCount; const uint32_t* pQueueFamilyIndices;
};
struct VkMemoryRequirements { VkDeviceSize size, alignment; uint32_t memoryTypeBits; };
struct VkMemoryDedicatedAllocateInfo { uint32_t sType; const void* pNext; void* image; VkBuffer buffer; };
struct VkImportMemoryWin32HandleInfoKHR { uint32_t sType; const void* pNext; uint32_t handleType; HANDLE handle; LPCWSTR name; };
struct VkMemoryAllocateInfo { uint32_t sType; const void* pNext; VkDeviceSize allocationSize; uint32_t memoryTypeIndex; };
struct VkMemoryWin32HandlePropertiesKHR { uint32_t sType; void* pNext; uint32_t memoryTypeBits; };
struct VkSemaphoreTypeCreateInfo { uint32_t sType; const void* pNext; uint32_t semaphoreType; uint64_t initialValue; };
struct VkSemaphoreCreateInfo { uint32_t sType; const void* pNext; VkFlags flags; };
struct VkImportSemaphoreWin32HandleInfoKHR {
    uint32_t sType; const void* pNext; VkSemaphore semaphore; VkFlags flags; uint32_t handleType; HANDLE handle; LPCWSTR name;
};
struct VkShaderModuleCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags; size_t codeSize; const uint32_t* pCode;
};
struct VkSpecializationMapEntry { uint32_t constantID, offset; size_t size; };
struct VkSpecializationInfo {
    uint32_t mapEntryCount; const VkSpecializationMapEntry* pMapEntries;
    size_t dataSize; const void* pData;
};
struct VkPipelineShaderStageRequiredSubgroupSizeCreateInfo {
    uint32_t sType; void* pNext; uint32_t requiredSubgroupSize;
};
struct VkPipelineShaderStageCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags; uint32_t stage;
    VkShaderModule module; const char* pName; const VkSpecializationInfo* pSpecializationInfo;
};
struct VkDescriptorSetLayoutBinding {
    uint32_t binding, descriptorType, descriptorCount; VkFlags stageFlags; const void* pImmutableSamplers;
};
struct VkDescriptorSetLayoutCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    uint32_t bindingCount; const VkDescriptorSetLayoutBinding* pBindings;
};
struct VkPushConstantRange { VkFlags stageFlags; uint32_t offset, size; };
struct VkPipelineLayoutCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    uint32_t setLayoutCount; const VkDescriptorSetLayout* pSetLayouts;
    uint32_t pushConstantRangeCount; const VkPushConstantRange* pPushConstantRanges;
};
struct VkComputePipelineCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags;
    VkPipelineShaderStageCreateInfo stage; VkPipelineLayout layout;
    VkPipeline basePipelineHandle; int32_t basePipelineIndex;
};
struct VkDescriptorPoolSize { uint32_t type, descriptorCount; };
struct VkDescriptorPoolCreateInfo {
    uint32_t sType; const void* pNext; VkFlags flags; uint32_t maxSets;
    uint32_t poolSizeCount; const VkDescriptorPoolSize* pPoolSizes;
};
struct VkDescriptorSetAllocateInfo {
    uint32_t sType; const void* pNext; VkDescriptorPool descriptorPool;
    uint32_t descriptorSetCount; const VkDescriptorSetLayout* pSetLayouts;
};
struct VkDescriptorBufferInfo { VkBuffer buffer; VkDeviceSize offset, range; };
struct VkWriteDescriptorSet {
    uint32_t sType; const void* pNext; VkDescriptorSet dstSet;
    uint32_t dstBinding, dstArrayElement, descriptorCount, descriptorType;
    const void* pImageInfo; const VkDescriptorBufferInfo* pBufferInfo; const void* pTexelBufferView;
};
struct VkCommandPoolCreateInfo { uint32_t sType; const void* pNext; VkFlags flags; uint32_t queueFamilyIndex; };
struct VkCommandBufferAllocateInfo { uint32_t sType; const void* pNext; VkCommandPool commandPool; uint32_t level, commandBufferCount; };
struct VkCommandBufferBeginInfo { uint32_t sType; const void* pNext; VkFlags flags; const void* pInheritanceInfo; };
struct VkMemoryBarrier { uint32_t sType; const void* pNext; VkFlags srcAccessMask, dstAccessMask; };
struct VkTimelineSemaphoreSubmitInfo {
    uint32_t sType; const void* pNext;
    uint32_t waitSemaphoreValueCount; const uint64_t* pWaitSemaphoreValues;
    uint32_t signalSemaphoreValueCount; const uint64_t* pSignalSemaphoreValues;
};
struct VkSubmitInfo {
    uint32_t sType; const void* pNext;
    uint32_t waitSemaphoreCount; const VkSemaphore* pWaitSemaphores; const VkFlags* pWaitDstStageMask;
    uint32_t commandBufferCount; const VkCommandBuffer* pCommandBuffers;
    uint32_t signalSemaphoreCount; const VkSemaphore* pSignalSemaphores;
};

typedef void (*PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (WINAPI *PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef PFN_vkVoidFunction (WINAPI *PFN_vkGetDeviceProcAddr)(VkDevice, const char*);

struct ProbeResult {
    bool        supported       = false;
    bool        isIntel         = false;
    bool        isIntelArcXmx   = false;
    uint32_t    vendorId        = 0;
    uint32_t    deviceId        = 0;
    uint32_t    apiMajor        = 0;
    uint32_t    apiMinor        = 0;
    TileVariant tileVariant     = TILE_NONE;
    uint32_t    tileM           = 0;
    uint32_t    tileN           = 0;
    uint32_t    tileK           = 0;
    uint32_t    subgroupSize    = 32;
    bool        useReqSubgroup  = false;
    char        deviceName[256] = {};
    char        failReason[160] = {};
};

struct PassDispatch {
    int      passId = -1;
    uint32_t gx     = 0;
    uint32_t gy     = 0;
    uint32_t gz     = 1;
    uint32_t tszX   = 0;
    uint32_t tszY   = 0;
};

struct ShaderSlice {
    const uint8_t* data = nullptr;
    size_t         size = 0;
};

// Lightweight standalone probe (loads vulkan-1.dll dynamically, matches DX12 adapter LUID, queries coopmat tiles)
static inline ProbeResult probeVulkanCoopMat(ID3D12Device* d3dDev, bool allowNonIntelForce) {
    ProbeResult res{};
    if (!d3dDev) {
        snprintf(res.failReason, sizeof(res.failReason), "null ID3D12Device");
        return res;
    }

    LUID dxLuid = d3dDev->GetAdapterLuid();
    HMODULE hVk = LoadLibraryA("vulkan-1.dll");
    if (!hVk) {
        snprintf(res.failReason, sizeof(res.failReason), "vulkan-1.dll not found");
        return res;
    }
    auto pGetInstProc = (PFN_vkGetInstanceProcAddr)GetProcAddress(hVk, "vkGetInstanceProcAddr");
    if (!pGetInstProc) {
        snprintf(res.failReason, sizeof(res.failReason), "vkGetInstanceProcAddr missing");
        return res;
    }
    auto pCreateInst = (VkResult(WINAPI*)(const VkInstanceCreateInfo*, const void*, VkInstance*))pGetInstProc(nullptr, "vkCreateInstance");
    if (!pCreateInst) {
        snprintf(res.failReason, sizeof(res.failReason), "vkCreateInstance missing");
        return res;
    }

    VkApplicationInfo app{};
    app.sType = VK_STYPE_APPLICATION_INFO;
    app.pApplicationName = "NoExcuse-FG";
    app.pEngineName = "NoExcuse-XMX";
    app.apiVersion = (1u << 22) | (3u << 12); // Vulkan 1.3
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = nullptr;
    VkResult vr = pCreateInst(&ici, nullptr, &inst);
    if (vr != VK_OK || !inst) {
        snprintf(res.failReason, sizeof(res.failReason), "vkCreateInstance failed (%d)", vr);
        return res;
    }

    auto pDestroyInst = (void(WINAPI*)(VkInstance, const void*))pGetInstProc(inst, "vkDestroyInstance");
    auto pEnumPhys    = (VkResult(WINAPI*)(VkInstance, uint32_t*, VkPhysicalDevice*))pGetInstProc(inst, "vkEnumeratePhysicalDevices");
    auto pGetProps2   = (void(WINAPI*)(VkPhysicalDevice, VkPhysicalDeviceProperties2*))pGetInstProc(inst, "vkGetPhysicalDeviceProperties2");
    auto pEnumExts    = (VkResult(WINAPI*)(VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*))pGetInstProc(inst, "vkEnumerateDeviceExtensionProperties");
    auto pGetCoop     = (VkResult(WINAPI*)(VkPhysicalDevice, uint32_t*, VkCooperativeMatrixPropertiesKHR*))pGetInstProc(inst, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR");

    uint32_t pcnt = 0;
    if (!pEnumPhys || !pGetProps2 || !pEnumExts || pEnumPhys(inst, &pcnt, nullptr) != VK_OK || pcnt == 0) {
        snprintf(res.failReason, sizeof(res.failReason), "no Vulkan physical devices");
        if (pDestroyInst) pDestroyInst(inst, nullptr);
        return res;
    }

    std::vector<VkPhysicalDevice> phys(pcnt);
    pEnumPhys(inst, &pcnt, phys.data());

    bool foundLuid = false;
    for (VkPhysicalDevice pd : phys) {
        VkPhysicalDeviceSubgroupSizeControlProperties sgCtrl{};
        sgCtrl.sType = VK_STYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPS;
        VkPhysicalDeviceSubgroupProperties sgProp{};
        sgProp.sType = VK_STYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        sgProp.pNext = &sgCtrl;
        VkPhysicalDeviceIDProperties idp{};
        idp.sType = VK_STYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        idp.pNext = &sgProp;
        VkPhysicalDeviceProperties2 p2{};
        p2.sType = VK_STYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &idp;
        pGetProps2(pd, &p2);

        if (!idp.deviceLUIDValid) continue;
        LUID vkLuid{};
        memcpy(&vkLuid, idp.deviceLUID, sizeof(LUID));
        if (vkLuid.LowPart != dxLuid.LowPart || vkLuid.HighPart != dxLuid.HighPart) continue;

        foundLuid = true;
        res.vendorId = p2.properties.vendorID;
        res.deviceId = p2.properties.deviceID;
        res.apiMajor = p2.properties.apiVersion >> 22;
        res.apiMinor = (p2.properties.apiVersion >> 12) & 0x3FFu;
        res.isIntel  = isIntelVendor(res.vendorId);
        res.isIntelArcXmx = isIntelArcXmxPci(res.vendorId, res.deviceId);
        snprintf(res.deviceName, sizeof(res.deviceName), "%s", p2.properties.deviceName);

        if (!res.isIntel && !allowNonIntelForce) {
            snprintf(res.failReason, sizeof(res.failReason), "non-Intel GPU (0x%04X)", res.vendorId);
            break;
        }
        if (res.apiMajor < 1 || (res.apiMajor == 1 && res.apiMinor < 3)) {
            snprintf(res.failReason, sizeof(res.failReason), "Vulkan %u.%u < 1.3", res.apiMajor, res.apiMinor);
            break;
        }

        uint32_t ecnt = 0;
        pEnumExts(pd, nullptr, &ecnt, nullptr);
        std::vector<VkExtensionProperties> exts(ecnt);
        if (ecnt > 0) pEnumExts(pd, nullptr, &ecnt, exts.data());
        bool hasCoop = false, hasExtMem = false, hasExtSem = false;
        for (const auto& e : exts) {
            if (strcmp(e.extensionName, "VK_KHR_cooperative_matrix") == 0) hasCoop = true;
            else if (strcmp(e.extensionName, "VK_KHR_external_memory_win32") == 0) hasExtMem = true;
            else if (strcmp(e.extensionName, "VK_KHR_external_semaphore_win32") == 0) hasExtSem = true;
        }
        if (!hasCoop || !hasExtMem || !hasExtSem || !pGetCoop) {
            snprintf(res.failReason, sizeof(res.failReason), "missing Vulkan exts (coop=%d mem=%d sem=%d)",
                     hasCoop ? 1 : 0, hasExtMem ? 1 : 0, hasExtSem ? 1 : 0);
            break;
        }

        uint32_t ccnt = 0;
        pGetCoop(pd, &ccnt, nullptr);
        std::vector<VkCooperativeMatrixPropertiesKHR> cps(ccnt);
        for (auto& c : cps) { c.sType = VK_STYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR; c.pNext = nullptr; }
        if (ccnt > 0) pGetCoop(pd, &ccnt, cps.data());

        bool has8x16x16 = false, has8x8x16 = false, has16x16x16 = false;
        for (const auto& c : cps) {
            // FP16(0) x FP16(0) + FP32(1) -> FP32(1), scope=Subgroup(3), saturating=0
            if (c.AType == 0u && c.BType == 0u && c.CType == 1u && c.ResultType == 1u && c.scope == 3u && !c.saturatingAccumulation) {
                if (c.MSize == 8u  && c.NSize == 16u && c.KSize == 16u) has8x16x16  = true;
                if (c.MSize == 8u  && c.NSize == 8u  && c.KSize == 16u) has8x8x16   = true;
                if (c.MSize == 16u && c.NSize == 16u && c.KSize == 16u) has16x16x16 = true;
            }
        }
        if (has8x16x16) {
            res.tileVariant = TILE_8x16x16;  res.tileM = 8;  res.tileN = 16; res.tileK = 16;
        } else if (has8x8x16) {
            res.tileVariant = TILE_8x8x16;   res.tileM = 8;  res.tileN = 8;  res.tileK = 16;
        } else if (has16x16x16) {
            res.tileVariant = TILE_16x16x16; res.tileM = 16; res.tileN = 16; res.tileK = 16;
        } else {
            snprintf(res.failReason, sizeof(res.failReason), "no supported FP16->FP32 cooperative_matrix tile (count=%u)", ccnt);
            break;
        }

        // Pick clean subgroup size matching GPU & tile:
        //  - Prefer 16 for Intel 8x16x16 (Xe2/Xe3/Alchemist SIMD16) if supported by requiredSubgroupSizeStages
        //  - Prefer 8 for Intel 8x8x16 if supported, else 16
        //  - Prefer 32 for 16x16x16 (AMD RDNA 3 / Xe2 SIMD32)
        const bool canReqComputeSG = ((sgCtrl.requiredSubgroupSizeStages & 0x20u /*VK_SHADER_STAGE_COMPUTE_BIT*/) != 0u) &&
                                     (sgCtrl.minSubgroupSize > 0u && sgCtrl.maxSubgroupSize >= sgCtrl.minSubgroupSize);
        uint32_t wantSG = (res.tileVariant == TILE_16x16x16) ? 32u : ((res.tileVariant == TILE_8x8x16) ? 8u : 16u);
        if (canReqComputeSG && wantSG >= sgCtrl.minSubgroupSize && wantSG <= sgCtrl.maxSubgroupSize) {
            res.subgroupSize = wantSG;
            res.useReqSubgroup = true;
        } else if (sgProp.subgroupSize == 8u || sgProp.subgroupSize == 16u || sgProp.subgroupSize == 32u || sgProp.subgroupSize == 64u) {
            res.subgroupSize = sgProp.subgroupSize;
            res.useReqSubgroup = false;
        } else {
            res.subgroupSize = (res.tileVariant == TILE_16x16x16) ? 32u : 16u;
            res.useReqSubgroup = false;
        }

        res.supported = true;
        break;
    }

    if (!foundLuid && !res.failReason[0]) {
        snprintf(res.failReason, sizeof(res.failReason), "DX12 adapter LUID not matched in Vulkan");
    }
    if (pDestroyInst) pDestroyInst(inst, nullptr);
    return res;
}

// ============================================================================
// Persistent Vulkan XMX Execution Bridge (Shared VRAM + Timeline Semaphore)
// ============================================================================
class Bridge {
public:
    static constexpr int CMD_SLOTS = 8;

    Bridge() = default;
    ~Bridge() { shutdown(); }

    bool isReady() const { return m_ready.load(std::memory_order_acquire); }
    ID3D12Fence* dxFence() const { return m_dxFence; }
    uint64_t nextFenceVal() { return m_fenceSeq.fetch_add(1, std::memory_order_acq_rel) + 1ULL; }
    const ProbeResult& probeInfo() const { return m_probe; }

    bool init(
        ID3D12Device* d3dDev,
        ID3D12Resource* scratchRes, uint64_t scratchSize,
        ID3D12Resource* initDefRes, uint64_t initSize,
        const ProbeResult& probe,
        const std::unordered_map<uint32_t, ShaderSlice>& shaderPack,
        LogFn logFn)
    {
        std::lock_guard<std::mutex> lk(m_mtx);
        shutdownLocked();
        m_log = logFn;
        m_probe = probe;
        if (!d3dDev || !scratchRes || !initDefRes || !probe.supported) return false;

        m_hVk = LoadLibraryA("vulkan-1.dll");
        if (!m_hVk) return false;
        m_vkGetInstProc = (PFN_vkGetInstanceProcAddr)GetProcAddress(m_hVk, "vkGetInstanceProcAddr");
        if (!m_vkGetInstProc) { shutdownLocked(); return false; }

        auto pCreateInst = (VkResult(WINAPI*)(const VkInstanceCreateInfo*, const void*, VkInstance*))m_vkGetInstProc(nullptr, "vkCreateInstance");
        if (!pCreateInst) { shutdownLocked(); return false; }

        VkApplicationInfo app{};
        app.sType = VK_STYPE_APPLICATION_INFO;
        app.pApplicationName = "NoExcuse-FG";
        app.pEngineName = "NoExcuse-XMX";
        app.apiVersion = (1u << 22) | (3u << 12);
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        if (pCreateInst(&ici, nullptr, &m_inst) != VK_OK || !m_inst) {
            logErr("vkCreateInstance failed");
            shutdownLocked();
            return false;
        }

        m_vkDestroyInst  = (void(WINAPI*)(VkInstance, const void*))m_vkGetInstProc(m_inst, "vkDestroyInstance");
        auto pEnumPhys   = (VkResult(WINAPI*)(VkInstance, uint32_t*, VkPhysicalDevice*))m_vkGetInstProc(m_inst, "vkEnumeratePhysicalDevices");
        auto pGetProps2  = (void(WINAPI*)(VkPhysicalDevice, VkPhysicalDeviceProperties2*))m_vkGetInstProc(m_inst, "vkGetPhysicalDeviceProperties2");
        auto pGetQF      = (void(WINAPI*)(VkPhysicalDevice, uint32_t*, VkQueueFamilyProperties*))m_vkGetInstProc(m_inst, "vkGetPhysicalDeviceQueueFamilyProperties");
        auto pCreateDev  = (VkResult(WINAPI*)(VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*))m_vkGetInstProc(m_inst, "vkCreateDevice");
        m_vkGetDevProc   = (PFN_vkGetDeviceProcAddr)m_vkGetInstProc(m_inst, "vkGetDeviceProcAddr");
        if (!pEnumPhys || !pGetProps2 || !pGetQF || !pCreateDev || !m_vkGetDevProc) {
            logErr("missing Vulkan instance functions");
            shutdownLocked();
            return false;
        }

        LUID dxLuid = d3dDev->GetAdapterLuid();
        uint32_t pcnt = 0;
        pEnumPhys(m_inst, &pcnt, nullptr);
        std::vector<VkPhysicalDevice> phys(pcnt);
        if (pcnt > 0) pEnumPhys(m_inst, &pcnt, phys.data());

        VkPhysicalDevice matchedPd = nullptr;
        for (VkPhysicalDevice pd : phys) {
            VkPhysicalDeviceIDProperties idp{}; idp.sType = VK_STYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 p2{}; p2.sType = VK_STYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &idp;
            pGetProps2(pd, &p2);
            if (!idp.deviceLUIDValid) continue;
            LUID vkLuid{}; memcpy(&vkLuid, idp.deviceLUID, sizeof(LUID));
            if (vkLuid.LowPart == dxLuid.LowPart && vkLuid.HighPart == dxLuid.HighPart) {
                matchedPd = pd;
                break;
            }
        }
        if (!matchedPd) {
            logErr("LUID mismatch during Bridge::init");
            shutdownLocked();
            return false;
        }

        uint32_t qcnt = 0;
        pGetQF(matchedPd, &qcnt, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qcnt);
        if (qcnt > 0) pGetQF(matchedPd, &qcnt, qfs.data());
        uint32_t compFam = UINT32_MAX;
        // Prefer dedicated async compute queue (COMPUTE && !GRAPHICS), fallback to any COMPUTE queue
        for (uint32_t i = 0; i < qcnt; ++i) {
            if ((qfs[i].queueFlags & 2u) && !(qfs[i].queueFlags & 1u)) { compFam = i; break; }
        }
        if (compFam == UINT32_MAX) {
            for (uint32_t i = 0; i < qcnt; ++i) {
                if (qfs[i].queueFlags & 2u) { compFam = i; break; }
            }
        }
        if (compFam == UINT32_MAX) {
            logErr("no Vulkan compute queue family");
            shutdownLocked();
            return false;
        }
        m_queueFamily = compFam;

        float qPrio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = compFam;
        qci.queueCount = 1;
        qci.pQueuePriorities = &qPrio;

        const char* devExts[] = {
            "VK_KHR_cooperative_matrix",
            "VK_KHR_external_memory_win32",
            "VK_KHR_external_semaphore_win32"
        };

        VkPhysicalDeviceVulkan11Features f11{};
        f11.sType = VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        f11.storageBuffer16BitAccess = 1;

        VkPhysicalDeviceVulkan12Features f12{};
        f12.sType = VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        f12.pNext = &f11;
        f12.shaderFloat16 = 1;
        f12.timelineSemaphore = 1;
        f12.vulkanMemoryModel = 1;
        f12.vulkanMemoryModelDeviceScope = 1;

        VkPhysicalDeviceVulkan13Features f13{};
        f13.sType = VK_STYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        f13.pNext = &f12;
        f13.subgroupSizeControl = probe.useReqSubgroup ? 1u : 0u;
        f13.computeFullSubgroups = probe.useReqSubgroup ? 1u : 0u;

        VkPhysicalDeviceCooperativeMatrixFeaturesKHR cmf{};
        cmf.sType = VK_STYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES;
        cmf.pNext = &f13;
        cmf.cooperativeMatrix = 1;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STYPE_DEVICE_CREATE_INFO;
        dci.pNext = &cmf;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 3;
        dci.ppEnabledExtensionNames = devExts;

        VkResult dr = pCreateDev(matchedPd, &dci, nullptr, &m_dev);
        if (dr != VK_OK || !m_dev) {
            // Retry without subgroupSizeControl if a driver dislikes it
            f13.subgroupSizeControl = 0;
            f13.computeFullSubgroups = 0;
            m_probe.useReqSubgroup = false;
            dr = pCreateDev(matchedPd, &dci, nullptr, &m_dev);
            if (dr != VK_OK || !m_dev) {
                logErr("vkCreateDevice failed (%d)", dr);
                shutdownLocked();
                return false;
            }
        }

        if (!resolveDeviceProcs()) {
            logErr("failed to resolve Vulkan device procedures");
            shutdownLocked();
            return false;
        }
        m_vkGetDeviceQueue(m_dev, compFam, 0, &m_queue);

        // 1. Import DX12 InitializerBuffer & ScratchBuffer (zero-copy VRAM via D3D12_RESOURCE_BIT = 0x40)
        if (!importDx12Buffer(d3dDev, initDefRes, initSize, m_initBuf, m_initMem)) {
            logErr("failed to import DX12 InitializerBuffer into Vulkan");
            shutdownLocked();
            return false;
        }
        if (!importDx12Buffer(d3dDev, scratchRes, scratchSize, m_scratchBuf, m_scratchMem)) {
            logErr("failed to import DX12 ScratchBuffer into Vulkan");
            shutdownLocked();
            return false;
        }

        // 2. Create shared DX12 Fence <-> Vulkan Timeline Semaphore (D3D12_FENCE_BIT = 0x08)
        HRESULT hrF = d3dDev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m_dxFence));
        if (FAILED(hrF) || !m_dxFence) {
            logErr("CreateFence(SHARED) failed hr=0x%08lX", hrF);
            shutdownLocked();
            return false;
        }
        HANDLE hFen = nullptr;
        hrF = d3dDev->CreateSharedHandle(m_dxFence, nullptr, GENERIC_ALL, nullptr, &hFen);
        if (FAILED(hrF) || !hFen) {
            logErr("CreateSharedHandle(fence) failed hr=0x%08lX", hrF);
            shutdownLocked();
            return false;
        }
        VkSemaphoreTypeCreateInfo stci{VK_STYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, 1u /*TIMELINE*/, 0ULL};
        VkSemaphoreCreateInfo sci{VK_STYPE_SEMAPHORE_CREATE_INFO, &stci, 0u};
        VkResult sr = m_vkCreateSemaphore(m_dev, &sci, nullptr, &m_vkSem);
        if (sr == VK_OK && m_vkSem) {
            VkImportSemaphoreWin32HandleInfoKHR ishi{
                VK_STYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR, nullptr,
                m_vkSem, 0u, 0x08u /*VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT*/, hFen, nullptr
            };
            sr = m_vkImportSemWin32(m_dev, &ishi);
        }
        CloseHandle(hFen);
        if (sr != VK_OK) {
            logErr("import timeline semaphore failed (%d)", sr);
            shutdownLocked();
            return false;
        }

        // 3. Descriptor Set Layout (4 aliased storage buffers: 0=InitHalf, 1=InitFloat, 2=ScratchHalf, 3=ScratchUint) + Pipeline Layout (16B push constants)
        VkDescriptorSetLayoutBinding bindings[4]{};
        for (uint32_t b = 0; b < 4u; ++b) {
            bindings[b].binding = b;
            bindings[b].descriptorType = 7u /*STORAGE_BUFFER*/;
            bindings[b].descriptorCount = 1u;
            bindings[b].stageFlags = 0x20u /*COMPUTE*/;
        }
        VkDescriptorSetLayoutCreateInfo dslci{VK_STYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0u, 4u, bindings};
        if (m_vkCreateDescSetLayout(m_dev, &dslci, nullptr, &m_descLayout) != VK_OK) {
            logErr("vkCreateDescriptorSetLayout failed");
            shutdownLocked();
            return false;
        }

        VkPushConstantRange pcr{0x20u /*COMPUTE*/, 0u, 16u}; // uint4 (tszX, tszY, pad0, pad1)
        VkPipelineLayoutCreateInfo plci{VK_STYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0u, 1u, &m_descLayout, 1u, &pcr};
        if (m_vkCreatePipeLayout(m_dev, &plci, nullptr, &m_pipeLayout) != VK_OK) {
            logErr("vkCreatePipelineLayout failed");
            shutdownLocked();
            return false;
        }

        VkDescriptorPoolSize dps{7u /*STORAGE_BUFFER*/, 4u};
        VkDescriptorPoolCreateInfo dpci{VK_STYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0u, 1u, 1u, &dps};
        if (m_vkCreateDescPool(m_dev, &dpci, nullptr, &m_descPool) != VK_OK) {
            logErr("vkCreateDescriptorPool failed");
            shutdownLocked();
            return false;
        }
        VkDescriptorSetAllocateInfo dsai{VK_STYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, m_descPool, 1u, &m_descLayout};
        if (m_vkAllocDescSets(m_dev, &dsai, &m_descSet) != VK_OK) {
            logErr("vkAllocateDescriptorSets failed");
            shutdownLocked();
            return false;
        }

        VkDescriptorBufferInfo bufInfos[4] = {
            { m_initBuf,    0ULL, initSize },
            { m_initBuf,    0ULL, initSize },
            { m_scratchBuf, 0ULL, scratchSize },
            { m_scratchBuf, 0ULL, scratchSize },
        };
        VkWriteDescriptorSet writes[4]{};
        for (int i = 0; i < 4; ++i) {
            writes[i].sType = VK_STYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = m_descSet;
            writes[i].dstBinding = (uint32_t)i;
            writes[i].descriptorCount = 1u;
            writes[i].descriptorType = 7u /*STORAGE_BUFFER*/;
            writes[i].pBufferInfo = &bufInfos[i];
        }
        m_vkUpdateDescSets(m_dev, 4u, writes, 0u, nullptr);

        // 4. Command Pools & Buffers (CMD_SLOTS ring)
        for (int i = 0; i < CMD_SLOTS; ++i) {
            VkCommandPoolCreateInfo cpci{VK_STYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0x02u /*RESET_COMMAND_BUFFER*/, compFam};
            if (m_vkCreateCmdPool(m_dev, &cpci, nullptr, &m_cmdPools[i]) != VK_OK) {
                logErr("vkCreateCommandPool[%d] failed", i);
                shutdownLocked();
                return false;
            }
            VkCommandBufferAllocateInfo cbai{VK_STYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, m_cmdPools[i], 0u /*PRIMARY*/, 1u};
            if (m_vkAllocCmdBufs(m_dev, &cbai, &m_cmdBufs[i]) != VK_OK) {
                logErr("vkAllocateCommandBuffers[%d] failed", i);
                shutdownLocked();
                return false;
            }
            m_cmdDoneVal[i] = 0ULL;
        }

        // 5. Compile pipelines for all passes available for selected tileVariant (+ TILE_COMMON border passes)
        int created = 0;
        for (int pid = 0; pid <= 190; ++pid) {
            auto it = shaderPack.find(makePackKey((int)m_probe.tileVariant, pid));
            bool isCommon = false;
            if (it == shaderPack.end()) {
                it = shaderPack.find(makePackKey((int)TILE_COMMON, pid));
                isCommon = (it != shaderPack.end());
            }
            if (it == shaderPack.end() || !it->second.data || it->second.size < 20 || (it->second.size & 3u) != 0u) continue;
            VkPipeline pipe = createComputePipeline(it->second.data, it->second.size, !isCommon);
            if (!pipe) {
                logErr("VkPipeline creation failed for pass%d (tile=%s, sg=%u, bytes=%zu)",
                       pid, tileVariantName((int)m_probe.tileVariant), m_probe.subgroupSize, it->second.size);
                shutdownLocked();
                return false;
            }
            m_pipelines[pid] = pipe;
            created++;
        }

        // Verify all 31 FP8 island passes (156..186) are compiled!
        for (int pid = 156; pid <= 186; ++pid) {
            if (!m_pipelines[pid]) {
                logErr("missing required FP8 island Vulkan pipeline pass%d", pid);
                shutdownLocked();
                return false;
            }
        }

        m_fenceSeq.store(0ULL, std::memory_order_release);
        m_cmdCursor = 0;
        m_ready.store(true, std::memory_order_release);
        if (m_log) {
            m_log("[RDNA-MLFG] INTEL-XMX: Vulkan bridge READY (%s | tile=%s | sg=%u(req=%d) | qFam=%u | pipelines=%d)\n",
                  m_probe.deviceName, tileVariantName((int)m_probe.tileVariant),
                  m_probe.subgroupSize, m_probe.useReqSubgroup ? 1 : 0, compFam, created);
        }
        return true;
    }

    bool hasPipeline(int passId) const {
        return (passId >= 0 && passId <= 190) && (m_pipelines[passId] != nullptr);
    }

    // Submit a closed sequence of compute passes in ONE Vulkan submission:
    // waits on timeline semaphore == waitVal (signaled by DX12 head CL),
    // executes all passes with compute barriers, signals timeline semaphore == signalVal (waited by DX12 tail CL).
    bool submitBlock(uint64_t waitVal, uint64_t signalVal, const PassDispatch* passes, size_t count) {
        if (!m_ready.load(std::memory_order_acquire) || !passes || count == 0) return false;
        std::lock_guard<std::mutex> lk(m_submitMtx);

        const int slot = (int)((m_cmdCursor++) % CMD_SLOTS);
        const uint64_t prevVal = m_cmdDoneVal[slot];
        if (prevVal > 0ULL && m_dxFence && m_dxFence->GetCompletedValue() < prevVal) {
            // Only blocks if 8 full frames behind (zero stall in steady state)
            HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
            if (ev) {
                if (SUCCEEDED(m_dxFence->SetEventOnCompletion(prevVal, ev))) {
                    WaitForSingleObject(ev, 500);
                }
                CloseHandle(ev);
            }
        }

        VkCommandBuffer cb = m_cmdBufs[slot];
        m_vkResetCmdPool(m_dev, m_cmdPools[slot], 0u);
        VkCommandBufferBeginInfo cbbi{VK_STYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, 0x01u /*ONE_TIME_SUBMIT*/, nullptr};
        if (m_vkBeginCmdBuf(cb, &cbbi) != VK_OK) return false;

        // Acquire visibility of DX12 writes into ScratchBuffer & InitializerBuffer
        VkMemoryBarrier mb{VK_STYPE_MEMORY_BARRIER, nullptr, 0x00000040u /*SHADER_WRITE*/ | 0x00001000u /*TRANSFER_WRITE*/,
                           0x00000020u /*SHADER_READ*/ | 0x00000040u /*SHADER_WRITE*/};
        m_vkCmdPipeBarrier(cb, 0x00002000u /*BOTTOM_OF_PIPE*/, 0x00000800u /*COMPUTE_SHADER*/, 0u, 1u, &mb, 0u, nullptr, 0u, nullptr);

        m_vkCmdBindDescSets(cb, 1u /*COMPUTE*/, m_pipeLayout, 0u, 1u, &m_descSet, 0u, nullptr);

        VkMemoryBarrier stepMb{VK_STYPE_MEMORY_BARRIER, nullptr, 0x00000040u /*SHADER_WRITE*/,
                               0x00000020u /*SHADER_READ*/ | 0x00000040u /*SHADER_WRITE*/};
        for (size_t i = 0; i < count; ++i) {
            const auto& p = passes[i];
            VkPipeline pipe = (p.passId >= 0 && p.passId <= 190) ? m_pipelines[p.passId] : nullptr;
            if (!pipe || p.gx == 0 || p.gy == 0 || p.gz == 0) continue;
            m_vkCmdBindPipeline(cb, 1u /*COMPUTE*/, pipe);
            uint32_t pc[4] = { p.tszX, p.tszY, 0u, 0u };
            m_vkCmdPushConstants(cb, m_pipeLayout, 0x20u /*COMPUTE*/, 0u, 16u, pc);
            m_vkCmdDispatch(cb, p.gx, p.gy, p.gz);
            if (i + 1 < count) {
                m_vkCmdPipeBarrier(cb, 0x00000800u /*COMPUTE*/, 0x00000800u /*COMPUTE*/, 0u, 1u, &stepMb, 0u, nullptr, 0u, nullptr);
            }
        }

        // Release ScratchBuffer writes for DX12 tail CL
        m_vkCmdPipeBarrier(cb, 0x00000800u /*COMPUTE*/, 0x00002000u /*BOTTOM_OF_PIPE*/, 0u, 1u, &stepMb, 0u, nullptr, 0u, nullptr);

        if (m_vkEndCmdBuf(cb) != VK_OK) return false;

        VkTimelineSemaphoreSubmitInfo tsi{};
        tsi.sType = VK_STYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        tsi.waitSemaphoreValueCount = 1u;
        tsi.pWaitSemaphoreValues = &waitVal;
        tsi.signalSemaphoreValueCount = 1u;
        tsi.pSignalSemaphoreValues = &signalVal;

        VkFlags waitStage = 0x00000800u /*VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT*/;
        VkSubmitInfo si{};
        si.sType = VK_STYPE_SUBMIT_INFO;
        si.pNext = &tsi;
        si.waitSemaphoreCount = 1u;
        si.pWaitSemaphores = &m_vkSem;
        si.pWaitDstStageMask = &waitStage;
        si.commandBufferCount = 1u;
        si.pCommandBuffers = &cb;
        si.signalSemaphoreCount = 1u;
        si.pSignalSemaphores = &m_vkSem;

        VkResult sr = m_vkQueueSubmit(m_queue, 1u, &si, nullptr);
        if (sr != VK_OK) {
            logErr("vkQueueSubmit failed (%d)", sr);
            return false;
        }
        m_cmdDoneVal[slot] = signalVal;
        return true;
    }

    void shutdown() {
        std::lock_guard<std::mutex> lk(m_mtx);
        shutdownLocked();
    }

private:
    void logErr(const char* fmt, ...) {
        if (!m_log) return;
        char buf[384];
        va_list ap; va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        m_log("[RDNA-MLFG] INTEL-XMX ERROR: %s\n", buf);
    }

    bool resolveDeviceProcs() {
        #define LOAD_VK_DEV(field, name) do { field = reinterpret_cast<decltype(field)>(m_vkGetDevProc(m_dev, name)); if (!field) return false; } while(0)
        LOAD_VK_DEV(m_vkDestroyDev,          "vkDestroyDevice");
        LOAD_VK_DEV(m_vkDevWaitIdle,         "vkDeviceWaitIdle");
        LOAD_VK_DEV(m_vkGetDeviceQueue,      "vkGetDeviceQueue");
        LOAD_VK_DEV(m_vkCreateBuffer,        "vkCreateBuffer");
        LOAD_VK_DEV(m_vkDestroyBuffer,       "vkDestroyBuffer");
        LOAD_VK_DEV(m_vkGetBufMemReqs,       "vkGetBufferMemoryRequirements");
        LOAD_VK_DEV(m_vkGetWin32MemProps,    "vkGetMemoryWin32HandlePropertiesKHR");
        LOAD_VK_DEV(m_vkAllocMemory,         "vkAllocateMemory");
        LOAD_VK_DEV(m_vkFreeMemory,          "vkFreeMemory");
        LOAD_VK_DEV(m_vkBindBufferMemory,    "vkBindBufferMemory");
        LOAD_VK_DEV(m_vkCreateSemaphore,     "vkCreateSemaphore");
        LOAD_VK_DEV(m_vkDestroySemaphore,    "vkDestroySemaphore");
        LOAD_VK_DEV(m_vkImportSemWin32,      "vkImportSemaphoreWin32HandleKHR");
        LOAD_VK_DEV(m_vkCreateShaderMod,     "vkCreateShaderModule");
        LOAD_VK_DEV(m_vkDestroyShaderMod,    "vkDestroyShaderModule");
        LOAD_VK_DEV(m_vkCreateDescSetLayout, "vkCreateDescriptorSetLayout");
        LOAD_VK_DEV(m_vkDestroyDescSetLayout,"vkDestroyDescriptorSetLayout");
        LOAD_VK_DEV(m_vkCreatePipeLayout,    "vkCreatePipelineLayout");
        LOAD_VK_DEV(m_vkDestroyPipeLayout,   "vkDestroyPipelineLayout");
        LOAD_VK_DEV(m_vkCreateComputePipes,  "vkCreateComputePipelines");
        LOAD_VK_DEV(m_vkDestroyPipeline,     "vkDestroyPipeline");
        LOAD_VK_DEV(m_vkCreateDescPool,      "vkCreateDescriptorPool");
        LOAD_VK_DEV(m_vkDestroyDescPool,     "vkDestroyDescriptorPool");
        LOAD_VK_DEV(m_vkAllocDescSets,       "vkAllocateDescriptorSets");
        LOAD_VK_DEV(m_vkUpdateDescSets,      "vkUpdateDescriptorSets");
        LOAD_VK_DEV(m_vkCreateCmdPool,       "vkCreateCommandPool");
        LOAD_VK_DEV(m_vkDestroyCmdPool,      "vkDestroyCommandPool");
        LOAD_VK_DEV(m_vkResetCmdPool,        "vkResetCommandPool");
        LOAD_VK_DEV(m_vkAllocCmdBufs,        "vkAllocateCommandBuffers");
        LOAD_VK_DEV(m_vkBeginCmdBuf,         "vkBeginCommandBuffer");
        LOAD_VK_DEV(m_vkEndCmdBuf,           "vkEndCommandBuffer");
        LOAD_VK_DEV(m_vkCmdBindPipeline,     "vkCmdBindPipeline");
        LOAD_VK_DEV(m_vkCmdBindDescSets,     "vkCmdBindDescriptorSets");
        LOAD_VK_DEV(m_vkCmdPushConstants,    "vkCmdPushConstants");
        LOAD_VK_DEV(m_vkCmdDispatch,         "vkCmdDispatch");
        LOAD_VK_DEV(m_vkCmdPipeBarrier,      "vkCmdPipelineBarrier");
        LOAD_VK_DEV(m_vkQueueSubmit,         "vkQueueSubmit");
        #undef LOAD_VK_DEV
        return true;
    }

    bool importDx12Buffer(ID3D12Device* d3dDev, ID3D12Resource* dxRes, uint64_t byteSize, VkBuffer& outBuf, VkDeviceMemory& outMem) {
        D3D12_RESOURCE_DESC rd = dxRes->GetDesc();
        D3D12_RESOURCE_ALLOCATION_INFO rai = d3dDev->GetResourceAllocationInfo(0, 1, &rd);
        HANDLE hRes = nullptr;
        HRESULT hr = d3dDev->CreateSharedHandle(dxRes, nullptr, GENERIC_ALL, nullptr, &hRes);
        if (FAILED(hr) || !hRes) {
            logErr("CreateSharedHandle(buffer %llu B) failed hr=0x%08lX", (unsigned long long)byteSize, hr);
            return false;
        }
        constexpr uint32_t kHandleType = 0x40u; // VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT
        VkExternalMemoryBufferCreateInfo emb{VK_STYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, kHandleType};
        VkBufferCreateInfo bci{
            VK_STYPE_BUFFER_CREATE_INFO, &emb, 0u, byteSize,
            0x20u /*STORAGE_BUFFER*/ | 0x01u /*TRANSFER_SRC*/ | 0x02u /*TRANSFER_DST*/,
            0u /*EXCLUSIVE*/, 0u, nullptr
        };
        VkResult br = m_vkCreateBuffer(m_dev, &bci, nullptr, &outBuf);
        if (br != VK_OK || !outBuf) {
            CloseHandle(hRes);
            return false;
        }
        VkMemoryRequirements mreq{};
        m_vkGetBufMemReqs(m_dev, outBuf, &mreq);
        VkMemoryWin32HandlePropertiesKHR wprops{VK_STYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR, nullptr, 0u};
        VkResult wr = m_vkGetWin32MemProps(m_dev, kHandleType, hRes, &wprops);
        uint32_t comb = mreq.memoryTypeBits & wprops.memoryTypeBits;
        uint32_t mtIdx = 0;
        while (mtIdx < 32u && !(comb & (1u << mtIdx))) ++mtIdx;
        if (wr != VK_OK || mtIdx >= 32u) {
            CloseHandle(hRes);
            m_vkDestroyBuffer(m_dev, outBuf, nullptr);
            outBuf = nullptr;
            return false;
        }
        VkMemoryDedicatedAllocateInfo dai{VK_STYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, nullptr, outBuf};
        VkImportMemoryWin32HandleInfoKHR imp{VK_STYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dai, kHandleType, hRes, nullptr};
        VkDeviceSize allocSz = (rai.SizeInBytes > mreq.size) ? rai.SizeInBytes : mreq.size;
        VkMemoryAllocateInfo mai{VK_STYPE_MEMORY_ALLOCATE_INFO, &imp, allocSz, mtIdx};
        VkResult ar = m_vkAllocMemory(m_dev, &mai, nullptr, &outMem);
        CloseHandle(hRes);
        if (ar != VK_OK || !outMem) {
            m_vkDestroyBuffer(m_dev, outBuf, nullptr);
            outBuf = nullptr;
            return false;
        }
        VkResult bindr = m_vkBindBufferMemory(m_dev, outBuf, outMem, 0ULL);
        if (bindr != VK_OK) {
            m_vkFreeMemory(m_dev, outMem, nullptr); outMem = nullptr;
            m_vkDestroyBuffer(m_dev, outBuf, nullptr); outBuf = nullptr;
            return false;
        }
        return true;
    }

    VkPipeline createComputePipeline(const uint8_t* spirvBytes, size_t byteLen, bool isCoopMat) {
        VkShaderModuleCreateInfo smci{
            VK_STYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0u,
            byteLen, reinterpret_cast<const uint32_t*>(spirvBytes)
        };
        VkShaderModule mod = nullptr;
        if (m_vkCreateShaderMod(m_dev, &smci, nullptr, &mod) != VK_OK || !mod) return nullptr;

        uint32_t specLocalX = isCoopMat ? m_probe.subgroupSize : 32u;
        VkSpecializationMapEntry specEnt{0u, 0u, sizeof(uint32_t)};
        VkSpecializationInfo specInfo{1u, &specEnt, sizeof(uint32_t), &specLocalX};

        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo reqSg{
            VK_STYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE, nullptr, m_probe.subgroupSize
        };
        VkPipelineShaderStageCreateInfo stg{};
        stg.sType = VK_STYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stg.stage = 0x20u; // VK_SHADER_STAGE_COMPUTE_BIT
        stg.module = mod;
        stg.pName = "main";
        if (isCoopMat) {
            stg.pSpecializationInfo = &specInfo;
            if (m_probe.useReqSubgroup) {
                stg.pNext = &reqSg;
                stg.flags = 0x02u; // VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT
            }
        }

        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage = stg;
        cpci.layout = m_pipeLayout;

        VkPipeline pipe = nullptr;
        VkResult pr = m_vkCreateComputePipes(m_dev, nullptr, 1u, &cpci, nullptr, &pipe);
        m_vkDestroyShaderMod(m_dev, mod, nullptr);
        if (pr != VK_OK) return nullptr;
        return pipe;
    }

    void shutdownLocked() {
        m_ready.store(false, std::memory_order_release);
        if (m_dev && m_vkDevWaitIdle) {
            m_vkDevWaitIdle(m_dev);
        }
        for (int i = 0; i <= 190; ++i) {
            if (m_pipelines[i] && m_vkDestroyPipeline) {
                m_vkDestroyPipeline(m_dev, m_pipelines[i], nullptr);
                m_pipelines[i] = nullptr;
            }
        }
        for (int i = 0; i < CMD_SLOTS; ++i) {
            if (m_cmdPools[i] && m_vkDestroyCmdPool) {
                m_vkDestroyCmdPool(m_dev, m_cmdPools[i], nullptr);
                m_cmdPools[i] = nullptr;
            }
            m_cmdBufs[i] = nullptr;
            m_cmdDoneVal[i] = 0ULL;
        }
        if (m_descPool && m_vkDestroyDescPool) { m_vkDestroyDescPool(m_dev, m_descPool, nullptr); m_descPool = nullptr; }
        m_descSet = nullptr;
        if (m_pipeLayout && m_vkDestroyPipeLayout) { m_vkDestroyPipeLayout(m_dev, m_pipeLayout, nullptr); m_pipeLayout = nullptr; }
        if (m_descLayout && m_vkDestroyDescSetLayout) { m_vkDestroyDescSetLayout(m_dev, m_descLayout, nullptr); m_descLayout = nullptr; }
        if (m_vkSem && m_vkDestroySemaphore) { m_vkDestroySemaphore(m_dev, m_vkSem, nullptr); m_vkSem = nullptr; }
        if (m_dxFence) { m_dxFence->Release(); m_dxFence = nullptr; }
        if (m_scratchBuf && m_vkDestroyBuffer) { m_vkDestroyBuffer(m_dev, m_scratchBuf, nullptr); m_scratchBuf = nullptr; }
        if (m_scratchMem && m_vkFreeMemory) { m_vkFreeMemory(m_dev, m_scratchMem, nullptr); m_scratchMem = nullptr; }
        if (m_initBuf && m_vkDestroyBuffer) { m_vkDestroyBuffer(m_dev, m_initBuf, nullptr); m_initBuf = nullptr; }
        if (m_initMem && m_vkFreeMemory) { m_vkFreeMemory(m_dev, m_initMem, nullptr); m_initMem = nullptr; }
        if (m_dev && m_vkDestroyDev) { m_vkDestroyDev(m_dev, nullptr); m_dev = nullptr; }
        m_queue = nullptr;
        if (m_inst && m_vkDestroyInst) { m_vkDestroyInst(m_inst, nullptr); m_inst = nullptr; }
        // Intentionally keep m_hVk loaded for process lifetime to avoid loader teardown race in games
    }

    std::mutex  m_mtx;
    std::mutex  m_submitMtx;
    std::atomic<bool>     m_ready{false};
    std::atomic<uint64_t> m_fenceSeq{0};
    LogFn       m_log = nullptr;
    ProbeResult m_probe{};

    HMODULE     m_hVk = nullptr;
    VkInstance  m_inst = nullptr;
    VkDevice    m_dev = nullptr;
    VkQueue     m_queue = nullptr;
    uint32_t    m_queueFamily = 0;

    VkBuffer       m_initBuf = nullptr;
    VkDeviceMemory m_initMem = nullptr;
    VkBuffer       m_scratchBuf = nullptr;
    VkDeviceMemory m_scratchMem = nullptr;
    ID3D12Fence*   m_dxFence = nullptr;
    VkSemaphore    m_vkSem = nullptr;

    VkDescriptorSetLayout m_descLayout = nullptr;
    VkPipelineLayout      m_pipeLayout = nullptr;
    VkDescriptorPool      m_descPool = nullptr;
    VkDescriptorSet       m_descSet = nullptr;

    VkCommandPool   m_cmdPools[CMD_SLOTS] = {};
    VkCommandBuffer m_cmdBufs[CMD_SLOTS] = {};
    uint64_t        m_cmdDoneVal[CMD_SLOTS] = {};
    uint32_t        m_cmdCursor = 0;
    VkPipeline      m_pipelines[191] = {};

    PFN_vkGetInstanceProcAddr m_vkGetInstProc = nullptr;
    PFN_vkGetDeviceProcAddr   m_vkGetDevProc  = nullptr;
    void     (WINAPI *m_vkDestroyInst)(VkInstance, const void*) = nullptr;
    void     (WINAPI *m_vkDestroyDev)(VkDevice, const void*) = nullptr;
    VkResult (WINAPI *m_vkDevWaitIdle)(VkDevice) = nullptr;
    void     (WINAPI *m_vkGetDeviceQueue)(VkDevice, uint32_t, uint32_t, VkQueue*) = nullptr;
    VkResult (WINAPI *m_vkCreateBuffer)(VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*) = nullptr;
    void     (WINAPI *m_vkDestroyBuffer)(VkDevice, VkBuffer, const void*) = nullptr;
    void     (WINAPI *m_vkGetBufMemReqs)(VkDevice, VkBuffer, VkMemoryRequirements*) = nullptr;
    VkResult (WINAPI *m_vkGetWin32MemProps)(VkDevice, uint32_t, HANDLE, VkMemoryWin32HandlePropertiesKHR*) = nullptr;
    VkResult (WINAPI *m_vkAllocMemory)(VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*) = nullptr;
    void     (WINAPI *m_vkFreeMemory)(VkDevice, VkDeviceMemory, const void*) = nullptr;
    VkResult (WINAPI *m_vkBindBufferMemory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) = nullptr;
    VkResult (WINAPI *m_vkCreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*) = nullptr;
    void     (WINAPI *m_vkDestroySemaphore)(VkDevice, VkSemaphore, const void*) = nullptr;
    VkResult (WINAPI *m_vkImportSemWin32)(VkDevice, const VkImportSemaphoreWin32HandleInfoKHR*) = nullptr;
    VkResult (WINAPI *m_vkCreateShaderMod)(VkDevice, const VkShaderModuleCreateInfo*, const void*, VkShaderModule*) = nullptr;
    void     (WINAPI *m_vkDestroyShaderMod)(VkDevice, VkShaderModule, const void*) = nullptr;
    VkResult (WINAPI *m_vkCreateDescSetLayout)(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const void*, VkDescriptorSetLayout*) = nullptr;
    void     (WINAPI *m_vkDestroyDescSetLayout)(VkDevice, VkDescriptorSetLayout, const void*) = nullptr;
    VkResult (WINAPI *m_vkCreatePipeLayout)(VkDevice, const VkPipelineLayoutCreateInfo*, const void*, VkPipelineLayout*) = nullptr;
    void     (WINAPI *m_vkDestroyPipeLayout)(VkDevice, VkPipelineLayout, const void*) = nullptr;
    VkResult (WINAPI *m_vkCreateComputePipes)(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const void*, VkPipeline*) = nullptr;
    void     (WINAPI *m_vkDestroyPipeline)(VkDevice, VkPipeline, const void*) = nullptr;
    VkResult (WINAPI *m_vkCreateDescPool)(VkDevice, const VkDescriptorPoolCreateInfo*, const void*, VkDescriptorPool*) = nullptr;
    void     (WINAPI *m_vkDestroyDescPool)(VkDevice, VkDescriptorPool, const void*) = nullptr;
    VkResult (WINAPI *m_vkAllocDescSets)(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet*) = nullptr;
    void     (WINAPI *m_vkUpdateDescSets)(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const void*) = nullptr;
    VkResult (WINAPI *m_vkCreateCmdPool)(VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*) = nullptr;
    void     (WINAPI *m_vkDestroyCmdPool)(VkDevice, VkCommandPool, const void*) = nullptr;
    VkResult (WINAPI *m_vkResetCmdPool)(VkDevice, VkCommandPool, VkFlags) = nullptr;
    VkResult (WINAPI *m_vkAllocCmdBufs)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*) = nullptr;
    VkResult (WINAPI *m_vkBeginCmdBuf)(VkCommandBuffer, const VkCommandBufferBeginInfo*) = nullptr;
    VkResult (WINAPI *m_vkEndCmdBuf)(VkCommandBuffer) = nullptr;
    void     (WINAPI *m_vkCmdBindPipeline)(VkCommandBuffer, uint32_t, VkPipeline) = nullptr;
    void     (WINAPI *m_vkCmdBindDescSets)(VkCommandBuffer, uint32_t, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) = nullptr;
    void     (WINAPI *m_vkCmdPushConstants)(VkCommandBuffer, VkPipelineLayout, VkFlags, uint32_t, uint32_t, const void*) = nullptr;
    void     (WINAPI *m_vkCmdDispatch)(VkCommandBuffer, uint32_t, uint32_t, uint32_t) = nullptr;
    void     (WINAPI *m_vkCmdPipeBarrier)(VkCommandBuffer, VkFlags, VkFlags, VkFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const void*, uint32_t, const void*) = nullptr;
    VkResult (WINAPI *m_vkQueueSubmit)(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) = nullptr;
};

} // namespace intel_xmx
