// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <string>
#include <string_view>

#include "common/logging.h"
#include "input_common/helpers/dualsense_haptics.h"

namespace InputCommon {

namespace {

constexpr int SampleRate = 48000;
constexpr int Channels = 4;
constexpr std::size_t ChannelCount = 4;
constexpr std::size_t LeftActuatorChannel = 2;
constexpr std::size_t RightActuatorChannel = 3;

// Output level for a band at amplitude 1.0. Two full bands summed stay under clipping.
constexpr f32 BandGain = 0.5f;

// Amplitude changes are eased over about this long, so a new value does not click.
constexpr f64 SmoothingSeconds = 0.004;

// Switch rumble keeps playing until the game changes it, but a game that stops sending
// (closed, paused by the emulator) must not leave the actuators running.
constexpr u64 SilenceAfterMs = 2000;

// After a failed open, wait this long before trying again (the controller may connect later).
constexpr u64 RetryAfterMs = 5000;

// HD rumble frequencies are 40-1252 Hz; keep whatever the game sends in a range the actuators
// can play and well under Nyquist.
constexpr f32 MinFrequency = 10.0f;
constexpr f32 MaxFrequency = 2000.0f;

bool ContainsNoCase(std::string_view haystack, std::string_view needle) {
    const auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                                [](char a, char b) {
                                    return std::tolower(static_cast<unsigned char>(a)) ==
                                           std::tolower(static_cast<unsigned char>(b));
                                });
    return it != haystack.end();
}

bool IsDisabledByEnvironment() {
    const char* value = std::getenv("FRITCHII_DS_HAPTICS");
    return value != nullptr && std::string_view{value} == "0";
}

SDL_AudioDeviceID FindDualSenseAudioDevice() {
    int count = 0;
    SDL_AudioDeviceID* devices = SDL_GetAudioPlaybackDevices(&count);
    if (devices == nullptr) {
        return 0;
    }
    SDL_AudioDeviceID found = 0;
    for (int i = 0; i < count; ++i) {
        const char* name = SDL_GetAudioDeviceName(devices[i]);
        if (name != nullptr && ContainsNoCase(name, "DualSense")) {
            found = devices[i];
            break;
        }
    }
    SDL_free(devices);
    return found;
}

} // Anonymous namespace

DualSenseHaptics& DualSenseHaptics::Get() {
    static DualSenseHaptics instance;
    return instance;
}

DualSenseHaptics::~DualSenseHaptics() {
    Close();
}

bool DualSenseHaptics::Play(s32 side, f32 low_amplitude, f32 low_frequency, f32 high_amplitude,
                            f32 high_frequency) {
    if (side < 0 || side > 1) {
        return false;
    }
    if (!EnsureOpen()) {
        return false;
    }

    auto& target = sides[static_cast<std::size_t>(side)];
    target.low.target_amplitude.store(std::clamp(low_amplitude, 0.0f, 1.0f));
    target.low.frequency.store(std::clamp(low_frequency, MinFrequency, MaxFrequency));
    target.high.target_amplitude.store(std::clamp(high_amplitude, 0.0f, 1.0f));
    target.high.frequency.store(std::clamp(high_frequency, MinFrequency, MaxFrequency));
    target.last_update_ms.store(SDL_GetTicks());
    return true;
}

bool DualSenseHaptics::EnsureOpen() {
    std::scoped_lock lock{open_mutex};
    if (stream != nullptr) {
        return true;
    }
    if (disabled) {
        return false;
    }
    if (IsDisabledByEnvironment()) {
        LOG_INFO(Input, "DualSense haptics: off (FRITCHII_DS_HAPTICS=0), using SDL rumble");
        disabled = true;
        return false;
    }

    const u64 now = SDL_GetTicks();
    if (now < next_retry_ms) {
        return false;
    }
    next_retry_ms = now + RetryAfterMs;

    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        if (!logged_failure) {
            LOG_WARNING(Input, "DualSense haptics: SDL audio init failed: {}", SDL_GetError());
            logged_failure = true;
        }
        return false;
    }

    const SDL_AudioDeviceID device = FindDualSenseAudioDevice();
    if (device == 0) {
        if (!logged_failure) {
            LOG_INFO(Input, "DualSense haptics: no DualSense audio device found, using SDL "
                            "rumble (over Bluetooth this needs a wired-DualSense relay)");
            logged_failure = true;
        }
        return false;
    }

    SDL_AudioSpec device_spec{};
    int device_frames = 0;
    if (SDL_GetAudioDeviceFormat(device, &device_spec, &device_frames) &&
        device_spec.channels < Channels) {
        if (!logged_failure) {
            LOG_WARNING(Input,
                        "DualSense haptics: the DualSense audio device has {} channels, the "
                        "actuators need 4; using SDL rumble. In Windows sound settings, set the "
                        "DualSense speaker to 4 channels (quadraphonic).",
                        device_spec.channels);
            logged_failure = true;
        }
        return false;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = Channels;
    spec.freq = SampleRate;
    stream = SDL_OpenAudioDeviceStream(device, &spec, &DualSenseHaptics::Callback, this);
    if (stream == nullptr) {
        if (!logged_failure) {
            LOG_WARNING(Input, "DualSense haptics: could not open the audio device: {}",
                        SDL_GetError());
            logged_failure = true;
        }
        return false;
    }
    if (!SDL_ResumeAudioStreamDevice(stream)) {
        LOG_WARNING(Input, "DualSense haptics: could not start the audio device: {}",
                    SDL_GetError());
        SDL_DestroyAudioStream(stream);
        stream = nullptr;
        return false;
    }

    const char* name = SDL_GetAudioDeviceName(device);
    LOG_INFO(Input, "DualSense haptics: playing HD rumble on '{}' (channels 3/4, {} Hz)",
             name != nullptr ? name : "?", SampleRate);
    logged_failure = false;
    return true;
}

void DualSenseHaptics::Close() {
    std::scoped_lock lock{open_mutex};
    if (stream != nullptr) {
        SDL_DestroyAudioStream(stream);
        stream = nullptr;
    }
}

void SDLCALL DualSenseHaptics::Callback(void* userdata, SDL_AudioStream* audio_stream,
                                        int additional_amount, [[maybe_unused]] int total_amount) {
    auto* const self = static_cast<DualSenseHaptics*>(userdata);
    constexpr int frame_bytes = static_cast<int>(sizeof(f32)) * Channels;
    const int frames = additional_amount / frame_bytes;
    if (frames <= 0) {
        return;
    }
    self->Generate(frames);
    SDL_PutAudioStreamData(audio_stream, self->buffer.data(), frames * frame_bytes);
}

void DualSenseHaptics::Generate(int frames) {
    const auto frame_count = static_cast<std::size_t>(frames);
    buffer.assign(frame_count * ChannelCount, 0.0f);

    constexpr f64 two_pi = 2.0 * std::numbers::pi;
    const f64 smoothing = 1.0 - std::exp(-1.0 / (SmoothingSeconds * SampleRate));
    const u64 now = SDL_GetTicks();

    for (std::size_t side_index = 0; side_index < sides.size(); ++side_index) {
        auto& side = sides[side_index];
        const bool stale = now - side.last_update_ms.load() > SilenceAfterMs;
        const std::size_t channel = side_index == 0 ? LeftActuatorChannel : RightActuatorChannel;

        Band* const bands[] = {&side.low, &side.high};
        for (Band* band : bands) {
            const f32 target = stale ? 0.0f : band->target_amplitude.load();
            const f64 step = two_pi * static_cast<f64>(band->frequency.load()) / SampleRate;
            if (target == 0.0f && band->amplitude < 1e-4f) {
                band->amplitude = 0.0f;
                continue;
            }
            for (std::size_t frame = 0; frame < frame_count; ++frame) {
                band->amplitude += static_cast<f32>(smoothing * (target - band->amplitude));
                buffer[frame * ChannelCount + channel] +=
                    BandGain * band->amplitude * static_cast<f32>(std::sin(band->phase));
                band->phase += step;
                if (band->phase >= two_pi) {
                    band->phase -= two_pi;
                }
            }
        }

        for (std::size_t frame = 0; frame < frame_count; ++frame) {
            f32& sample = buffer[frame * ChannelCount + channel];
            sample = std::clamp(sample, -1.0f, 1.0f);
        }
    }
}

} // namespace InputCommon
