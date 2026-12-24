/* Vulkan renderer for SDL_gpu.

   libvulkan is loaded at run time through SDL, so there is nothing to link against.
   The window target is drawn into an offscreen image that is copied to the swapchain
   on flip: its contents survive the flip, can be read back and use the same format as
   any other image.  Commands are recorded into one command buffer per frame.

   Image targets store their rows in the same order as OpenGL.  The window image is
   stored upright: its viewport, clip rect and matrix are mirrored, so that the GPU
   rasterizes it as the GL drivers do and edge pixels match.
   All images stay in VK_IMAGE_LAYOUT_GENERAL. */

#include "SDL_gpu.h"
#include "SDL_gpu_RendererImpl.h"

#ifndef SDL_GPU_ENABLE_VULKAN

// Dummy implementations
GPU_Renderer* GPU_CreateRenderer_Vulkan(GPU_RendererID request) { (void)request; return NULL; }
void GPU_FreeRenderer_Vulkan(GPU_Renderer* renderer) { (void)renderer; }
void SDLCALL GPU_SetVulkanDeviceRequest(Uint32 api_version, GPU_VulkanDeviceCallback callback, void* userdata) { (void)api_version; (void)callback; (void)userdata; }
GPU_bool SDLCALL GPU_GetVulkanContext(GPU_VulkanContext* context) { if(context != NULL) SDL_memset(context, 0, sizeof(*context)); return GPU_FALSE; }

#else

#include "SDL_vulkan.h"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <string.h>
#include <math.h>
#include "renderer_Vulkan_spirv.h"
#include "renderer_Vulkan_glsl.h"

#define VK_GLOBAL_FUNCTIONS(X) X(vkCreateInstance)

#define VK_INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkDestroySurfaceKHR) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)

#define VK_DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueuePresentKHR) X(vkQueueWaitIdle) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) \
    X(vkUnmapMemory) X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdClearAttachments) \
    X(vkCmdBlitImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdClearColorImage) \
    X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) \
    X(vkCmdDrawIndexed) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdPushConstants) X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateSampler) X(vkDestroySampler)

#define VK_DECLARE(f) static PFN_##f f;
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
VK_GLOBAL_FUNCTIONS(VK_DECLARE)
VK_INSTANCE_FUNCTIONS(VK_DECLARE)
VK_DEVICE_FUNCTIONS(VK_DECLARE)

#define FRAMES_IN_FLIGHT 2
#define MAX_SWAPCHAIN_IMAGES 8
#define TARGET_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define ARENA_CHUNK_SIZE (8 * 1024 * 1024)
#define MAX_BATCH_QUADS 16383
#define MAX_DESCRIPTOR_POOLS 64
#define MAX_TEXTURE_UNITS 16
#define MAX_ATTRIBUTES 16
#define SHADER_POOL_SETS 256      // Descriptor pools of the draws with shaders
#define SHADER_POOL_SAMPLERS 1024
#define SETS_PER_POOL 512
#define FLOATS_PER_VERTEX 9  // x y z, s t, r g b a

// The Vulkan objects of an image
typedef struct VkRes
{
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;         // All mip levels, for sampling
    VkImageView target_view;  // First level, for drawing
    VkFramebuffer framebuffer;
    int w, h;
    Uint32 levels;
} VkRes;

// What GPU_Image::data points to (shared by alias images)
typedef struct VkTex
{
    VkRes res;
    VkDescriptorSet set;
    VkDescriptorPool set_pool;
    int sampler_key;
    int refcount;
    GPU_bool opaque;    // RGB image: alpha is always 1
    GPU_bool external;  // res.image and res.view belong to someone else (GPU_CreateImageUsingTexture)
    Uint64 pending;     // Batch that reads or writes on it: not recorded yet while above vk.drawn
    struct VkTex* prev;
    struct VkTex* next;
} VkTex;

// Memory written by the CPU during a frame: vertices, indices and pixel uploads
typedef struct VkChunk
{
    VkBuffer buffer;
    VkDeviceMemory memory;
    Uint8* map;
    VkDeviceSize size, used;
    struct VkChunk* next;
} VkChunk;

// Objects to destroy once the frame that may be using them has finished
typedef struct VkGarbage
{
    VkRes res;
    VkDescriptorPool set_pool;
    VkDescriptorSet set;
    VkPipeline pipeline;
    VkPipelineLayout layout;
} VkGarbage;

typedef struct VkFrame
{
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;
    VkChunk* chunks;
    VkChunk* chunk;
    VkGarbage* garbage;
    int num_garbage, max_garbage;
    VkDescriptorPool shader_pools[MAX_DESCRIPTOR_POOLS];  // Reset with the frame
    int num_shader_pools, shader_pool;
    int pool_sets, pool_samplers;  // Used in the current one
} VkFrame;

typedef struct VkPipelineKey
{
    int textured, topology, blending, opaque, compact;
    int source_color, dest_color, source_alpha, dest_alpha, color_equation, alpha_equation;
    int program, position_loc, texcoord_loc, color_loc;  // Zero with the default shaders
} VkPipelineKey;
typedef struct VkShader
{
    Uint32 id;
    int stage;  // 0 vertex, 1 fragment
    char* source;
    struct VkShader* next;
} VkShader;
typedef struct VkProgram
{
    Uint32 id;
    Uint32 attached[2];
    GPU_bool too_many;
    VkGlslProgram glsl;
    VkShaderModule modules[2];
    VkDescriptorSetLayout sampler_layout, block_layout;
    VkPipelineLayout layout;  // Null until linked
    int num_samplers;
    Uint8* data;              // Contents of the uniform block
    int* units;               // Texture unit of each sampler, by uniform index
    int screen_offset;        // Of bgd_Screen in the block, or -1
    struct VkProgram* next;
} VkProgram;

// Shapes waiting to be drawn, with the names that renderer_shapes_GL_common.inl uses
typedef struct GPU_CONTEXT_DATA
{
    float* blit_buffer;
    unsigned short blit_buffer_num_vertices;
    unsigned short blit_buffer_max_num_vertices;
    unsigned short* index_buffer;
    unsigned int index_buffer_num_vertices;
    unsigned int index_buffer_max_num_vertices;
    GPU_Target* target;
    VkPipeline pipeline;
    GPU_Rect viewport;
} GPU_CONTEXT_DATA;

typedef struct VkContextData
{
    GPU_CONTEXT_DATA shapes;  // First: the shape code casts the context data to it
    SDL_Window* window;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkImage images[MAX_SWAPCHAIN_IMAGES];
    VkSemaphore rendered[MAX_SWAPCHAIN_IMAGES];
    Uint32 num_images;
    VkExtent2D extent;
    VkTex screen;
} VkContextData;

static struct
{
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceMemoryProperties memory;
    VkDevice device;
    VkQueue queue;
    Uint32 queue_family;
    Uint32 api_version;  // Of the instance and the device
    GPU_bool request_accepted;  // The device has what the request callback added
    VkRenderPass pass;
    VkFrame frames[FRAMES_IN_FLIGHT];
    int frame;
    GPU_bool recording;
    VkTex* pass_tex;  // Image of the open render pass, or NULL
    VkTex* textures;  // Live textures, to destroy the ones never freed

    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkShaderModule vertex, textured, untextured;
    VkDescriptorPool pools[MAX_DESCRIPTOR_POOLS];
    int pool_used[MAX_DESCRIPTOR_POOLS];
    int num_pools;
    VkSampler samplers[4][3][3];
    VkPipelineKey* keys;
    VkPipeline* pipelines;
    int num_pipelines, last_pipeline;
    VkBuffer quad_indices;
    VkDeviceMemory quad_indices_memory;

    GPU_CONTEXT_DATA* shapes;  // The one with pending shapes, if any
    GPU_Target* shape_target;

    VkShader* shaders;
    VkProgram* programs;
    VkProgram* program;  // Active one, or NULL for the default shaders
    Uint32 last_id;
    char shader_message[1024];
    GPU_Image* units[MAX_TEXTURE_UNITS];
    Uint32 attributes[MAX_ATTRIBUTES][4];  // Constant values of the other inputs
    VkTex* black;                          // What an empty texture unit gives
    VkDeviceSize uniform_alignment;

    // Consecutive quads with the same state, not yet recorded
    struct
    {
        GPU_Target* target;  // NULL when there is nothing pending
        VkPipeline pipeline;
        VkDescriptorSet set;
        GPU_Rect viewport;
        VkBuffer buffer;
        VkDeviceSize offset;
        Uint32 quads;
        GPU_Image* image;
    } batch;
    Uint64 drawn;  // Batches recorded so far
    SDL_bool loaded_library;
} vk;

// What GPU_SetVulkanDeviceRequest() asked for: nothing by default
static Uint32 request_version;
static GPU_VulkanDeviceCallback request_callback;
static void* request_userdata;

static GPU_bool vk_check(VkResult result, const char* what)
{
    if(result >= 0)
        return GPU_TRUE;
    GPU_PushErrorCode("Vulkan", GPU_ERROR_BACKEND_ERROR, "%s failed (VkResult %d).", what, (int)result);
    return GPU_FALSE;
}


/* ---------------------------------------------------------------- instance and device */

static GPU_bool load_instance_functions(void)
{
    #define VK_LOAD(f) f = (PFN_##f)vkGetInstanceProcAddr(vk.instance, #f); if(f == NULL) return GPU_FALSE;
    VK_INSTANCE_FUNCTIONS(VK_LOAD)
    #undef VK_LOAD
    return GPU_TRUE;
}

static GPU_bool create_instance(SDL_Window* window)
{
    const char* extensions[16];
    unsigned int count = 16;
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    VkInstanceCreateInfo info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };

    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    if(vkGetInstanceProcAddr == NULL)
        return GPU_FALSE;
    vkCreateInstance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    if(vkCreateInstance == NULL || !SDL_Vulkan_GetInstanceExtensions(window, &count, extensions))
    {
        GPU_PushErrorCode("Vulkan", GPU_ERROR_BACKEND_ERROR, "No Vulkan instance extensions: %s", SDL_GetError());
        return GPU_FALSE;
    }

    vk.api_version = VK_API_VERSION_1_0;
    if(request_version > VK_API_VERSION_1_0)
    {
        PFN_vkEnumerateInstanceVersion enumerate_version = (PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
        Uint32 loader = VK_API_VERSION_1_0;
        if(enumerate_version == NULL || enumerate_version(&loader) != VK_SUCCESS)
            loader = VK_API_VERSION_1_0;
        vk.api_version = SDL_min(request_version, loader);
    }
    app.apiVersion = vk.api_version;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = count;
    info.ppEnabledExtensionNames = extensions;
    return vk_check(vkCreateInstance(&info, NULL, &vk.instance), "vkCreateInstance") && load_instance_functions();
}

static GPU_bool has_swapchain_extension(VkPhysicalDevice device)
{
    Uint32 i, count = 0;
    VkExtensionProperties* list;
    GPU_bool found = GPU_FALSE;

    vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL);
    list = (VkExtensionProperties*)SDL_malloc(sizeof(*list) * (count + 1));
    vkEnumerateDeviceExtensionProperties(device, NULL, &count, list);
    for(i = 0; i < count; i++)
        found |= (strcmp(list[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0);
    SDL_free(list);
    return found;
}

// Picks a device that can draw and present to the surface, preferring a discrete GPU
static GPU_bool create_device(VkSurfaceKHR surface)
{
    VkPhysicalDevice devices[16];
    Uint32 i, q, count = 16;
    int best = 0;
    const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    VkDeviceCreateInfo info = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };

    if(vkEnumeratePhysicalDevices(vk.instance, &count, devices) < 0)
        return GPU_FALSE;
    for(i = 0; i < count; i++)
    {
        VkQueueFamilyProperties families[16];
        VkPhysicalDeviceProperties props;
        Uint32 num_families = 16;
        int score;

        if(!has_swapchain_extension(devices[i]))
            continue;
        vkGetPhysicalDeviceProperties(devices[i], &props);
        score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 :
                props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if(score <= best)
            continue;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &num_families, families);
        for(q = 0; q < num_families; q++)
        {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], q, surface, &present);
            if(present && (families[q].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            {
                best = score;
                vk.physical = devices[i];
                vk.queue_family = q;
                break;
            }
        }
    }
    if(best == 0)
    {
        GPU_PushErrorCode("Vulkan", GPU_ERROR_BACKEND_ERROR, "No device can draw to this window.");
        return GPU_FALSE;
    }

    {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(vk.physical, &props);
        vk.uniform_alignment = SDL_max(props.limits.minUniformBufferOffsetAlignment, (VkDeviceSize)1);
        vk.api_version = SDL_min(vk.api_version, props.apiVersion);
    }

    queue.queueFamilyIndex = vk.queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    vk.device = VK_NULL_HANDLE;
    vk.request_accepted = GPU_FALSE;
    if(request_callback != NULL)
    {
        // What a module asks for; if the device refuses it, the usual one below
        VkDeviceCreateInfo asked = info;
        GPU_VulkanContext context;
        SDL_memset(&context, 0, sizeof(context));
        context.instance = vk.instance;
        context.physical_device = vk.physical;
        context.queue_family = vk.queue_family;
        context.api_version = vk.api_version;
        context.get_instance_proc_addr = (void (*(SDLCALL *)(void*, const char*))(void))vkGetInstanceProcAddr;
        request_callback(&context, &asked, request_userdata);
        vk.request_accepted = (vkCreateDevice(vk.physical, &asked, NULL, &vk.device) == VK_SUCCESS);
        if(!vk.request_accepted)
        {
            GPU_LogWarning("Vulkan: the device does not accept the requested extensions or features, it is created without them.\n");
            vk.device = VK_NULL_HANDLE;
        }
    }
    if(vk.device == VK_NULL_HANDLE && !vk_check(vkCreateDevice(vk.physical, &info, NULL, &vk.device), "vkCreateDevice"))
        return GPU_FALSE;

    #define VK_LOAD(f) f = (PFN_##f)vkGetDeviceProcAddr(vk.device, #f); if(f == NULL) return GPU_FALSE;
    VK_DEVICE_FUNCTIONS(VK_LOAD)
    #undef VK_LOAD
    vkGetDeviceQueue(vk.device, vk.queue_family, 0, &vk.queue);
    vkGetPhysicalDeviceMemoryProperties(vk.physical, &vk.memory);
    return GPU_TRUE;
}

static GPU_bool create_frames(void)
{
    int i;
    for(i = 0; i < FRAMES_IN_FLIGHT; i++)
    {
        VkFrame* f = &vk.frames[i];
        VkCommandPoolCreateInfo pool = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        VkCommandBufferAllocateInfo cmd = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        VkFenceCreateInfo fence = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };

        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = vk.queue_family;
        if(!vk_check(vkCreateCommandPool(vk.device, &pool, NULL, &f->pool), "vkCreateCommandPool"))
            return GPU_FALSE;
        cmd.commandPool = f->pool;
        cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmd.commandBufferCount = 1;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if(!vk_check(vkAllocateCommandBuffers(vk.device, &cmd, &f->cmd), "vkAllocateCommandBuffers")
           || !vk_check(vkCreateFence(vk.device, &fence, NULL, &f->fence), "vkCreateFence")
           || !vk_check(vkCreateSemaphore(vk.device, &semaphore, NULL, &f->acquired), "vkCreateSemaphore"))
            return GPU_FALSE;
    }
    return GPU_TRUE;
}

static GPU_bool create_render_pass(void)
{
    VkAttachmentDescription color = { 0 };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_GENERAL };
    VkSubpassDescription subpass = { 0 };
    VkRenderPassCreateInfo info = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };

    color.format = TARGET_FORMAT;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = color.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    info.attachmentCount = 1;
    info.pAttachments = &color;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    return vk_check(vkCreateRenderPass(vk.device, &info, NULL, &vk.pass), "vkCreateRenderPass");
}



static void flush_batch(void);
static void flush_shapes(void);
static VkTex* target_tex(GPU_Target* target);
static VkRect2D clip_area(GPU_Renderer* renderer, GPU_Target* target, const VkTex* tex);
static void SDLCALL vk_FreeTarget(GPU_Renderer* renderer, GPU_Target* target);

#include "renderer_Vulkan_images.inl"
static void flush_batch(void);
#include "renderer_Vulkan_draw.inl"
#include "renderer_Vulkan_shapes.inl"
#include "renderer_Vulkan_shaders.inl"

static void destroy_device(void)
{
    int i;
    if(vk.device != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(vk.device);
        while(vk.textures != NULL)  // Images the application did not free
        {
            VkTex* tex = vk.textures;
            vk.textures = tex->next;
            if(!tex->external)
                destroy_resources(&tex->res);
            SDL_free(tex);
        }
        for(i = 0; i < FRAMES_IN_FLIGHT; i++)
        {
            VkChunk* chunk = vk.frames[i].chunks;
            collect_garbage(&vk.frames[i]);
            SDL_free(vk.frames[i].garbage);
            while(chunk != NULL)
            {
                VkChunk* next = chunk->next;
                vkDestroyBuffer(vk.device, chunk->buffer, NULL);
                vkFreeMemory(vk.device, chunk->memory, NULL);
                SDL_free(chunk);
                chunk = next;
            }
            vkDestroySemaphore(vk.device, vk.frames[i].acquired, NULL);
            vkDestroyFence(vk.device, vk.frames[i].fence, NULL);
            vkDestroyCommandPool(vk.device, vk.frames[i].pool, NULL);
        }
        destroy_draw_resources();
        vkDestroyRenderPass(vk.device, vk.pass, NULL);
        vkDestroyDevice(vk.device, NULL);
    }
    if(vk.instance != VK_NULL_HANDLE)
        vkDestroyInstance(vk.instance, NULL);
    if(vk.loaded_library)
        SDL_Vulkan_UnloadLibrary();
    memset(&vk, 0, sizeof(vk));
}

/* ---------------------------------------------------------------- swapchain */

static VkPresentModeKHR choose_present_mode(VkSurfaceKHR surface, GPU_InitFlagEnum flags)
{
    VkPresentModeKHR modes[16];
    Uint32 i, count = 16;
    VkPresentModeKHR wanted[2];
    int w;

    // Same defaults as the OpenGL renderers: late swap vsync if available
    if(flags & GPU_INIT_DISABLE_VSYNC)
    {
        wanted[0] = VK_PRESENT_MODE_IMMEDIATE_KHR;
        wanted[1] = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    else
    {
        wanted[0] = (flags & GPU_INIT_ENABLE_VSYNC) ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        wanted[1] = VK_PRESENT_MODE_FIFO_KHR;
    }
    vkGetPhysicalDeviceSurfacePresentModesKHR(vk.physical, surface, &count, modes);
    for(w = 0; w < 2; w++)
    {
        for(i = 0; i < count; i++)
        {
            if(modes[i] == wanted[w])
                return modes[i];
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;  // Always available
}

static void destroy_swapchain(VkContextData* cdata)
{
    Uint32 i;
    for(i = 0; i < cdata->num_images; i++)
    {
        vkDestroySemaphore(vk.device, cdata->rendered[i], NULL);
        cdata->rendered[i] = VK_NULL_HANDLE;
    }
    cdata->num_images = 0;
    vkDestroySwapchainKHR(vk.device, cdata->swapchain, NULL);
    cdata->swapchain = VK_NULL_HANDLE;
}

// Android destroys the native window when the app goes to the background: the surface has to be made again
static void drop_surface(VkContextData* cdata)
{
    vkDeviceWaitIdle(vk.device);
    destroy_swapchain(cdata);
    vkDestroySurfaceKHR(vk.instance, cdata->surface, NULL);
    cdata->surface = VK_NULL_HANDLE;
}

// Leaves the swapchain empty (and returns true) while the window has no area
static GPU_bool create_swapchain(VkContextData* cdata, GPU_InitFlagEnum flags)
{
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR formats[64];
    Uint32 i, num_formats = 64;
    VkSwapchainCreateInfoKHR info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    int w, h;

    vkDeviceWaitIdle(vk.device);
    destroy_swapchain(cdata);
    if(cdata->surface == VK_NULL_HANDLE && !SDL_Vulkan_CreateSurface(cdata->window, vk.instance, &cdata->surface))
    {
        cdata->surface = VK_NULL_HANDLE;
        return GPU_FALSE;
    }
    if(!vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, cdata->surface, &caps), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
        return GPU_FALSE;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk.physical, cdata->surface, &num_formats, formats);
    if(num_formats == 0 || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    {
        GPU_PushErrorCode("Vulkan", GPU_ERROR_BACKEND_ERROR, "The window surface cannot be used as a copy destination.");
        return GPU_FALSE;
    }

    SDL_Vulkan_GetDrawableSize(cdata->window, &w, &h);
    info.imageExtent = caps.currentExtent;
    if(caps.currentExtent.width == 0xFFFFFFFF)
    {
        info.imageExtent.width = SDL_clamp((Uint32)w, caps.minImageExtent.width, caps.maxImageExtent.width);
        info.imageExtent.height = SDL_clamp((Uint32)h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if(info.imageExtent.width == 0 || info.imageExtent.height == 0)
        return GPU_TRUE;

    info.surface = cdata->surface;
    info.imageFormat = formats[0].format;
    info.imageColorSpace = formats[0].colorSpace;
    for(i = 0; i < num_formats; i++)
    {
        // A UNORM format: colors reach the screen unchanged, as with OpenGL
        if(formats[i].format == VK_FORMAT_B8G8R8A8_UNORM || formats[i].format == VK_FORMAT_R8G8B8A8_UNORM)
        {
            info.imageFormat = formats[i].format;
            info.imageColorSpace = formats[i].colorSpace;
            break;
        }
    }
    info.minImageCount = caps.minImageCount + 1;
    if(caps.maxImageCount != 0 && info.minImageCount > caps.maxImageCount)
        info.minImageCount = caps.maxImageCount;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    // We do not rotate what we draw: ask the compositor to do it (Android in landscape reports a 90 degree transform)
    info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
                        ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    info.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                        ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    info.presentMode = choose_present_mode(cdata->surface, flags);
    info.clipped = VK_TRUE;
    if(!vk_check(vkCreateSwapchainKHR(vk.device, &info, NULL, &cdata->swapchain), "vkCreateSwapchainKHR"))
        return GPU_FALSE;

    cdata->extent = info.imageExtent;
    cdata->num_images = MAX_SWAPCHAIN_IMAGES;
    if(!vk_check(vkGetSwapchainImagesKHR(vk.device, cdata->swapchain, &cdata->num_images, cdata->images), "vkGetSwapchainImagesKHR"))
        return GPU_FALSE;
    for(i = 0; i < cdata->num_images; i++)
    {
        if(!vk_check(vkCreateSemaphore(vk.device, &semaphore, NULL, &cdata->rendered[i]), "vkCreateSemaphore"))
            return GPU_FALSE;
    }
    return GPU_TRUE;
}


// The swapchain reads the flags each time it is created
GPU_bool gpu_vulkan_set_swap_interval(GPU_Renderer* renderer, int interval)
{
    GPU_InitFlagEnum flags = renderer->GPU_init_flags & ~(GPU_INIT_ENABLE_VSYNC | GPU_INIT_DISABLE_VSYNC);

    if(interval == 0)
        flags |= GPU_INIT_DISABLE_VSYNC;
    else if(interval == 1)
        flags |= GPU_INIT_ENABLE_VSYNC;
    else if(interval != -1)
        return GPU_FALSE;
    if(flags == renderer->GPU_init_flags)
        return GPU_TRUE;
    renderer->GPU_init_flags = flags;
    flush_batch();
    return create_swapchain((VkContextData*)renderer->current_context_target->context->data, flags);
}

int gpu_vulkan_max_texture_size(void)
{
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk.physical, &props);
    return (int)SDL_min(props.limits.maxImageDimension2D, 32767u);  // Image sizes are 16 bits
}

/* ---------------------------------------------------------------- targets */

// Recreates the screen image when the drawable size changes and updates the sizes of the target
static GPU_bool resize_screen(GPU_Target* target)
{
    GPU_Context* context = target->context;
    VkContextData* cdata = (VkContextData*)context->data;

    SDL_GetWindowSize(cdata->window, &context->window_w, &context->window_h);
    SDL_Vulkan_GetDrawableSize(cdata->window, &context->drawable_w, &context->drawable_h);
    if(context->drawable_w < 1 || context->drawable_h < 1)
        return GPU_TRUE;
    if(context->drawable_w != cdata->screen.res.w || context->drawable_h != cdata->screen.res.h)
    {
        retire_tex_resources(&cdata->screen);
        if(!create_resources(&cdata->screen.res, context->drawable_w, context->drawable_h, 1))
            return GPU_FALSE;
    }
    if(!target->using_virtual_resolution)
    {
        target->w = (Uint16)context->drawable_w;
        target->h = (Uint16)context->drawable_h;
    }
    target->base_w = (Uint16)context->drawable_w;
    target->base_h = (Uint16)context->drawable_h;
    target->viewport = GPU_MakeRect(0, 0, (float)context->drawable_w, (float)context->drawable_h);
    return GPU_TRUE;
}

static VkTex* target_tex(GPU_Target* target)
{
    if(target == NULL)
        return NULL;
    if(target->image != NULL)
        return (VkTex*)target->image->data;
    return target->context != NULL ? &((VkContextData*)target->context->data)->screen : NULL;
}

// The clip rect of the target in pixels of its image
static VkRect2D clip_area(GPU_Renderer* renderer, GPU_Target* target, const VkTex* tex)
{
    VkRect2D area;
    int x0 = 0, y0 = 0, x1 = tex->res.w, y1 = tex->res.h;

    if(target->use_clip_rect)
    {
        int x = (int)target->clip_rect.x, y = (int)target->clip_rect.y;
        int w = (int)target->clip_rect.w, h = (int)target->clip_rect.h;
        if(target->context != NULL)
        {
            GPU_Target* screen = renderer->current_context_target;
            float fx = (float)screen->context->drawable_w / screen->w;
            float fy = (float)screen->context->drawable_h / screen->h;
            float top = renderer->coordinate_mode == 0 ? screen->h - (target->clip_rect.y + target->clip_rect.h) : target->clip_rect.y;
            x = (int)(target->clip_rect.x * fx);
            y = (int)(top * fy);
            w = (int)(target->clip_rect.w * fx);
            h = (int)(target->clip_rect.h * fy);
        }
        x0 = SDL_max(x, 0);
        y0 = SDL_max(y, 0);
        x1 = SDL_min(x + w, tex->res.w);
        y1 = SDL_min(y + h, tex->res.h);
    }
    area.offset.x = x0;
    area.offset.y = y0;
    area.extent.width = SDL_max(x1 - x0, 0);
    area.extent.height = SDL_max(y1 - y0, 0);
    if(target->context != NULL)  // So far in GL rows, counted from the bottom
        area.offset.y = tex->res.h - area.offset.y - (int)area.extent.height;
    return area;
}

// Frees a window target that may be only partly initialized
static void destroy_window_target(GPU_Target* target)
{
    VkContextData* cdata = (VkContextData*)target->context->data;

    GPU_RemoveWindowMappingByTarget(target);
    if(vk.device != VK_NULL_HANDLE)
    {
        flush_batch();
        if(vk.recording)
            submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        vkDeviceWaitIdle(vk.device);
        destroy_swapchain(cdata);
        retire_set(&cdata->screen);
        destroy_resources(&cdata->screen.res);
    }
    if(cdata->surface != VK_NULL_HANDLE)
        vkDestroySurfaceKHR(vk.instance, cdata->surface, NULL);
    GPU_ClearMatrixStack(&target->projection_matrix);
    GPU_ClearMatrixStack(&target->view_matrix);
    GPU_ClearMatrixStack(&target->model_matrix);
    if(vk.shapes == &cdata->shapes)
        vk.shapes = NULL;
    SDL_free(cdata->shapes.blit_buffer);
    SDL_free(cdata->shapes.index_buffer);
    SDL_free(cdata);
    SDL_free(target->context);
    SDL_free(target);
}

static GPU_Target* SDLCALL vk_CreateTargetFromWindow(GPU_Renderer* renderer, Uint32 windowID, GPU_Target* target)
{
    SDL_Window* window = SDL_GetWindowFromID(windowID);
    SDL_Color white = { 255, 255, 255, 255 };
    VkContextData* cdata;

    if(window == NULL || !(SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN))
    {
        GPU_PushErrorCode("GPU_CreateTargetFromWindow", GPU_ERROR_BACKEND_ERROR, "The window was not created with SDL_WINDOW_VULKAN.");
        return NULL;
    }
    if(target != NULL || renderer->current_context_target != NULL)
    {
        GPU_PushErrorCode("GPU_CreateTargetFromWindow", GPU_ERROR_UNSUPPORTED_FUNCTION, "The Vulkan renderer supports only one window for now.");
        return NULL;
    }

    target = (GPU_Target*)SDL_calloc(1, sizeof(GPU_Target));
    target->context = (GPU_Context*)SDL_calloc(1, sizeof(GPU_Context));
    cdata = (VkContextData*)SDL_calloc(1, sizeof(VkContextData));
    target->context->data = cdata;
    target->context->refcount = 1;
    target->context->windowID = windowID;
    target->refcount = 1;
    target->renderer = renderer;
    target->context_target = target;
    cdata->window = window;

    if((vk.instance == VK_NULL_HANDLE && !create_instance(window))
       || !SDL_Vulkan_CreateSurface(window, vk.instance, &cdata->surface)
       || (vk.device == VK_NULL_HANDLE && !(create_device(cdata->surface) && create_frames() && create_render_pass() && create_draw_resources())))
    {
        GPU_PushErrorCode("GPU_CreateTargetFromWindow", GPU_ERROR_BACKEND_ERROR, "Failed to initialize Vulkan: %s", SDL_GetError());
        destroy_window_target(target);
        return NULL;
    }

    GPU_InitMatrixStack(&target->projection_matrix);
    GPU_InitMatrixStack(&target->view_matrix);
    GPU_InitMatrixStack(&target->model_matrix);
    target->matrix_mode = GPU_MODEL;
    target->camera = GPU_GetDefaultCamera();
    target->use_camera = GPU_TRUE;
    target->color = white;
    target->context->line_thickness = 1.0f;
    target->context->shapes_use_blending = GPU_TRUE;
    target->context->shapes_blend_mode = GPU_GetBlendModeFromPreset(GPU_BLEND_NORMAL);

    GPU_AddWindowMapping(target);
    renderer->current_context_target = target;
    if(!resize_screen(target) || !create_swapchain(cdata, renderer->GPU_init_flags))
    {
        renderer->current_context_target = NULL;
        destroy_window_target(target);
        return NULL;
    }
    target->context->stored_window_w = target->context->window_w;
    target->context->stored_window_h = target->context->window_h;
    GPU_ResetProjection(target);
    return target;
}

static GPU_Target* SDLCALL vk_Init(GPU_Renderer* renderer, GPU_RendererID renderer_request, Uint16 w, Uint16 h, GPU_WindowFlagEnum SDL_flags)
{
    SDL_Window* window;
    GPU_Target* target;
    SDL_bool own_window = SDL_FALSE;

    renderer->requested_id = renderer_request;
    renderer->GPU_init_flags = GPU_GetPreInitFlags();
    renderer->enabled_features = GPU_FEATURE_NON_POWER_OF_TWO | GPU_FEATURE_RENDER_TARGETS | GPU_FEATURE_BLEND_EQUATIONS
                               | GPU_FEATURE_BLEND_FUNC_SEPARATE | GPU_FEATURE_BLEND_EQUATIONS_SEPARATE
                               | GPU_FEATURE_WRAP_REPEAT_MIRRORED | GPU_FEATURE_BASIC_SHADERS;

    if(SDL_Vulkan_LoadLibrary(NULL) != 0)
    {
        GPU_PushErrorCode("GPU_Init", GPU_ERROR_BACKEND_ERROR, "Vulkan is not available: %s", SDL_GetError());
        return NULL;
    }
    vk.loaded_library = SDL_TRUE;

    window = SDL_GetWindowFromID(GPU_GetInitWindow());
    if(window == NULL)
    {
        SDL_flags |= SDL_WINDOW_VULKAN;
        if(!(SDL_flags & SDL_WINDOW_HIDDEN))
            SDL_flags |= SDL_WINDOW_SHOWN;
        window = SDL_CreateWindow("", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, SDL_flags);
        if(window == NULL)
        {
            GPU_PushErrorCode("GPU_Init", GPU_ERROR_BACKEND_ERROR, "Window creation failed: %s", SDL_GetError());
            destroy_device();
            return NULL;
        }
        GPU_SetInitWindow(SDL_GetWindowID(window));
        own_window = SDL_TRUE;
    }
    renderer->SDL_init_flags = SDL_flags;

    target = vk_CreateTargetFromWindow(renderer, SDL_GetWindowID(window), NULL);
    if(target == NULL)
    {
        destroy_device();
        // A Vulkan window cannot take a GL context: drop it so that a fallback renderer creates its own
        if(own_window)
        {
            SDL_DestroyWindow(window);
            GPU_SetInitWindow(0);
        }
        return NULL;
    }
    if(!(renderer->GPU_init_flags & GPU_INIT_DISABLE_AUTO_VIRTUAL_RESOLUTION) && w != 0 && h != 0 && (w != target->w || h != target->h))
    {
        target->w = w;
        target->h = h;
        target->using_virtual_resolution = GPU_TRUE;
        GPU_ResetProjection(target);
    }
    return target;
}

static void SDLCALL vk_SetAsCurrent(GPU_Renderer* renderer)
{
    (void)renderer;
}

static void SDLCALL vk_MakeCurrent(GPU_Renderer* renderer, GPU_Target* target, Uint32 windowID)
{
    (void)windowID;
    if(target != NULL && target->context != NULL)
        renderer->current_context_target = target;
}

static void SDLCALL vk_ResetRendererState(GPU_Renderer* renderer)
{
    (void)renderer;  // No state is shared with the application
}

static void SDLCALL vk_FlushBlitBuffer(GPU_Renderer* renderer)
{
    (void)renderer;
    flush_batch();
}

static void SDLCALL vk_FreeTarget(GPU_Renderer* renderer, GPU_Target* target)
{
    if(target == NULL)
        return;
    if(target->refcount > 1)
    {
        target->refcount--;
        return;
    }
    // The window always; the target of an image only if the pending batch draws into it or reads it
    if(target->context != NULL)
        flush_batch();
    else if(target->image != NULL)
        flush_batch_using((VkTex*)target->image->data);
    if(target->context != NULL)
    {
        if(target == renderer->current_context_target)
            renderer->current_context_target = NULL;
        destroy_window_target(target);
        return;
    }
    if(target->image != NULL && target->image->target == target)
        target->image->target = NULL;
    GPU_ClearMatrixStack(&target->projection_matrix);
    GPU_ClearMatrixStack(&target->view_matrix);
    GPU_ClearMatrixStack(&target->model_matrix);
    SDL_free(target);
}

static void SDLCALL vk_Quit(GPU_Renderer* renderer)
{
    vk_FreeTarget(renderer, renderer->current_context_target);
    destroy_device();
}

static GPU_bool SDLCALL vk_SetWindowResolution(GPU_Renderer* renderer, Uint16 w, Uint16 h)
{
    GPU_Target* target = renderer->current_context_target;

    if(target == NULL)
        return GPU_FALSE;
    flush_batch();
    SDL_SetWindowSize(((VkContextData*)target->context->data)->window, w, h);
    target->using_virtual_resolution = GPU_FALSE;
    target->use_clip_rect = GPU_FALSE;
    if(!resize_screen(target))
        return GPU_FALSE;
    GPU_ResetProjection(target);
    return GPU_TRUE;
}

static GPU_bool SDLCALL vk_SetFullscreen(GPU_Renderer* renderer, GPU_bool enable_fullscreen, GPU_bool use_desktop_resolution)
{
    GPU_Target* target = renderer->current_context_target;
    SDL_Window* window = ((VkContextData*)target->context->data)->window;
    GPU_bool was_fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    GPU_bool is_fullscreen = was_fullscreen;
    Uint32 flags = 0;

    if(enable_fullscreen)
        flags = use_desktop_resolution ? SDL_WINDOW_FULLSCREEN_DESKTOP : SDL_WINDOW_FULLSCREEN;
    flush_batch();
    if(SDL_SetWindowFullscreen(window, flags) >= 0)
    {
        is_fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        if(!was_fullscreen && is_fullscreen)
        {
            target->context->stored_window_w = target->context->window_w;
            target->context->stored_window_h = target->context->window_h;
        }
        if(was_fullscreen && !is_fullscreen && target->context->stored_window_w != 0 && target->context->stored_window_h != 0)
            SDL_SetWindowSize(window, target->context->stored_window_w, target->context->stored_window_h);
    }
    if(is_fullscreen != was_fullscreen)
    {
        target->use_clip_rect = GPU_FALSE;
        resize_screen(target);
    }
    return is_fullscreen;
}

static void SDLCALL vk_SetVirtualResolution(GPU_Renderer* renderer, GPU_Target* target, Uint16 w, Uint16 h)
{
    (void)renderer;
    if(target == NULL)
        return;
    flush_batch();
    target->w = w;
    target->h = h;
    target->using_virtual_resolution = GPU_TRUE;
    GPU_ResetProjection(target);
}

static void SDLCALL vk_UnsetVirtualResolution(GPU_Renderer* renderer, GPU_Target* target)
{
    (void)renderer;
    if(target == NULL)
        return;
    flush_batch();
    target->w = target->base_w;
    target->h = target->base_h;
    target->using_virtual_resolution = GPU_FALSE;
    GPU_ResetProjection(target);
}

static GPU_Camera SDLCALL vk_SetCamera(GPU_Renderer* renderer, GPU_Target* target, GPU_Camera* cam)
{
    GPU_Camera old;
    (void)renderer;
    if(target == NULL)
    {
        GPU_PushErrorCode("GPU_SetCamera", GPU_ERROR_NULL_ARGUMENT, "target");
        return GPU_GetDefaultCamera();
    }
    flush_batch();
    old = target->camera;
    target->camera = cam != NULL ? *cam : GPU_GetDefaultCamera();
    return old;
}

static GPU_Rect SDLCALL vk_SetClip(GPU_Renderer* renderer, GPU_Target* target, Sint16 x, Sint16 y, Uint16 w, Uint16 h)
{
    GPU_Rect old = { 0, 0, 0, 0 };
    (void)renderer;
    if(target == NULL)
        return old;
    flush_batch();
    target->use_clip_rect = GPU_TRUE;
    old = target->clip_rect;
    target->clip_rect = GPU_MakeRect(x, y, w, h);
    return old;
}

static void SDLCALL vk_UnsetClip(GPU_Renderer* renderer, GPU_Target* target)
{
    (void)renderer;
    flush_batch();
    if(target != NULL)
        target->use_clip_rect = GPU_FALSE;
}

static void SDLCALL vk_ClearRGBA(GPU_Renderer* renderer, GPU_Target* target, Uint8 r, Uint8 g, Uint8 b, Uint8 a)
{
    VkTex* tex = target_tex(target);
    VkClearAttachment clear = { VK_IMAGE_ASPECT_COLOR_BIT, 0, { { { r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f } } } };
    VkClearRect rect = { { { 0, 0 }, { 0, 0 } }, 0, 1 };

    if(tex == NULL || tex->res.image == VK_NULL_HANDLE)
        return;
    if(tex->opaque)
        clear.clearValue.color.float32[3] = 1.0f;
    flush_batch();
    rect.rect = clip_area(renderer, target, tex);
    if(rect.rect.extent.width == 0 || rect.rect.extent.height == 0)
        return;
    begin_pass(tex);
    vkCmdClearAttachments(commands(), 1, &clear, 1, &rect);
}

static void SDLCALL vk_Flip(GPU_Renderer* renderer, GPU_Target* target)
{
    VkContextData* cdata;
    VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    VkImageBlit region = { 0 };
    VkFrame* f;
    VkResult result;
    Uint32 index;
    int w, h;

    if(target == NULL || target->context == NULL)
        return;
    cdata = (VkContextData*)target->context->data;

    SDL_Vulkan_GetDrawableSize(cdata->window, &w, &h);
    flush_batch();
    if(w < 1 || h < 1 || cdata->screen.res.image == VK_NULL_HANDLE)
        return;  // Minimized
    if(cdata->swapchain == VK_NULL_HANDLE || (Uint32)w != cdata->extent.width || (Uint32)h != cdata->extent.height)
    {
        if(!create_swapchain(cdata, renderer->GPU_init_flags) || cdata->swapchain == VK_NULL_HANDLE)
            return;
    }

    commands();  // Waits until this frame's semaphore is free again
    f = &vk.frames[vk.frame];
    result = vkAcquireNextImageKHR(vk.device, cdata->swapchain, UINT64_MAX, f->acquired, VK_NULL_HANDLE, &index);
    if(result == VK_ERROR_OUT_OF_DATE_KHR)
    {
        if(!create_swapchain(cdata, renderer->GPU_init_flags) || cdata->swapchain == VK_NULL_HANDLE)
            return;
        result = vkAcquireNextImageKHR(vk.device, cdata->swapchain, UINT64_MAX, f->acquired, VK_NULL_HANDLE, &index);
    }
    if(result == VK_ERROR_SURFACE_LOST_KHR)
    {
        drop_surface(cdata);  // The next frame makes a new one
        return;
    }
    if(!vk_check(result, "vkAcquireNextImageKHR"))
        return;

    end_pass();
    image_barrier(cdata->images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    region.srcSubresource.aspectMask = region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
    region.srcOffsets[1].x = cdata->screen.res.w;
    region.srcOffsets[1].y = cdata->screen.res.h;
    region.dstOffsets[1].x = (int)cdata->extent.width;
    region.dstOffsets[1].y = (int)cdata->extent.height;
    region.srcOffsets[1].z = region.dstOffsets[1].z = 1;
    vkCmdBlitImage(commands(), cdata->screen.res.image, VK_IMAGE_LAYOUT_GENERAL,
                   cdata->images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
    image_barrier(cdata->images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    if(!submit(f->acquired, cdata->rendered[index]))
        return;

    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &cdata->rendered[index];
    present.swapchainCount = 1;
    present.pSwapchains = &cdata->swapchain;
    present.pImageIndices = &index;
    result = vkQueuePresentKHR(vk.queue, &present);
    vk.frame = (vk.frame + 1) % FRAMES_IN_FLIGHT;
    if(result == VK_ERROR_OUT_OF_DATE_KHR)
        create_swapchain(cdata, renderer->GPU_init_flags);
    else if(result == VK_ERROR_SURFACE_LOST_KHR)
        drop_surface(cdata);
    else if(result == VK_SUBOPTIMAL_KHR)
    {
        // Expected on every frame while the compositor rotates for us; recreate only if the window changed size
        VkSurfaceCapabilitiesKHR caps;
        if(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, cdata->surface, &caps) == VK_SUCCESS
           && caps.currentExtent.width != 0xFFFFFFFF
           && (caps.currentExtent.width != cdata->extent.width || caps.currentExtent.height != cdata->extent.height))
            create_swapchain(cdata, renderer->GPU_init_flags);
    }
    else
        vk_check(result, "vkQueuePresentKHR");
}

#include "renderer_Vulkan_api.inl"

void SDLCALL GPU_SetVulkanDeviceRequest(Uint32 api_version, GPU_VulkanDeviceCallback callback, void* userdata)
{
    request_version = api_version;
    request_callback = callback;
    request_userdata = userdata;
}

GPU_bool SDLCALL GPU_GetVulkanContext(GPU_VulkanContext* context)
{
    GPU_Renderer* renderer = GPU_GetCurrentRenderer();
    if(context == NULL)
        return GPU_FALSE;
    SDL_memset(context, 0, sizeof(*context));
    if(renderer == NULL || renderer->id.renderer != GPU_RENDERER_VULKAN || vk.device == VK_NULL_HANDLE)
        return GPU_FALSE;
    context->instance = vk.instance;
    context->physical_device = vk.physical;
    context->device = vk.device;
    context->queue = vk.queue;
    context->queue_family = vk.queue_family;
    context->api_version = vk.api_version;
    context->get_instance_proc_addr = (void (*(SDLCALL *)(void*, const char*))(void))vkGetInstanceProcAddr;
    context->request_accepted = vk.request_accepted;
    return GPU_TRUE;
}

#include "renderer_Vulkan_stubs.inl"

GPU_Renderer* GPU_CreateRenderer_Vulkan(GPU_RendererID request)
{
    GPU_Renderer* renderer = (GPU_Renderer*)SDL_calloc(1, sizeof(GPU_Renderer));
    GPU_RendererImpl* impl;

    if(renderer == NULL)
        return NULL;
    renderer->id = request;
    renderer->id.renderer = GPU_RENDERER_VULKAN;
    renderer->shader_language = GPU_LANGUAGE_GLSL;
    renderer->min_shader_version = 100;
    renderer->max_shader_version = 450;
    renderer->default_image_anchor_x = 0.5f;
    renderer->default_image_anchor_y = 0.5f;
    renderer->impl = impl = (GPU_RendererImpl*)SDL_calloc(1, sizeof(GPU_RendererImpl));

    vk_set_stubs(impl);
    #define SET(name) impl->name = &vk_##name
    SET(Init); SET(CreateTargetFromWindow); SET(SetAsCurrent); SET(MakeCurrent); SET(ResetRendererState);
    SET(FlushBlitBuffer); SET(FreeTarget); SET(Quit); SET(SetWindowResolution); SET(SetFullscreen);
    SET(SetVirtualResolution); SET(UnsetVirtualResolution); SET(SetCamera); SET(SetClip); SET(UnsetClip);
    SET(ClearRGBA); SET(Flip); SET(CopySurfaceFromTarget);
    SET(CreateImage); SET(CreateImageUsingTexture); SET(GetTextureHandle); SET(CreateAliasImage); SET(CopyImage); SET(UpdateImage); SET(UpdateImageBytes); SET(ReplaceImage);
    SET(CopyImageFromSurface); SET(CopyImageFromTarget); SET(CopySurfaceFromImage); SET(SaveImage); SET(FreeImage);
    SET(CompileShader); SET(CompileShader_RW); SET(FreeShader); SET(CreateShaderProgram); SET(FreeShaderProgram);
    SET(AttachShader); SET(DetachShader); SET(LinkShaderProgram); SET(GetShaderMessage); SET(GetAttributeLocation);
    SET(GetUniformLocation); SET(LoadShaderBlock); SET(ActivateShaderProgram); SET(DeactivateShaderProgram);
    SET(SetShaderBlock); SET(SetShaderImage); SET(GetUniformiv); SET(GetUniformuiv); SET(GetUniformfv);
    SET(SetUniformi); SET(SetUniformiv); SET(SetUniformui); SET(SetUniformuiv); SET(SetUniformf); SET(SetUniformfv);
    SET(SetUniformMatrixfv); SET(SetAttributef); SET(SetAttributei); SET(SetAttributeui); SET(SetAttributefv);
    SET(SetAttributeiv); SET(SetAttributeuiv);
    SET(GetTarget); SET(GetPixel); SET(SetImageFilter); SET(SetWrapMode); SET(GenerateMipmaps);
    SET(Blit); SET(BlitRotate); SET(BlitScale); SET(BlitTransform); SET(BlitTransformX); SET(PrimitiveBatchV);
    #undef SET
    #define SHAPE(name) impl->name = &name
    SHAPE(SetLineThickness); SHAPE(GetLineThickness); SHAPE(Pixel); SHAPE(Line); SHAPE(Arc); SHAPE(ArcFilled);
    SHAPE(Circle); SHAPE(CircleFilled); SHAPE(Ellipse); SHAPE(EllipseFilled); SHAPE(Sector); SHAPE(SectorFilled);
    SHAPE(Tri); SHAPE(TriFilled); SHAPE(Rectangle); SHAPE(RectangleFilled); SHAPE(RectangleRound);
    SHAPE(RectangleRoundFilled); SHAPE(Polygon); SHAPE(Polyline); SHAPE(PolygonFilled);
    #undef SHAPE
    return renderer;
}

void GPU_FreeRenderer_Vulkan(GPU_Renderer* renderer)
{
    if(renderer == NULL)
        return;
    SDL_free(renderer->impl);
    SDL_free(renderer);
}

#endif
