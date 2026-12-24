/*
 * PS5MKWii SDL shim: audio (SDL_audio.h) on the console's sceAudioOut.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What WiiCompiled uses of SDL's audio: one playback stream it pushes 16-bit samples into, at the Wii's 32 or 48 kHz. The
 * console's main port takes 48 kHz only, so a thread per stream resamples what is queued and hands it over 256 frames at a
 * time; sceAudioOutOutput waits for the port, which is the clock. Nothing queued plays as silence.
 *
 * If the port cannot be opened, or fails later, the stream runs on silently at the same pace, as SDL's own dummy driver
 * does, and says so once. (WiiCompiled retries a failed open at every block of samples: 300 log lines a second.)
 */
#include "sce_devices.hpp"
#include "sdl_internal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <vector>

using namespace mkw::sdl;

namespace
{
constexpr int out_rate = 48000;
constexpr int out_frames = 256; // 5.3 ms, the port's smallest block

// Windowed-sinc interpolation: each output sample is made from `taps` input samples around its position, with the filter
// tabulated at `phases` positions between two input samples. Straight-line interpolation would dull 32 kHz music audibly.
class Resampler
{
public:
    static constexpr int taps = 24, phases = 512;

    explicit Resampler(int in_rate) : step_(static_cast<double>(in_rate) / out_rate), table_((phases + 1) * taps)
    {
        const double pi = 3.14159265358979323846;
        const double cutoff = 0.95 * std::min(1.0, static_cast<double>(out_rate) / in_rate);
        for (int p = 0; p <= phases; ++p)
        {
            double sum = 0;
            for (int t = 0; t < taps; ++t)
            {
                const double x = t - (taps / 2 - 1) - static_cast<double>(p) / phases;
                const double sinc = x == 0 ? 1 : std::sin(pi * cutoff * x) / (pi * cutoff * x);
                const double w = x / (taps / 2.0); // Blackman window over the taps
                const double window = std::abs(w) >= 1 ? 0 : 0.42 + 0.5 * std::cos(pi * w) + 0.08 * std::cos(2 * pi * w);
                table_[p * taps + t] = static_cast<float>(sinc * window);
                sum += sinc * window;
            }
            for (int t = 0; t < taps; ++t)
                table_[p * taps + t] /= static_cast<float>(sum); // a steady level stays the same level
        }
    }

    // Input frames (from the queue's front) that must be there to make one more output frame.
    static constexpr int needed = taps;

    void frame(const int16_t *in, float out[2]) const
    {
        const double at = fraction_ * phases;
        const int p = static_cast<int>(at);
        const float blend = static_cast<float>(at - p);
        const float *a = &table_[p * taps], *b = a + taps;
        float left = 0, right = 0;
        for (int t = 0; t < taps; ++t)
        {
            const float k = a[t] + (b[t] - a[t]) * blend;
            left += k * in[t * 2];
            right += k * in[t * 2 + 1];
        }
        out[0] = left;
        out[1] = right;
    }

    // Moves on by one output frame; returns how many input frames are used up.
    int advance()
    {
        fraction_ += step_;
        const int whole = static_cast<int>(fraction_);
        fraction_ -= whole;
        return whole;
    }

private:
    double step_, fraction_ = 0;
    std::vector<float> table_;
};

bool audio_ready()
{
    static const int32_t result = sceAudioOutInit();
    return result == 0 || static_cast<uint32_t>(result) == mkw::sce::error_audio_already_initialized;
}
} // namespace

struct SDL_AudioStream
{
    SDL_AudioStream(int rate, int channel_count) : channels(channel_count), direct(rate == out_rate), resampler(rate)
    {
        if (!direct) // the filter looks back this far: start it on silence
            queue.assign((Resampler::taps / 2 - 1) * 2, 0);
        lead = queue.size() / 2;
    }

    std::mutex lock;
    std::condition_variable changed;
    std::vector<int16_t> queue; // stereo; frames before `front` are used up
    size_t front = 0;
    size_t lead;                // silent frames of our own at the start, not the caller's
    const int channels;
    const bool direct;
    Resampler resampler;
    bool playing = false, closing = false;
    std::atomic<float> gain{1.0f};
    int32_t handle = 0;
    std::thread thread;

    size_t queued_frames() const { return queue.size() / 2 - front; }

    void fill(int16_t *out)
    {
        const float target = gain.load(std::memory_order_relaxed);
        for (int i = 0; i < out_frames; ++i)
        {
            float frame[2] = {0, 0};
            if (queued_frames() >= (direct ? 1u : static_cast<size_t>(Resampler::needed)))
            {
                const int16_t *in = &queue[front * 2];
                if (direct)
                    frame[0] = in[0], frame[1] = in[1], ++front;
                else
                {
                    resampler.frame(in, frame);
                    front += resampler.advance();
                }
            }
            level += std::clamp(target - level, -1.0f / 240, 1.0f / 240); // a volume change takes 5 ms, so it does not click
            for (int c = 0; c < 2; ++c)
                out[i * 2 + c] = static_cast<int16_t>(std::lrintf(std::clamp(frame[c] * level, -32768.0f, 32767.0f)));
        }
        if (front >= 4096) // drop what is used up now and then, not at every block
        {
            queue.erase(queue.begin(), queue.begin() + static_cast<std::ptrdiff_t>(front * 2));
            lead -= std::min(lead, front);
            front = 0;
        }
    }

    void run()
    {
        alignas(64) std::array<int16_t, out_frames * 2> block;
        auto next = std::chrono::steady_clock::now();
        for (;;)
        {
            {
                std::unique_lock hold(lock);
                if (!playing && !closing)
                {
                    changed.wait(hold, [this] { return playing || closing; });
                    next = std::chrono::steady_clock::now();
                }
                if (closing)
                    return;
                fill(block.data());
            }
            if (handle > 0)
            {
                const int32_t result = sceAudioOutOutput(handle, block.data());
                if (result >= 0)
                    continue;
                std::fprintf(stderr, "[audio] the console's sound port failed (0x%08x); going on without sound\n",
                             static_cast<unsigned>(result));
                sceAudioOutClose(handle);
                handle = 0;
                next = std::chrono::steady_clock::now();
            }
            next += std::chrono::nanoseconds(1'000'000'000LL * out_frames / out_rate);
            std::this_thread::sleep_until(next);
        }
    }

private:
    float level = 1.0f; // the gain in effect
};

extern "C" SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec,
                                                      SDL_AudioStreamCallback callback, void *userdata)
{
    (void)userdata;
    if (devid != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK || callback != nullptr || spec == nullptr || spec->format != SDL_AUDIO_S16LE ||
        spec->channels < 1 || spec->channels > 2 || spec->freq < 4000 || spec->freq > 192000)
    {
        set_error("PS5MKWii's audio plays 16-bit mono or stereo streams without a callback");
        return nullptr;
    }
    auto *stream = new (std::nothrow) SDL_AudioStream(spec->freq, spec->channels);
    if (stream == nullptr)
    {
        set_error("Out of memory");
        return nullptr;
    }
    int32_t result = -1;
    if (audio_ready())
        result = sceAudioOutOpen(mkw::sce::system_user, mkw::sce::audio_port_main, 0, out_frames, out_rate, mkw::sce::audio_s16_stereo);
    if (result > 0)
    {
        stream->handle = result;
        std::fprintf(stderr, "[audio] sound port open: %d Hz in, %d Hz out\n", spec->freq, out_rate);
    }
    else
        std::fprintf(stderr, "[audio] no sound port (0x%08x); going on without sound\n", static_cast<unsigned>(result));
    stream->thread = std::thread([stream] { stream->run(); }); // paused, as SDL opens it
    return stream;
}

extern "C" void SDL_DestroyAudioStream(SDL_AudioStream *stream)
{
    if (stream == nullptr)
        return;
    {
        std::lock_guard hold(stream->lock);
        stream->closing = true;
    }
    stream->changed.notify_all();
    stream->thread.join();
    if (stream->handle > 0)
        sceAudioOutClose(stream->handle);
    delete stream;
}

extern "C" bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len)
{
    if (stream == nullptr)
        return invalid_param("stream");
    if (buf == nullptr)
        return invalid_param("buf");
    const int frame_bytes = stream->channels * 2;
    if (len < 0 || len % frame_bytes != 0)
        return set_error("Can't add partial sample frames");
    const size_t frames = static_cast<size_t>(len / frame_bytes);
    std::lock_guard hold(stream->lock);
    const size_t at = stream->queue.size();
    stream->queue.resize(at + frames * 2);
    if (stream->channels == 2)
        std::memcpy(stream->queue.data() + at, buf, static_cast<size_t>(len));
    else
        for (size_t i = 0; i < frames; ++i)
        {
            int16_t sample;
            std::memcpy(&sample, static_cast<const char *>(buf) + i * 2, 2);
            stream->queue[at + i * 2] = stream->queue[at + i * 2 + 1] = sample;
        }
    return true;
}

// Bytes the caller put in that have not been played, as SDL counts them. The filter always holds a few frames back;
// they are not reported, or a stream that has played everything would never look empty.
extern "C" int SDL_GetAudioStreamQueued(SDL_AudioStream *stream)
{
    if (stream == nullptr)
    {
        invalid_param("stream");
        return -1;
    }
    std::lock_guard hold(stream->lock);
    size_t frames = stream->queued_frames();
    const size_t held = stream->direct ? 0 : static_cast<size_t>(Resampler::needed - 1);
    frames -= std::min(frames, std::max(held, stream->lead > stream->front ? stream->lead - stream->front : 0));
    return static_cast<int>(frames * static_cast<size_t>(stream->channels) * 2);
}

extern "C" bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream)
{
    if (stream == nullptr)
        return invalid_param("stream");
    {
        std::lock_guard hold(stream->lock);
        stream->playing = true;
    }
    stream->changed.notify_all();
    return true;
}

extern "C" bool SDL_SetAudioStreamGain(SDL_AudioStream *stream, float gain)
{
    if (stream == nullptr)
        return invalid_param("stream");
    if (!(gain >= 0.0f))
        return invalid_param("gain");
    stream->gain.store(gain, std::memory_order_relaxed);
    return true;
}
