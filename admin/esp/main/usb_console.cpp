#include "usb_console.hpp"
#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include <atomic>
#include <stdexcept>
namespace {
StreamBufferHandle_t incoming;
cdc_acm_dev_hdl_t device = nullptr;
std::atomic_bool failed{false};
void daemon(void*) {
    for (;;) {
        std::uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
    }
}

bool received(const std::uint8_t* bytes, std::size_t count, void*) {
    if (xStreamBufferSend(incoming, bytes, count, 0) != count)
        failed = true;

    return true;
}

void event(const cdc_acm_host_dev_event_data_t* ev, void*) {
    if (ev->type == CDC_ACM_HOST_DEVICE_DISCONNECTED || ev->type == CDC_ACM_HOST_ERROR)
        failed = true;
}
} // namespace
std::unique_ptr<bricks::admin::StreamConsole> usb_console() {
    incoming = xStreamBufferCreate(8192, 1);
    if (!incoming)
        throw std::runtime_error("Cannot allocate USB receive buffer");

    usb_host_config_t host{};
    host.intr_flags = ESP_INTR_FLAG_LEVEL1;
    ESP_ERROR_CHECK(usb_host_install(&host));
    if (xTaskCreate(daemon, "usb-events", 4096, nullptr, 20, nullptr) != pdPASS)
        throw std::runtime_error("Cannot start USB host");

    cdc_acm_host_driver_config_t driver{};
    driver.driver_task_stack_size = 4096;
    driver.driver_task_priority = 10;
    driver.xCoreID = 0;
    ESP_ERROR_CHECK(cdc_acm_host_install(&driver));
    return std::make_unique<bricks::admin::StreamConsole>(
        [](bool write, std::uint8_t* bytes, std::size_t count, int timeout) -> int {
            if (failed)
                return -1;

            if (!device) {
                cdc_acm_host_device_config_t config{};
                config.connection_timeout_ms = 1000;
                config.out_buffer_size = 1024;
                config.in_buffer_size = 1024;
                config.event_cb = event;
                config.data_cb = received;
                if (cdc_acm_host_open(0x303a, 0x1001, 0, &config, &device) != ESP_OK)
                    return -1;
            }

            if (write)
                return cdc_acm_host_data_tx_blocking(device, bytes, count, timeout) == ESP_OK ? static_cast<int>(count)
                                                                                              : -1;

            const auto n = xStreamBufferReceive(incoming, bytes, count, pdMS_TO_TICKS(timeout));
            return failed ? -1 : static_cast<int>(n);
        },
        // After an unplugged or failed root: the next transfer opens the device again.
        [] {
            if (device)
                cdc_acm_host_close(device);

            device = nullptr;
            xStreamBufferReset(incoming);
            failed = false;
        });
}
