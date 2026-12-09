#include "../devices/rg_box/main/settings.hpp"
#include <cassert>
#include <cstring>
#include <optional>
#include <iostream>

namespace {
std::optional<std::string> committed, pending;
bool fail_commit = false;
int handles = 0;
}
const char* esp_err_to_name(esp_err_t) { return "test storage failure"; }
esp_err_t nvs_open(const char* name, int, nvs_handle_t* out) {
    assert(std::string(name) == "tet");
    ++handles;
    *out = 1;
    return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t, const char* key, char* out, std::size_t* size) {
    assert(std::string(key) == "identifier");
    if (!committed) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < committed->size() + 1) return ESP_ERR_NVS_INVALID_LENGTH;
    std::memcpy(out, committed->c_str(), committed->size() + 1);
    *size = committed->size() + 1;
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t, const char* key, const char* value) {
    assert(std::string(key) == "identifier");
    pending = value;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t) {
    if (fail_commit) return ESP_FAIL;
    committed = pending;
    return ESP_OK;
}
void nvs_close(nvs_handle_t) { --handles; pending.reset(); }

int main() {
    using bricks::tet::rg_box::Settings;
    assert(Settings::load_identifier().empty());
    Settings::store_identifier("A-01");
    assert(handles == 0 && Settings::load_identifier() == "A-01");
    fail_commit = true;
    bool refused = false;
    try { Settings::store_identifier("B"); } catch (const std::runtime_error&) { refused = true; }
    assert(refused && handles == 0 && Settings::load_identifier() == "A-01");
    fail_commit = false;
    refused = false;
    try { Settings::store_identifier("a bad identifier"); } catch (const std::invalid_argument&) { refused = true; }
    assert(refused && handles == 0 && Settings::load_identifier() == "A-01");
    Settings::store_identifier("");
    assert(Settings::load_identifier().empty() && handles == 0);
    committed = "corrupt value";
    refused = false;
    try { Settings::load_identifier(); } catch (const std::runtime_error&) { refused = true; }
    assert(refused && handles == 0);
    std::cout << "rg_box persistent identifier tests passed\n";
}
