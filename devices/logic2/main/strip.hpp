#pragma once

#include "../screen.hpp"

#include "driver/rmt_tx.h"
#include "esp_err.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bricks::tet::logic2 {

/// A chain of WS2812 LEDs (colours in G, R, B order). Sent by the RMT, as
/// devices/common/blink_leds.hpp sends the semaphore's.
class Strip {
  public:
    /// With `dma`, the RMT reads the frame by DMA, for chains too long to refill from interrupts.
    Strip(gpio_num_t pin, std::size_t count, bool dma) : m_bytes(3 * count) {
        const rmt_tx_channel_config_t channel{.gpio_num = pin,
                                              .clk_src = RMT_CLK_SRC_DEFAULT,
                                              .resolution_hz = 10'000'000,
                                              .mem_block_symbols = dma ? std::size_t{1024} : s_symbols,
                                              .trans_queue_depth = 1,
                                              .intr_priority = 0,
                                              .flags = {.invert_out = 0, .with_dma = dma, .allow_pd = 0, .init_level = 0}};
        ESP_ERROR_CHECK(rmt_new_tx_channel(&channel, &m_channel));

        // In ticks of 0.1 us. A bit is 1.2 us, high for 0.3 us or 0.9 us.
        rmt_bytes_encoder_config_t encoder{};
        encoder.bit0 = {.duration0 = 3, .level0 = 1, .duration1 = 9, .level1 = 0};
        encoder.bit1 = {.duration0 = 9, .level0 = 1, .duration1 = 3, .level1 = 0};
        encoder.flags.msb_first = 1;
        ESP_ERROR_CHECK(rmt_new_bytes_encoder(&encoder, &m_encoder));
        ESP_ERROR_CHECK(rmt_enable(m_channel));
    }

    /// Sends each LED its colour, in wiring order, dimmed to at most `s_level` of 255. As many as the strip has.
    void show(std::span<const Colour> colours) {
        // The last frame was sent long ago (at most 3 ms for 100 LEDs); the bytes are the driver's until then.
        if (rmt_tx_wait_all_done(m_channel, 10) != ESP_OK)
            return;

        for (std::size_t i = 0; i < colours.size() && 3 * i < m_bytes.size(); ++i) {
            m_bytes[3 * i] = dim(colours[i]._green);
            m_bytes[3 * i + 1] = dim(colours[i]._red);
            m_bytes[3 * i + 2] = dim(colours[i]._blue);
        }

        const rmt_transmit_config_t config{};
        ESP_ERROR_CHECK_WITHOUT_ABORT(rmt_transmit(m_channel, m_encoder, m_bytes.data(), m_bytes.size(), &config));
    }

  private:
    static constexpr std::uint8_t s_level = 32; ///< As 100 LEDs at full white take more than the board has.
    static constexpr std::size_t s_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;

    rmt_channel_handle_t m_channel = nullptr;
    rmt_encoder_handle_t m_encoder = nullptr;
    std::vector<std::uint8_t> m_bytes;

    static std::uint8_t dim(std::uint8_t value) {
        return static_cast<std::uint8_t>(value * s_level / 255);
    }
};

} // namespace bricks::tet::logic2
