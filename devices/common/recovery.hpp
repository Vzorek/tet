#pragma once
// How every device's main.cpp recovers (docs/devices.md#recovery): NVS that cannot be read, an exception that reaches the
// main loop, and a main task that hangs.
#include "bricks/tet/hardware.hpp"

#include "esp_err.h"
#include "esp_task_wdt.h"
#include "nvs_flash.h"

#include <cstdio>
#include <exception>
#include <new>

namespace bricks::tet::recovery {

/// NVS, erased and made anew when it has no free page or was written by a newer format, as ESP-IDF's examples do. The
/// device then forgets its root setting, class and name, which the console sets again.
inline void init_nvs() {
    auto result = nvs_flash_init();

    if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // Named here: the firmwares leave out ESP-IDF's table of error names (CONFIG_ESP_ERR_TO_NAME_LOOKUP=n).
        std::printf("TET NVS %s: erased\n",
                    result == ESP_ERR_NVS_NO_FREE_PAGES ? "ESP_ERR_NVS_NO_FREE_PAGES" : "ESP_ERR_NVS_NEW_VERSION_FOUND");
        ESP_ERROR_CHECK(nvs_flash_erase());
        result = nvs_flash_init();
    }

    ESP_ERROR_CHECK(result);
}

/// From now on the task watchdog restarts the device if the calling task does not `feed` it for
/// CONFIG_ESP_TASK_WDT_TIMEOUT_S (with CONFIG_ESP_TASK_WDT_PANIC). The journal's replay at boot makes a restart cheap.
inline void watch() {
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));
}

/// Once each pass of the main loop.
inline void feed() {
    esp_task_wdt_reset();
}

/// Before work longer than the watchdog allows that ends in a restart, such as erasing the journal for `wipe`.
inline void unwatch() {
    esp_task_wdt_delete(nullptr);
}

/**
 * An exception that reached the main loop, from `error`: printed as `TET FAIL`, and the game on this device stopped by the
 * hard error `Memory` for a failed allocation, else `Internal`, until a new session. Throws nothing.
 *
 * Not a restart: an exception that escapes the node is most often a mistake that the same input makes again, and the replay
 * after a restart would feed it that input again, a loop of restarts that shows nothing. A hard error stays on the screen and
 * in the failure log; the watchdog restarts what hangs.
 */
template <class Node> void failed(Node& node, std::exception_ptr error) noexcept {
    auto code = Error::Internal;
    const char* what = "unknown exception";

    try {
        std::rethrow_exception(error);
    } catch (const std::bad_alloc& thrown) {
        code = Error::Memory;
        what = thrown.what();
    } catch (const std::exception& thrown) {
        what = thrown.what();
    } catch (...) {
    }

    std::printf("TET FAIL %s\n", what);
    std::fflush(stdout);

    try {
        node.stop(code, what);
    } catch (...) {
    }
}

} // namespace bricks::tet::recovery
