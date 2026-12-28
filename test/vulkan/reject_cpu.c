#include "gfx_native_vulkan.h"

int main(void) {
    if (gfx_vk_init() || gfx_vk_recover(64, 64) || gfx_vk_active() || gfx_vk_failure_count() < 2)
        return 1;
    for (int op = 1; op <= K_GFX_NATIVE_OP_DESCRIPTOR_TABLE; ++op)
        if (gfx_vk_supports(op))
            return 2;
    gfx_vk_shutdown();
    return 0;
}
