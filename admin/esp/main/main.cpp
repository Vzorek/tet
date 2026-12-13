#include "bricks/admin/server.hpp"
#include "bricks/admin/journal_store.hpp"
#include "usb_console.hpp"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "mbedtls/base64.h"
#include <cstring>
#include <sys/stat.h>
#include <stdexcept>
extern "C" void app_main() {
    try {
        const std::string password = CONFIG_ADMIN_PASSWORD;
        const std::string ssid = CONFIG_ADMIN_SSID;
        if (ssid.empty() || ssid.size() > 32)
            throw std::runtime_error("Configure ADMIN_SSID (1-32 bytes)");

        if (password.size() < 12 || password.size() > 63)
            throw std::runtime_error("Configure ADMIN_PASSWORD (12-63 chars) before starting host");

        if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) < 2 * 1024 * 1024)
            throw std::runtime_error("Organizer host requires at least 2 MiB PSRAM");

        // Do not erase NVS or format an SD card automatically on any failure.
        ESP_ERROR_CHECK(nvs_flash_init());
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 1;
        slot.clk = static_cast<gpio_num_t>(CONFIG_ADMIN_SD_CLK);
        slot.cmd = static_cast<gpio_num_t>(CONFIG_ADMIN_SD_CMD);
        slot.d0 = static_cast<gpio_num_t>(CONFIG_ADMIN_SD_D0);
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
        esp_vfs_fat_sdmmc_mount_config_t mount{};
        mount.format_if_mount_failed = false;
        mount.max_files = 8;
        mount.allocation_unit_size = 16 * 1024;
        sdmmc_card_t* card;
        ESP_ERROR_CHECK(esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &mount, &card));
        if (mkdir("/sd/workspace", 0700) && errno != EEXIST)
            throw std::runtime_error("Cannot create SD workspace directory");

        bricks::admin::FileSlots slots("/sd/workspace");
        bricks::admin::JournalStore store(slots);
        if (store.transact("op=list").status != 200)
            throw std::runtime_error("SD workspace recovery failed");

        for (const auto* asset : {"index.html", "app.js", "style.css", "browser-store.js", "live.js", "setups.js", "core.js", "core.wasm"}) {
            struct stat info{};
            const auto path = std::string("/sd/web/") + asset;
            if (stat(path.c_str(), &info) || !S_ISREG(info.st_mode) || info.st_size <= 0)
                throw std::runtime_error("Copy the complete compiled admin web directory to SD /web first");
        }

        ESP_ERROR_CHECK(esp_netif_init());
        ESP_ERROR_CHECK(esp_event_loop_create_default());
        esp_netif_create_default_wifi_ap();
        wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&wifi));
        wifi_config_t ap{};
        memcpy(ap.ap.ssid, ssid.data(), ssid.size());
        strlcpy(reinterpret_cast<char*>(ap.ap.password), password.c_str(), sizeof(ap.ap.password));
        ap.ap.ssid_len = strlen(CONFIG_ADMIN_SSID);
        ap.ap.channel = 1;
        ap.ap.max_connection = 4;
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
        ap.ap.pmf_cfg.required = true;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
        ESP_ERROR_CHECK(esp_wifi_start());
        std::string credentials = "admin:" + password;
        unsigned char encoded[128];
        std::size_t length = 0;
        if (mbedtls_base64_encode(encoded, sizeof(encoded), &length,
                                  reinterpret_cast<const unsigned char*>(credentials.data()), credentials.size()))
            throw std::runtime_error("Cannot encode host credentials");

        auto console = usb_console();
        bricks::admin::RootProxy root(*console);
        bricks::admin::HttpServer server(store, "/sd/web", 80, &root, "192.168.4.1",
                                         "Basic " + std::string(reinterpret_cast<char*>(encoded), length));
        std::atomic_bool stop{false};
        ESP_LOGI("organizer", "Open http://192.168.4.1/?mode=service on the private AP; HTTP user admin");
        server.run(stop);
    } catch (const std::exception& e) {
        ESP_LOGE("organizer", "Host stopped: %s", e.what());
    }
}
