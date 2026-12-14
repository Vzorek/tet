#pragma once

#include "../screen.hpp"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_timer.h"

#include <cstdint>
#include <mutex>
#include <span>

namespace bricks::tet::logic {

/**
 * The board's piezo, a passive one that sounds at the frequency it is driven at. Driven as Logic_library's Buzzer.cpp
 * drives it: LEDC timer 0 and channel 0, 10 bits, half duty for a tone at full volume and none for silence. `play`
 * returns at once; an esp_timer starts each next tone, so a render never waits for a sound. A tone that `hold` holds
 * sounds whenever nothing plays: a sound plays over it, and it comes back after.
 */
class Buzzer {
  public:
    explicit Buzzer(gpio_num_t pin) {
        ledc_timer_config_t timer{};
        timer.speed_mode = LEDC_LOW_SPEED_MODE;
        timer.duty_resolution = LEDC_TIMER_10_BIT;
        timer.timer_num = LEDC_TIMER_0;
        timer.freq_hz = 2000;
        timer.clk_cfg = LEDC_AUTO_CLK;
        ESP_ERROR_CHECK(ledc_timer_config(&timer));

        ledc_channel_config_t channel{};
        channel.gpio_num = pin;
        channel.speed_mode = LEDC_LOW_SPEED_MODE;
        channel.channel = LEDC_CHANNEL_0;
        channel.timer_sel = LEDC_TIMER_0;
        channel.duty = 0;
        ESP_ERROR_CHECK(ledc_channel_config(&channel));

        const esp_timer_create_args_t next{
            .callback = [](void* self) { static_cast<Buzzer*>(self)->advance(); },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "buzzer",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&next, &m_timer));
    }

    Buzzer(const Buzzer&) = delete;
    Buzzer& operator=(const Buzzer&) = delete;

    /// Plays `tones` in place of whatever plays now.
    void play(std::span<const Tone> tones) {
        {
            std::lock_guard lock(m_mutex);
            m_melody.play(tones, now_ms());
        }

        advance();
    }

    /// Holds `hz` at `volume` (0 to 100) until the next; 0 Hz: none.
    void hold(std::uint16_t hz, std::uint8_t volume) {
        {
            std::lock_guard lock(m_mutex);
            m_held_hz = hz;
            m_held_duty = static_cast<std::uint32_t>(s_duty * volume / 100);
        }

        advance();
    }

    bool busy() {
        std::lock_guard lock(m_mutex);
        return m_melody.busy();
    }

  private:
    static constexpr std::uint32_t s_duty = 512; ///< Half of 10 bits, as Logic_library's: the loudest square wave.

    std::mutex m_mutex;
    Melody m_melody;
    esp_timer_handle_t m_timer = nullptr;
    std::uint16_t m_hz = 0;
    std::uint32_t m_duty = 0;
    std::uint16_t m_held_hz = 0;
    std::uint32_t m_held_duty = s_duty;

    static std::uint64_t now_ms() {
        return static_cast<std::uint64_t>(esp_timer_get_time() / 1000);
    }

    /// Sets the piezo to the step sounding now, and wakes at its end. From `play`, and from the timer's task.
    void advance() {
        std::lock_guard lock(m_mutex);
        const auto now = now_ms();
        const auto step = m_melody.at(now);
        // A sound plays over the held tone, which sounds again once the sound is done.
        const auto playing = m_melody.busy();
        const auto hz = playing ? step._hz : m_held_hz;
        const auto duty = hz == 0 ? 0 : playing ? s_duty : m_held_duty;

        if (hz != m_hz || duty != m_duty) {
            if (hz != 0)
                ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, hz));

            ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty));
            ESP_ERROR_CHECK_WITHOUT_ABORT(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
            m_hz = hz;
            m_duty = duty;
        }

        esp_timer_stop(m_timer); // Not running is fine.

        if (step._until_ms)
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_timer_start_once(m_timer, (*step._until_ms - now) * 1000));
    }
};

} // namespace bricks::tet::logic
