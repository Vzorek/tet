#pragma once

#include "driver/rmt_tx.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace bricks::tet {

/**
 * The board's chain of WS2812 LEDs, flashed white for 5 s when the organizer looks for the device
 * (tet/docs/distribution.md#linking-by-hand). Otherwise it leaves them alone, dark. Never asks the game anything.
 */
template <std::size_t Count> class BlinkLeds {
  public:
    explicit BlinkLeds(gpio_num_t pin) {
        const rmt_tx_channel_config_t channel{.gpio_num = pin,
                                              .clk_src = RMT_CLK_SRC_DEFAULT,
                                              .resolution_hz = 10'000'000,
                                              .mem_block_symbols = s_symbols,
                                              .trans_queue_depth = 1,
                                              .intr_priority = 0,
                                              .flags = {}};
        ESP_ERROR_CHECK(rmt_new_tx_channel(&channel, &m_channel));

        // In ticks of 0.1 us. A bit is 1.2 us, high for 0.3 us or 0.9 us.
        rmt_bytes_encoder_config_t encoder{};
        encoder.bit0 = {.duration0 = 3, .level0 = 1, .duration1 = 9, .level1 = 0};
        encoder.bit1 = {.duration0 = 9, .level0 = 1, .duration1 = 3, .level1 = 0};
        encoder.flags.msb_first = 1;
        ESP_ERROR_CHECK(rmt_new_bytes_encoder(&encoder, &m_encoder));
        ESP_ERROR_CHECK(rmt_enable(m_channel));
        show(0);
    }

    void start(std::uint64_t now_ms) {
        m_until_ms = now_ms + s_blink_ms;
    }

    /// Every pass of the main loop. Dark is sent once more than needed, should the radio have disturbed a frame.
    void poll(std::uint64_t now_ms) {
        const auto phase = now_ms / s_phase_ms;

        if (phase == m_phase || now_ms >= m_until_ms + 2 * s_phase_ms)
            return;

        m_phase = phase;
        show(now_ms < m_until_ms && phase % 2 == 0 ? s_level : 0);
    }

  private:
    static constexpr std::uint64_t s_blink_ms = 5000;
    static constexpr std::uint64_t s_phase_ms = 250;
    static constexpr std::uint8_t s_level = 32; ///< Of 255: as 12 LEDs at full white take more than a board has.
    static constexpr std::size_t s_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;

    rmt_channel_handle_t m_channel = nullptr;
    rmt_encoder_handle_t m_encoder = nullptr;
    std::array<std::uint8_t, 3 * Count> m_bytes{};
    std::uint64_t m_until_ms = 0;
    std::uint64_t m_phase = 0;

    void show(std::uint8_t level) {
        // The last frame was sent long ago (at most 0.4 ms); the bytes are the driver's until then.
        if (rmt_tx_wait_all_done(m_channel, 10) != ESP_OK)
            return;

        m_bytes.fill(level);
        const rmt_transmit_config_t config{};
        ESP_ERROR_CHECK_WITHOUT_ABORT(rmt_transmit(m_channel, m_encoder, m_bytes.data(), m_bytes.size(), &config));
    }
};

} // namespace bricks::tet
