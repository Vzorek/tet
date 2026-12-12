#pragma once

#include "screen_json.hpp"
#include "ui.hpp"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch_xpt2046.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"

namespace bricks::tet::rg_box {

// Native widgets and panel access belong to this device, not the game adapter.
// init(), show(), service() and next() all run on the TET main task.
class Display {
  public:
    void init() {
        spi_bus_config_t bus{};
        bus.mosi_io_num = 13;
        bus.miso_io_num = -1;
        bus.sclk_io_num = 14;
        bus.quadwp_io_num = -1;
        bus.quadhd_io_num = -1;
        bus.max_transfer_sz = buffer_bytes;
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
        esp_lcd_panel_io_spi_config_t io{};
        io.cs_gpio_num = GPIO_NUM_15;
        io.dc_gpio_num = GPIO_NUM_2;
        io.spi_mode = 3;
        io.pclk_hz = 24000000;
        io.trans_queue_depth = 10;
        io.lcd_cmd_bits = 8;
        io.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io, &m_io));
        esp_lcd_panel_dev_config_t panel{};
        panel.reset_gpio_num = GPIO_NUM_NC;
        panel.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(m_io, &panel, &m_panel));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(m_panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(m_panel));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(m_panel, true));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(m_panel, true, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(m_panel, true));

        lv_init();
        lv_tick_set_cb([]() -> std::uint32_t { return esp_timer_get_time() / 1000; });
        m_display = lv_display_create(320, 240);
        if (!m_display)
            throw std::bad_alloc();
        // DMA owns these buffers until a transfer completes; the app owns the display for its lifetime.
        auto* first = heap_caps_malloc(buffer_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        auto* second = heap_caps_malloc(buffer_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!first || !second)
            throw std::bad_alloc();
        lv_display_set_color_format(m_display, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(m_display, first, second, buffer_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_user_data(m_display, this);
        lv_display_set_flush_cb(m_display, [](lv_display_t* display, const lv_area_t* area, std::uint8_t* pixels) {
            auto& self = *static_cast<Display*>(lv_display_get_user_data(display));
            lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
            ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(self.m_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels));
        });
        esp_lcd_panel_io_callbacks_t callbacks{};
        callbacks.on_color_trans_done = [](esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* context) {
            lv_display_flush_ready(static_cast<Display*>(context)->m_display);
            return false;
        };
        ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(m_io, &callbacks, this));
        init_touch();

        m_ui.init(m_display);
        gpio_config_t backlight{};
        backlight.pin_bit_mask = 1ULL << 21;
        backlight.mode = GPIO_MODE_OUTPUT;
        ESP_ERROR_CHECK(gpio_config(&backlight));
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_21, 1));
    }

    const Screen& screen() const { return m_ui.screen(); }

    void apply(const std::optional<std::string>& text) {
        try {
            show(decode_screen(text));
        } catch (const std::runtime_error& problem) {
            show({.title = "Display format error", .body = problem.what(), .card = {}});
        }
    }

    void show(Screen screen) { m_ui.show(std::move(screen)); }
    void update_shell(ShellState native, std::uint64_t now_ms) { m_ui.update_shell(std::move(native), now_ms); }

    bool settings_open() const { return m_ui.settings_open(); }
    void identifier(std::string value) { m_ui.identifier(std::move(value)); }
    std::optional<std::string> take_identifier() { return m_ui.take_identifier(); }
    void settings_saved(std::string value) { m_ui.settings_saved(std::move(value)); }
    void settings_error(const std::string& error) { m_ui.settings_error(error); }

    void service() { lv_timer_handler(); }

    /// Whether a finger is on the screen now, read from the touch controller beside LVGL's own reads.
    bool touched() {
        if (esp_lcd_touch_read_data(m_touch) != ESP_OK)
            return false;

        std::uint16_t x{}, y{};
        std::uint8_t count{};
        return esp_lcd_touch_get_coordinates(m_touch, &x, &y, nullptr, &count, 1) && count;
    }
    std::optional<std::string_view> next() { return m_ui.next(); }

  private:
    static constexpr int buffer_bytes = 320 * 16 * 2;
    UserInterface m_ui;
    esp_lcd_panel_io_handle_t m_io{};
    esp_lcd_panel_handle_t m_panel{};
    esp_lcd_touch_handle_t m_touch{};
    lv_display_t* m_display{};

    void init_touch() {
        spi_bus_config_t bus{};
        bus.mosi_io_num = 32;
        bus.miso_io_num = 39;
        bus.sclk_io_num = 25;
        bus.quadwp_io_num = -1;
        bus.quadhd_io_num = -1;
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
        esp_lcd_panel_io_spi_config_t io{};
        io.cs_gpio_num = GPIO_NUM_33;
        io.dc_gpio_num = GPIO_NUM_NC;
        io.spi_mode = 0;
        io.pclk_hz = 2000000;
        io.trans_queue_depth = 3;
        io.lcd_cmd_bits = 8;
        io.lcd_param_bits = 8;
        esp_lcd_panel_io_handle_t touch_io{};
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io, &touch_io));
        esp_lcd_touch_config_t config{};
        config.x_max = 240;
        config.y_max = 320;
        config.rst_gpio_num = GPIO_NUM_NC;
        config.int_gpio_num = GPIO_NUM_36;
        config.flags.swap_xy = true;
        ESP_ERROR_CHECK(esp_lcd_touch_new_spi_xpt2046(touch_io, &config, &m_touch));
        auto* input = lv_indev_create();
        if (!input)
            throw std::bad_alloc();
        lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(input, m_display);
        lv_indev_set_user_data(input, this);
        lv_indev_set_read_cb(input, [](lv_indev_t* input, lv_indev_data_t* data) {
            auto& self = *static_cast<Display*>(lv_indev_get_user_data(input));
            ESP_ERROR_CHECK(esp_lcd_touch_read_data(self.m_touch));
            std::uint16_t x{}, y{};
            std::uint8_t count{};
            const bool pressed = esp_lcd_touch_get_coordinates(self.m_touch, &x, &y, nullptr, &count, 1);
            data->state = pressed && count ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
            if (pressed && count) {
                data->point.x = x;
                data->point.y = y;
            }
        });
    }
};

} // namespace bricks::tet::rg_box
