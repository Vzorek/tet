#pragma once
#include <stdexcept>
using esp_err_t = int;
inline constexpr esp_err_t ESP_OK = 0;
inline constexpr esp_err_t ESP_FAIL = -1;
#define ESP_ERROR_CHECK(call)                                                                                          \
    do {                                                                                                               \
        if ((call) != ESP_OK)                                                                                          \
            throw std::runtime_error("simulated ESP flash failure");                                                   \
    } while (false)
