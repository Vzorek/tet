#pragma once

#include "bricks/tet/device_identifier.hpp"
#include "nvs.h"
#include <string>
#include <stdexcept>

namespace bricks::tet::rg_box {

class Settings {
  public:
    static std::string load_identifier() {
        Handle handle;
        const auto opened = nvs_open("tet", NVS_READONLY, &handle.value);
        if (opened == ESP_ERR_NVS_NOT_FOUND)
            return {};
        check(opened);
        char value[13]{};
        std::size_t size = sizeof(value);
        const auto read = nvs_get_str(handle.value, "identifier", value, &size);
        if (read == ESP_ERR_NVS_NOT_FOUND)
            return {};
        check(read);
        if (!valid_device_identifier(value))
            throw std::runtime_error("invalid stored box identifier");
        return value;
    }

    static void store_identifier(const std::string& value) {
        if (!valid_device_identifier(value))
            throw std::invalid_argument("identifier: use up to 12 letters, digits, '-' or '_'");
        Handle handle;
        check(nvs_open("tet", NVS_READWRITE, &handle.value));
        check(nvs_set_str(handle.value, "identifier", value.c_str()));
        check(nvs_commit(handle.value));
    }

  private:
    struct Handle {
        nvs_handle_t value = 0;
        ~Handle() { if (value) nvs_close(value); }
    };
    static void check(esp_err_t error) {
        if (error != ESP_OK)
            throw std::runtime_error(std::string("identifier NVS: ") + esp_err_to_name(error));
    }
};

} // namespace bricks::tet::rg_box
