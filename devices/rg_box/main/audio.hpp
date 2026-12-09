#pragma once

#include "driver/dac_continuous.h"
#include "../wav.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <algorithm>
#include <cstdint>
#include <new>
#include <array>
#include <atomic>
#include <cstring>
#include <string_view>

extern const std::uint8_t accept_start[] asm("_binary_accept_wav_start");
extern const std::uint8_t accept_end[] asm("_binary_accept_wav_end");
extern const std::uint8_t beep_start[] asm("_binary_beep_wav_start");
extern const std::uint8_t beep_end[] asm("_binary_beep_wav_end");
extern const std::uint8_t drop_start[] asm("_binary_drop_wav_start");
extern const std::uint8_t drop_end[] asm("_binary_drop_wav_end");
extern const std::uint8_t error_start[] asm("_binary_error_wav_start");
extern const std::uint8_t error_end[] asm("_binary_error_wav_end");
extern const std::uint8_t points_start[] asm("_binary_points_wav_start");
extern const std::uint8_t points_end[] asm("_binary_points_wav_end");

namespace bricks::tet::rg_box {

// One permanent worker owns the DAC. Pending requests replace the one pending
// cue; playback never waits on or allocates tasks from the game/UI thread.
class Audio {
  public:
    void init() {
        for (const auto& asset : m_assets)
            (void)wav_pcm({asset.start, static_cast<std::size_t>(asset.end - asset.start)});
        dac_continuous_config_t config{};
        config.chan_mask = DAC_CHANNEL_MASK_CH1; // ESP32 GPIO26; GPIO25 is touch SCLK.
        config.desc_num = 4;
        config.buf_size = 512;
        config.freq_hz = 11025;
        config.clk_src = DAC_DIGI_CLK_SRC_APLL;
        config.chan_mode = DAC_CHANNEL_MODE_SIMUL;
        ESP_ERROR_CHECK(dac_continuous_new_channels(&config, &m_dac));
        m_queue = xQueueCreate(1, sizeof(const Asset*));
        if (!m_queue || xTaskCreate(worker, "rg_audio", 4096, this, 3, nullptr) != pdPASS)
            throw std::bad_alloc();
    }

    void play(std::string_view cue) {
        for (const auto& asset : m_assets) {
            if (cue == asset.name) {
                const auto* value = &asset;
                xQueueOverwrite(m_queue, &value);
                return;
            }
        }
    }

    bool busy() const { return m_busy.load() || uxQueueMessagesWaiting(m_queue) != 0; }
    bool failed() const { return m_failed.load(); }

  private:
    struct Asset { std::string_view name; const std::uint8_t* start; const std::uint8_t* end; };
    const std::array<Asset, 5> m_assets{{
        {"accept", accept_start, accept_end}, {"beep", beep_start, beep_end},
        {"drop", drop_start, drop_end}, {"error", error_start, error_end},
        {"points", points_start, points_end}
    }};
    dac_continuous_handle_t m_dac{};
    QueueHandle_t m_queue{};
    std::atomic<bool> m_busy{false};
    std::atomic<bool> m_failed{false};

    static void worker(void* context) { static_cast<Audio*>(context)->run(); }

    void run() {
        const Asset* asset;
        std::array<std::uint8_t, 256> buffer;
        while (true) {
            xQueueReceive(m_queue, &asset, portMAX_DELAY);
            m_busy = true;
            // Assets copied from routing-system: PCM mono, unsigned 8-bit, 11025 Hz,
            // canonical 44-byte WAV header. The asset test checks these invariants.
            bool ok = dac_continuous_enable(m_dac) == ESP_OK;
            const auto pcm = wav_pcm({asset->start, static_cast<std::size_t>(asset->end - asset->start)});
            const auto* cursor = pcm.data();
            const auto* end = cursor + pcm.size();
            while (ok && cursor < end) {
                const auto count = std::min<std::size_t>(buffer.size(), end - cursor);
                std::memcpy(buffer.data(), cursor, count);
                std::size_t written{};
                ok = dac_continuous_write(m_dac, buffer.data(), count, &written, 100) == ESP_OK && written == count;
                cursor += count;
            }
            buffer.fill(128); // unsigned PCM silence, including the final DMA tail.
            std::size_t written{};
            if (ok)
                ok = dac_continuous_write(m_dac, buffer.data(), buffer.size(), &written, 100) == ESP_OK;
            // Let the four DMA descriptors drain before disabling the channel.
            vTaskDelay(pdMS_TO_TICKS(100));
            if (dac_continuous_disable(m_dac) != ESP_OK)
                ok = false;
            if (!ok)
                m_failed = true;
            m_busy = false;
        }
    }
};

} // namespace bricks::tet::rg_box
