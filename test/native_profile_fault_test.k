// Native profiling must never publish an aborted or incomplete GPU interval.
import std;
import gfx from "..";

fn check_pass_capacity(dev: const gfx::NativeRhiDevice&, owner: i64) {
    let pipeline = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    let serial = gfx::native_next_serial(dev);
    var span = gfx::NativeGpuPass { serial: -1, .. };
    assert(pipeline != 0 && gfx::NATIVE_PASS_LIMIT == 32);
    assert(gfx::native_pass_profile_begin(dev, serial-1, serial, owner) == 1);
    assert(gfx::native_compute_encoder_begin(dev, owner) == 1);
    gfx::native_command_abort(dev);
    assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) < 0 && span.serial == -1);
    assert(gfx::native_pass_profile_begin(dev, serial-1, serial, owner) == 1);
    for i in 32 {
        assert(gfx::native_compute_encoder_begin(dev, owner+1) < 0);
        assert(gfx::native_compute_encoder_begin(dev, owner) == 1);
        // A single no-op dispatch can fall inside one hardware timestamp tick.
        // Measure a batch per encoder. Every interval must still be positive.
        for batch in 32 {
            assert(gfx::native_dispatch(dev, pipeline, 128, 128, 1, owner) == 1);
        }
        assert(gfx::native_encoder_end(dev) == 1);
    }
    assert(gfx::native_compute_encoder_begin(dev, owner) < 0);
    assert(gfx::native_command_end(dev) == 1);
    assert(gfx::native_gpu_pass(dev, serial, owner, 31, span) == 0 && span.serial == -1);
    assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
    var sample = gfx::NativeGpuSample { .. };
    let start = gfx::ticks_us();
    var status = gfx::native_gpu_sample(dev, serial, owner, sample);
    while status == 0 && gfx::ticks_us() - start < 1000000 {
        status = gfx::native_gpu_sample(dev, serial, owner, sample);
    }
    assert(status == 1 && sample.gpu_ns > 0 && sample.serial == serial);
    assert(gfx::native_gpu_pass_raw(serial, owner, -1, span) < 0);
    assert(gfx::native_gpu_pass_raw(serial, owner, 32, span) < 0 && span.serial == -1);
    var shortest = sample.gpu_ns;
    var longest: i64 = 0;
    for i in 32 {
        assert(gfx::native_gpu_pass(dev, serial, owner, i as i32, span) == 1);
        assert(span.serial == serial && span.pass_index == i && span.pass_count == 32);
        assert(span.kind == gfx::NATIVE_PASS_COMPUTE && span.vertex_ns == -1 && span.fragment_ns == -1);
        assert(span.gpu_ns > 0 && span.gpu_ns <= sample.gpu_ns);
        if span.gpu_ns < shortest { shortest = span.gpu_ns; }
        if span.gpu_ns > longest { longest = span.gpu_ns; }
    }
    assert(gfx::native_pipeline_release(dev, pipeline, owner));
    print("ok native compute profile passes=32 serial=", serial,
          " dispatches=1024 min_ns=", shortest, " max_ns=", longest, " total_ns=", sample.gpu_ns);
}

fn main() {
    assert(gfx::open("Profile recovery", 640, 360, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 9137;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    var sample = gfx::NativeGpuSample { serial: -1, .. };
    var span = gfx::NativeGpuPass { serial: -1, .. };
    var completed: i64 = 0;
    let vertices: f32[24] = [
        -1,-1,0,1, 1,0,0,1,
        -1, 3,0,1, 0,1,0,1,
         3,-1,0,1, 0,0,1,1,
    ];
    for attempt in 2 {
        let pipeline = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_TRIANGLE, owner);
        let v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, bytes_of(vertices).len, owner);
        assert(pipeline != 0 && v != 0);
        assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) == 1);
        let serial = gfx::native_next_serial(dev);
        let target = gfx::native_swapchain_acquire(dev, 640, 360, owner);
        assert(target != 0 && gfx::native_pass_profile_begin(dev, serial - 1, serial, owner) == 1);
        assert(gfx::native_render_encoder_begin(dev, target, owner) == 1);
        assert(gfx::native_draw(dev, pipeline, v, 3, 16, owner) == 1);
        assert(gfx::native_encoder_end(dev) == 1);
        assert(gfx::native_swapchain_present_capture(dev, target, owner));
        var pixels: u8[>..] = [];
        pixels.resize(640 * 360 * 4, 19);
        let ended = gfx::native_command_end(dev);
        if ended != 1 {
            assert(attempt == 0 && gfx::native_failure_code() == gfx::NATIVE_FAILURE_SUBMIT);
            gfx::native_command_abort(dev);
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
            for byte in pixels { assert(byte == 19); }
            assert(gfx::native_gpu_sample(dev, serial, owner, sample) < 0 && sample.serial == -1);
            assert(gfx::native_next_serial(dev) == serial);
            assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) < 0 && span.serial == -1);
            print("recovered submit_once");
        } else {
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
            let waited = gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial);
            if waited < 0 {
                assert(attempt == 0 && gfx::native_failure_code() == gfx::NATIVE_FAILURE_DEVICE_LOST);
                assert(gfx::native_gpu_sample(dev, serial, owner, sample) < 0);
                assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
                assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) < 0 && span.serial == -1);
                assert(gfx::native_recover(dev, 640, 360));
                assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
                assert(gfx::native_owner_acquire(dev, owner) == 1);
                assert(gfx::native_gpu_sample(dev, serial, owner, sample) < 0 && sample.serial == -1);
                assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) < 0 && span.serial == -1);
                print("recovered device_lost_once");
                continue;
            }
            if waited == 0 {
                assert(attempt == 0 && gfx::native_failure_code() == gfx::NATIVE_FAILURE_FENCE_TIMEOUT);
                assert(gfx::native_gpu_sample(dev, serial, owner, sample) == 0 && sample.serial == -1);
                assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) == 0 && span.serial == -1);
                assert(gfx::native_pass_profile_begin(dev, serial, serial+1, owner) < 0);
                assert(gfx::native_resource_readback(dev, target, pixels[..], owner) != 1);
                assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) != 1);
                assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_RESOURCE_IN_USE);
                assert(!gfx::native_resource_release(dev, v, owner));
                assert(!gfx::native_resource_release(dev, target, owner));
                assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
                print("recovered fence_timeout_once");
            } else { assert(waited == 1); }
            let start = gfx::ticks_us();
            var status = gfx::native_gpu_sample(dev, serial, owner, sample);
            while status == 0 && gfx::ticks_us() - start < 1000000 {
                status = gfx::native_gpu_sample(dev, serial, owner, sample);
            }
            assert(status == 1 && sample.gpu_ns > 0 && sample.serial == serial);
            for byte in pixels { assert(byte == 19); }
            assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) == 1);
            assert(span.serial == serial && span.pass_count == 1 && span.pass_index == 0);
            assert(span.kind == gfx::NATIVE_PASS_RENDER && span.gpu_ns > 0 && span.gpu_ns <= sample.gpu_ns);
            assert(gfx::native_gpu_pass(dev, serial, owner+1, 0, span) < 0 && span.serial == serial);
            assert(gfx::native_resource_readback(dev, target, pixels[..], owner) == 1);
            let center = (180 * 640 + 320) * 4;
            assert(pixels[center+3] == 255);
            assert(pixels[center] != 0 || pixels[center+1] != 0 || pixels[center+2] != 0);
            assert(gfx::native_resource_release(dev, target, owner));
            completed = serial;
        }
        // Aborted submissions and completed fences both permit reuse.
        assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) == 1);
        assert(gfx::native_resource_release(dev, v, owner));
        assert(gfx::native_pipeline_release(dev, pipeline, owner));
    }
    assert(completed > 0 && gfx::native_owner_release(dev, owner) == 1);
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    assert(gfx::native_gpu_sample(dev, completed, owner, sample) < 0);
    assert(gfx::native_gpu_pass(dev, completed, owner, 0, span) < 0);
    check_pass_capacity(dev, owner);
    assert(gfx::native_owner_release(dev, owner) == 1);
    print("ok native profile recovery serial=", completed);
}
