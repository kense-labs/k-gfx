// Adapted for K.
// PCM sound effects, independent of gfx or a window. The optional native
// layer uses SDL3 for playback and the same mixer for offline output.
// All calls belong on the main thread; SDL's audio thread never runs K.
namespace audio;
import std;

let MAX_SOUNDS: i32 = 512;
let MAX_VOICES: i32 = 128;
let MAX_BUSES: i32 = 8;
let MAX_STREAMS: i32 = 16;

// Zero means no resource. Handles are not reused after release or close.
struct Sound { id: u64 }
struct Voice { id: u64 }
struct Stream { id: u64 }

extern fn available() -> bool = "k_audio_available";
extern fn open_raw(sample_rate: i64, offline: bool) -> bool = "k_audio_open";

// Open the default device. Rates for output and sounds: 8000..192000 Hz.
// Only one mixer may be open. Failed device creation leaves audio closed.
fn open(sample_rate: i64 = 48000) -> bool { open_raw(sample_rate, false) }

// No device or background thread; render() advances playback explicitly.
fn open_offline(sample_rate: i64 = 48000) -> bool { open_raw(sample_rate, true) }

// Stop playback and release all sounds. Harmless when already closed.
extern fn close() = "k_audio_close";
extern fn error_into(out: u8[:]) -> i64 = "k_audio_error";

// Last error: failed calls return false or a zero handle; successes do not
// clear this message. Invalid arguments and resource exhaustion are recoverable.
fn error() -> u8[>..] {
    var text: u8[>..] = [];
    text.resize(1024, 0);
    let n = error_into(text);
    text.resize(min(n, 1024));
    return text;
}

// Copies finite f32 PCM in [-1, 1] into native-owned storage. The source can
// immediately be changed or freed. Mono or interleaved stereo (left/right).
extern fn create_sound_raw(samples: const f32[:],
                          sample_rate: i64, channels: i64) -> Sound = "k_audio_create_sound";
fn create_sound(samples: const f32[:], sample_rate: i64 = 48000,
                channels: i64 = 1) -> Sound {
    create_sound_raw(samples, sample_rate, channels)
}

// Stops every voice using the sound, then frees its samples. Zero is harmless;
// a stale nonzero handle returns false with an error.
extern fn release_sound(sound: Sound) -> bool = "k_audio_release_sound";

// Each play starts an independent voice. Limits: 512 sounds, 128 simultaneous
// voices. Completed voices recycle automatically; exhaustion never steals.
// volume: 0..1; pan: -1 (left)..1 (right), 0 centered; pitch: 0.125..8.
// Pan attenuates the opposite channel (stereo balance). Pitch changes speed
// and duration together. A looping voice repeats until stopped.
extern fn play_raw(sound: Sound, volume: f32, pan: f32,
                   pitch: f32, looping: bool) -> Voice = "k_audio_play";
fn play(sound: Sound, volume: f32 = 1.0, pan: f32 = 0.0,
        pitch: f32 = 1.0, looping: bool = false) -> Voice {
    play_raw(sound, volume, pan, pitch, looping)
}

// Completed/stopped/stale/zero voices are not playing; stop is a no-op.
// Device buffers can still contain a little already mixed sound after stop.
extern fn playing(voice: Voice) -> bool = "k_audio_playing";
extern fn stop(voice: Voice) = "k_audio_stop";
extern fn stop_all() = "k_audio_stop_all";

// Update without restarting. A completed voice returns false with an error.
extern fn set_voice(voice: Voice, volume: f32,
                    pan: f32, pitch: f32) -> bool = "k_audio_set_voice";
// Real-time per-voice 2nd-order RBJ low-pass filter (Hz, 0 = bypass) for wall occlusion / air absorption.
extern fn set_voice_filter(voice: Voice, cutoff_hz: f32) -> bool = "k_audio_set_voice_filter";
// Route a playing voice to one of 8 real-time DSP buses (0..7) with reverb send gain (0..1).
extern fn set_voice_bus(voice: Voice, bus_id: i64, reverb_send: f32) -> bool = "k_audio_set_voice_bus";
// Real-time binaural ITD/ILD + head-shadow HRTF spatializer (azimuth rad: -pi..pi, +right; dist<=0 disables).
extern fn set_voice_hrtf(voice: Voice, azimuth_rad: f32, elevation_rad: f32, distance_m: f32) -> bool = "k_audio_set_voice_hrtf";
// Configure real-time stereo Freeverb room reverb on a bus (0..7; wet=0 bypasses).
extern fn set_bus_reverb(bus_id: i64, wet: f32, room_size: f32, damping: f32) -> bool = "k_audio_set_bus_reverb";
// Configure real-time bus compressor & cross-bus sidechain ducking (ratio<=1 disables; sidechain_bus=-1 = self).
extern fn set_bus_compressor(bus_id: i64, thresh_db: f32, ratio: f32, sidechain_bus: i64) -> bool = "k_audio_set_bus_compressor";

// Offline only: fill an even-length slice with stereo f32 output, advancing
// by len(out)/2 frames. Empty is valid. Samples are clipped to [-1, 1].
// Device playback uses this same linear-interpolation mixer automatically.
extern fn render(out: f32[:]) -> bool = "k_audio_render";

// Where the listener is in a playing voice's sound, in seconds: the mixer's
// place less what is mixed but still buffered on its way to the speakers,
// smoothed between the device's callbacks. -1 when the voice is not
// playing. seek moves a playing voice to that many seconds into its sound.
extern fn voice_position(voice: Voice) -> f64 = "k_audio_voice_position";
extern fn seek(voice: Voice, seconds: f64) -> bool = "k_audio_seek";

// Lock-free streaming ring voices for large music/dialogue streams (up to 16 simultaneous).
extern fn stream_open(sample_rate: i64, channels: i64, volume: f32, bus_id: i64) -> Stream = "k_audio_stream_open";
extern fn stream_push(stream: Stream, samples: const f32[:]) -> i64 = "k_audio_stream_push";
extern fn stream_queued(stream: Stream) -> i64 = "k_audio_stream_queued";
extern fn stream_set(stream: Stream, volume: f32, pan: f32, cutoff_hz: f32) -> bool = "k_audio_stream_set";
extern fn stream_close(stream: Stream) = "k_audio_stream_close";
