// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

#include <SDL3/SDL.h>

#include "common/common_types.h"

namespace InputCommon {

/**
 * Plays Switch HD rumble on a DualSense's voice-coil actuators.
 *
 * HD rumble is two bands per side, each a frequency and an amplitude. The DualSense's actuators
 * are driven by the controller's own 4-channel audio device: channels 3 and 4 (index 2 and 3)
 * are the left and right actuator. This class opens that device and plays each band as a sine
 * wave, so the frequency the game asks for is kept instead of being folded into two motor
 * strengths the way SDL rumble does it.
 *
 * Over Bluetooth this needs a tool that presents a wired DualSense and relays its audio (such
 * as DS5 Untethered); over USB it works as is.
 *
 * Set the environment variable FRITCHII_DS_HAPTICS=0 to turn it off and use SDL rumble.
 */
class DualSenseHaptics {
public:
    static DualSenseHaptics& Get();

    ~DualSenseHaptics();

    DualSenseHaptics(const DualSenseHaptics&) = delete;
    DualSenseHaptics& operator=(const DualSenseHaptics&) = delete;

    /**
     * Sets the vibration for one side. Opens the audio device on first use.
     * @param side 0 = left actuator, 1 = right actuator
     * @returns true if the haptics stream is playing it; false means use SDL rumble instead.
     */
    bool Play(s32 side, f32 low_amplitude, f32 low_frequency, f32 high_amplitude,
              f32 high_frequency);

private:
    DualSenseHaptics() = default;

    bool EnsureOpen();
    void Close();

    static void SDLCALL Callback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                                 int total_amount);
    void Generate(int frames);

    struct Band {
        std::atomic<f32> target_amplitude{0.0f};
        std::atomic<f32> frequency{160.0f};
        // Only touched by the audio thread
        f64 phase{0.0};
        f32 amplitude{0.0f};
    };

    struct Side {
        Band low;
        Band high;
        std::atomic<u64> last_update_ms{0};
    };

    std::array<Side, 2> sides{};

    std::mutex open_mutex;
    SDL_AudioStream* stream{};
    bool disabled{};
    bool logged_failure{};
    u64 next_retry_ms{};

    // Only touched by the audio thread
    std::vector<f32> buffer;
};

} // namespace InputCommon
