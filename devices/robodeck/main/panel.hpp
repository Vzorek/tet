#pragma once

#include "../screen.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace bricks::tet::robodeck {

/// Saturn v1.1.0's display link (saturn.kicad_pcb: J6 through RN5 and RN6; Jaculus-libraries saturn/src/index.ts).
struct PanelPins {
    static constexpr std::array<gpio_num_t, 4> data{GPIO_NUM_38, GPIO_NUM_39, GPIO_NUM_41, GPIO_NUM_45};
    static constexpr gpio_num_t clock = GPIO_NUM_3;
    static constexpr gpio_num_t select = GPIO_NUM_1; ///< Low while sending; a 10k pull-up on the board.
};

/**
 * The 64×64 HUB75 panel behind RoboticsBrno's RP-HUB75 board (an RP2350), which takes frames over a send-only QSPI link
 * (RP-HUB75 sw/fw/src/proto.h): a 16-word sync sequence, a mode (RGB888, width 64), then 64×64 pixels of 3 bytes (red,
 * green, blue). Sent as Jaculus-libraries' rphub75 sends it: SPI mode 0 at 20 MHz, least significant bit first, each
 * part its own transaction of at most 4092 bytes with the select line driven by hand. The RP2350 drops a transaction's
 * bytes past its last whole 4, so every part is a multiple of 4. It keeps showing the last frame it took.
 */
class Panel {
  public:
    static constexpr std::size_t side = Screen::side;

    /// `flipped` turns the picture by 180°, for a panel mounted the other way round (as `createSaturn(true)`).
    explicit Panel(bool flipped) : m_flipped(flipped) {
        m_head = static_cast<std::uint8_t*>(heap_caps_malloc(s_head_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        m_frame = static_cast<std::uint8_t*>(heap_caps_calloc(1, s_frame_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));

        if (!m_head || !m_frame)
            throw std::runtime_error("no memory for the panel's frame");

        static_assert(sizeof(s_sync) == 32);
        std::memcpy(m_head, s_sync.data(), sizeof(s_sync));
        // struct disp_mode: magic, flags (gamma correction on), format RGB888, brightness, width (little-endian), padding.
        const std::array<std::uint8_t, 8> mode{0xfb, 0x00, 0x09, 0xff, static_cast<std::uint8_t>(side), 0x00, 0x00, 0x00};
        std::memcpy(m_head + sizeof(s_sync), mode.data(), mode.size());

        gpio_config_t select{};
        select.pin_bit_mask = 1ULL << PanelPins::select;
        select.mode = GPIO_MODE_OUTPUT;
        ESP_ERROR_CHECK(gpio_config(&select));
        ESP_ERROR_CHECK(gpio_set_level(PanelPins::select, 1));

        spi_bus_config_t bus{};
        bus.data0_io_num = PanelPins::data[0];
        bus.data1_io_num = PanelPins::data[1];
        bus.data2_io_num = PanelPins::data[2];
        bus.data3_io_num = PanelPins::data[3];
        bus.sclk_io_num = PanelPins::clock;
        bus.data4_io_num = -1;
        bus.data5_io_num = -1;
        bus.data6_io_num = -1;
        bus.data7_io_num = -1;
        bus.max_transfer_sz = s_chunk_bytes;
        bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

        spi_device_interface_config_t device{};
        device.mode = 0;
        device.clock_speed_hz = 20'000'000;
        device.spics_io_num = -1;
        device.queue_size = 1;
        device.flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_TXBIT_LSBFIRST | SPI_DEVICE_RXBIT_LSBFIRST;
        ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &device, &m_device));
    }

    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;

    ~Panel() {
        spi_bus_remove_device(m_device);
        spi_bus_free(SPI2_HOST);
        heap_caps_free(m_frame);
        heap_caps_free(m_head);
    }

    /// The pixel at column `x` from the left and row `y` from the top, as the deck's front shows it, dimmed.
    void set(std::size_t x, std::size_t y, Colour colour) {
        // As rphub75's setPixel: the panel's own rows run down the deck's columns.
        const auto column = m_flipped ? side - 1 - y : y;
        const auto row = m_flipped ? x : side - 1 - x;
        auto* pixel = m_frame + 3 * (row * side + column);
        pixel[0] = dim(colour._red);
        pixel[1] = dim(colour._green);
        pixel[2] = dim(colour._blue);
    }

    /// Sends the frame as set so far; false if the link refused it.
    bool send() {
        if (!transmit(m_head, sizeof(s_sync)) || !transmit(m_head + sizeof(s_sync), s_head_bytes - sizeof(s_sync)))
            return false;

        for (std::size_t at = 0; at < s_frame_bytes; at += s_chunk_bytes)
            if (!transmit(m_frame + at, std::min(s_chunk_bytes, s_frame_bytes - at)))
                return false;

        return true;
    }

  private:
    /// RP-HUB75's disp_sync_seq, sent as little-endian words.
    static constexpr std::array<std::uint16_t, 16> s_sync{0xac92, 0x3bca, 0x41bf, 0x393d, 0xa74a, 0xae01,
                                                          0x155d, 0xfb70, 0xf681, 0x2f6d, 0x4931, 0x0fa3,
                                                          0x77bf, 0xd756, 0x26f9, 0x4eb6};
    static constexpr std::size_t s_head_bytes = 32 + 8;
    static constexpr std::size_t s_frame_bytes = 3 * side * side;
    static constexpr std::size_t s_chunk_bytes = 4092;
    /// Of 255, before the RP2350 squares each value for gamma: the panel's current at full white is not known.
    static constexpr std::uint8_t s_level = 128;

    bool m_flipped;
    spi_device_handle_t m_device = nullptr;
    std::uint8_t* m_head = nullptr;
    std::uint8_t* m_frame = nullptr;

    static std::uint8_t dim(std::uint8_t value) {
        return static_cast<std::uint8_t>(value * s_level / 255);
    }

    bool transmit(const std::uint8_t* bytes, std::size_t count) {
        spi_transaction_t transaction{};
        transaction.flags = SPI_TRANS_MODE_QIO;
        transaction.length = 8 * count;
        transaction.tx_buffer = bytes;

        gpio_set_level(PanelPins::select, 0);
        const auto result = spi_device_transmit(m_device, &transaction);
        gpio_set_level(PanelPins::select, 1);
        return result == ESP_OK;
    }
};

} // namespace bricks::tet::robodeck
