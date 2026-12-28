// Private to the main-thread Vulkan adapter.
#include "mesh_frag_spv.h"
#include "mesh_vert_spv.h"
#include "noop_comp_spv.h"
#include "post_frag_spv.h"
#include "post_vert_spv.h"
#include "triangle_frag_spv.h"
#include "triangle_vert_spv.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

typedef struct {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    VkExtent2D extent;
    VkFormat format;
    uint32_t id, layers, mips;
    int kind, sampled;
    uint64_t uploaded;
} FrameImage;
typedef struct {
    VkSwapchainKHR swap;
    VkSemaphore acquired, rendered[16];
    FrameImage images[16];
    uint32_t count, index;
    int requested_w, requested_h, dirty;
} Chain;
typedef struct {
    SDL_Window *window;
    VkSurfaceKHR surface;
    Chain chain;
    VkFormat format;
    VkDescriptorPool descriptors;
    VkDescriptorSetLayout layout;
    VkPipelineLayout pipeline_layout;
    VkPipeline pipelines[5][2];
    uint32_t leases[5], sampler_ids[8];
    VkSampler samplers[8];
    FrameImage resources[32], *target, *drawable;
    int depth, present, submitted, verified, probing, drawn;
    Buffer readback;
} Frame;
static Frame frame;
static int frame_busy(void);
static int frame_release(uint32_t id, int64_t owner);
static int frame_start(void);
static void frame_destroy(void);
static void frame_cancel(void);
static int frame_prepare(void);
static int frame_submit(Stream *s, VkSubmitInfo *submit);
static int frame_end_render(void);
static int frame_dispatch(uint32_t id, int x, int y, int z, int64_t owner);
