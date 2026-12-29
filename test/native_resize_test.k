// Exercise the actual window and drawable, including high-density displays.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("Native resize", 192, 128,
                     gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN | gfx::WINDOW_RESIZABLE));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 7343;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    assert(!gfx::native_window_resize(dev, 0, 96, owner));
    assert(!gfx::native_window_resize(dev, 320, 180, owner + 1));
    var previous = gfx::screen_size();
    var retired: u32[6] = [0; 6];
    let widths: i32[6] = [321, 192, 481, 257, 321, 192];
    let heights: i32[6] = [181, 128, 269, 143, 181, 128];
    for n in 6 {
        assert(gfx::native_window_resize(dev, widths[n], heights[n], owner));
        let size = gfx::screen_size();
        assert(size.x > 0 && size.y > 0 && size.x != previous.x && size.y != previous.y);
        let w = size.x;
        let h = size.y;
        var pixels: u8[>..] = [];
        pixels.resize(w * h * 4, 17);
        let serial = gfx::native_next_serial(dev);
        let cancelled = gfx::native_swapchain_acquire(dev, w, h, owner);
        assert(cancelled != 0);
        gfx::native_command_abort(dev);
        let aborted = gfx::native_swapchain_acquire(dev, w, h, owner);
        assert(aborted != 0 && aborted != cancelled);
        assert(!gfx::native_window_resize(dev, 384, 224, owner));
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
        assert(gfx::native_render_encoder_begin(dev, aborted, owner) == 1);
        assert(!gfx::native_swapchain_present_capture(dev, aborted, owner));
        gfx::native_command_abort(dev);
        assert(gfx::native_next_serial(dev) == serial);
        let discarded = gfx::native_swapchain_acquire(dev, w, h, owner);
        assert(discarded != 0 && discarded != aborted && discarded != cancelled);
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
        assert(gfx::native_render_encoder_begin(dev, discarded, owner) == 1);
        assert(gfx::native_encoder_end(dev) == 1);
        assert(gfx::native_swapchain_present_capture(dev, discarded, owner));
        gfx::native_command_abort(dev);
        assert(gfx::native_next_serial(dev) == serial);
        assert(gfx::native_resource_readback(dev, aborted, pixels[..], owner) != 1);
        assert(gfx::native_resource_readback(dev, discarded, pixels[..], owner) != 1);
        let target = gfx::native_swapchain_acquire(dev, w, h, owner);
        assert(target != 0 && target != aborted && target != discarded);
        assert(gfx::native_swapchain_acquire(dev, w, h, owner) == 0);
        let wrong = gfx::native_depth_create(dev, w - 1, h, owner);
        let depth = gfx::native_depth_create(dev, w, h, owner);
        assert(depth != 0 && wrong != 0);
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
        assert(!gfx::native_window_resize(dev, 384, 224, owner));
        assert(gfx::native_render_encoder_begin(dev, aborted, owner) != 1);
        for prior in n {
            assert(retired[prior] != target);
            assert(gfx::native_render_encoder_begin(dev, retired[prior], owner) != 1);
            assert(!gfx::native_swapchain_present(dev, retired[prior], owner));
        }
        assert(gfx::native_render_encoder_begin_depth(dev, target, wrong, owner) != 1);
        assert(gfx::native_render_encoder_begin_depth(dev, target, depth, owner) == 1);
        assert(!gfx::native_swapchain_present(dev, target, owner));
        assert(gfx::native_encoder_end(dev) == 1);
        assert(gfx::native_command_end(dev) != 1);
        assert(gfx::native_next_serial(dev) == serial);
        assert(!gfx::native_swapchain_present(dev, aborted, owner));
        assert(!gfx::native_swapchain_present_capture(dev, aborted, owner));
        if n == 5 { assert(gfx::native_swapchain_present(dev, target, owner)); }
        else { assert(gfx::native_swapchain_present_capture(dev, target, owner)); }
        assert(!gfx::native_swapchain_present(dev, target, owner));
        assert(gfx::native_render_encoder_begin(dev, target, owner) != 1);
        assert(gfx::native_command_end(dev) == 1);
        // An abort cannot revoke work already submitted to the queue.
        gfx::native_command_abort(dev);
        assert(gfx::native_swapchain_acquire(dev, w, h, owner) == 0);
        assert(!gfx::native_window_resize(dev, 384, 224, owner));
        assert(!gfx::native_resource_release(dev, target, owner));
        if n != 5 {
            // Waiting an earlier public serial must not publish this snapshot,
            // even if a driver internally drained its physical queue.
            assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial - 1) == 1);
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
            assert(!gfx::native_resource_release(dev, target, owner));
        }
        for byte in pixels { assert(byte == 17); }
        assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial, serial + 1, owner) != 1);
        assert(!gfx::native_resource_release(dev, cancelled, owner));
        assert(!gfx::native_resource_release(dev, aborted, owner));
        if n == 5 {
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
            for byte in pixels { assert(byte == 17); }
        } else {
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) == 1);
            for px in pixels.len / 4 {
                assert(pixels[px*4] == 0 && pixels[px*4+1] == 0 && pixels[px*4+2] == 0 && pixels[px*4+3] == 255);
            }
        }
        assert(gfx::native_resource_release(dev, target, owner));
        assert(!gfx::native_resource_release(dev, target, owner));
        assert(gfx::native_resource_release(dev, depth, owner));
        assert(gfx::native_resource_release(dev, wrong, owner));
        retired[n] = target;
        previous = size;
        print("resize window=", widths[n], "x", heights[n], " pixels=", w, "x", h,
              " serial=", serial, " target=", target);
    }
    assert(gfx::native_owner_release(dev, owner) == 1);
    print("ok native resize backend=", backend, " frames=6");
}
