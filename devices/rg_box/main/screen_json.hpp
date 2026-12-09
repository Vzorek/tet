#pragma once

#include "../interaction.hpp"
#include "cJSON.h"
#include <memory>
#include <stdexcept>

namespace bricks::tet::rg_box {

// Explicit JSON envelope; plain text remains useful for existing generic adapters.
// A malformed envelope must replace the old controls, never leave them actionable.
inline Screen decode_screen(const std::optional<std::string>& text) {
    if (!text)
        return {.title = "TET", .body = "Waiting for a game"};
    if (text->size() > 4096)
        throw std::runtime_error("screen exceeds 4096 bytes");
    const auto start = text->find_first_not_of(" \t\r\n");
    if (start == std::string::npos || (*text)[start] != '{')
        return {.title = {}, .body = *text};
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_ParseWithOpts(text->c_str(), nullptr, true), cJSON_Delete);
    if (!json || !cJSON_IsObject(json.get()))
        throw std::runtime_error("invalid screen JSON");
    const auto string = [](const cJSON* object, const char* key, std::size_t limit) -> std::string {
        const auto* value = cJSON_GetObjectItemCaseSensitive(object, key);
        if (!value)
            return {};
        if (!cJSON_IsString(value) || std::char_traits<char>::length(value->valuestring) > limit)
            throw std::runtime_error("invalid screen text");
        return value->valuestring;
    };
    const auto* version = cJSON_GetObjectItemCaseSensitive(json.get(), "rg_box");
    if (!cJSON_IsNumber(version) || version->valuedouble != 1)
        throw std::runtime_error("unsupported screen version");
    Screen screen{.title = string(json.get(), "title", 80), .body = string(json.get(), "body", 2048)};
    const auto read_buttons = [&](const cJSON* object, std::array<Button, 3>& target) {
        const auto* buttons = cJSON_GetObjectItemCaseSensitive(object, "buttons");
        if (buttons && !cJSON_IsObject(buttons))
            throw std::runtime_error("buttons must be an object");
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const auto* button = cJSON_GetObjectItemCaseSensitive(buttons, inputs[i].data());
            if (!button)
                continue;
            if (!cJSON_IsObject(button))
                throw std::runtime_error("button must be an object");
            target[i].label = string(button, "label", 24);
            const auto* enabled = cJSON_GetObjectItemCaseSensitive(button, "enabled");
            if (enabled && !cJSON_IsBool(enabled))
                throw std::runtime_error("enabled must be a boolean");
            target[i].enabled = !enabled || cJSON_IsTrue(enabled);
        }
    };
    read_buttons(json.get(), screen.buttons);
    const auto* popup = cJSON_GetObjectItemCaseSensitive(json.get(), "popup");
    if (popup) {
        if (!cJSON_IsObject(popup))
            throw std::runtime_error("popup must be an object");
        screen.popup = Popup{.title = string(popup, "title", 80), .body = string(popup, "body", 2048)};
        read_buttons(popup, screen.popup->buttons);
    }
    const auto* status = cJSON_GetObjectItemCaseSensitive(json.get(), "status");
    if (status) {
        if (!cJSON_IsObject(status))
            throw std::runtime_error("status must be an object");
        screen.status.label = string(status, "label", 12);
        const auto* countdown = cJSON_GetObjectItemCaseSensitive(status, "countdownSeconds");
        if (countdown) {
            if (!cJSON_IsNumber(countdown) || countdown->valuedouble < 0 || countdown->valuedouble > UINT32_MAX
                || countdown->valuedouble != static_cast<std::uint32_t>(countdown->valuedouble))
                throw std::runtime_error("countdownSeconds must be a nonnegative u32 integer");
            screen.status.countdown_seconds = static_cast<std::uint32_t>(countdown->valuedouble);
        }
    }
    const auto* card = cJSON_GetObjectItemCaseSensitive(json.get(), "card");
    if (card) {
        if (!cJSON_IsArray(card) || cJSON_GetArraySize(card) > 8)
            throw std::runtime_error("card must have at most eight steps");
        screen.card.clear();
        unsigned attempts = 0;
        const cJSON* step;
        cJSON_ArrayForEach(step, card) {
            if (!cJSON_IsObject(step))
                throw std::runtime_error("invalid card step");
            CardStep out;
            const auto* inputs = cJSON_GetObjectItemCaseSensitive(step, "try");
            if (!cJSON_IsArray(inputs) || cJSON_GetArraySize(inputs) < 1 || cJSON_GetArraySize(inputs) > 8)
                throw std::runtime_error("card step needs one to eight inputs");
            const cJSON* input;
            cJSON_ArrayForEach(input, inputs) {
                if (!cJSON_IsString(input) || !*input->valuestring || std::char_traits<char>::length(input->valuestring) > 32)
                    throw std::runtime_error("invalid card input");
                out.inputs.emplace_back(input->valuestring);
            }
            const auto* repeat = cJSON_GetObjectItemCaseSensitive(step, "repeat");
            if (repeat) {
                if (!cJSON_IsNumber(repeat) || repeat->valuedouble < 1 || repeat->valuedouble > 8
                    || repeat->valuedouble != repeat->valueint)
                    throw std::runtime_error("card repeat must be 1..8");
                out.repeat = repeat->valueint;
            }
            attempts += out.repeat * out.inputs.size();
            if (attempts > 64)
                throw std::runtime_error("card plan exceeds 64 attempts");
            screen.card.push_back(std::move(out));
        }
    }
    const auto* sound = cJSON_GetObjectItemCaseSensitive(json.get(), "sound");
    if (sound) {
        if (!cJSON_IsObject(sound))
            throw std::runtime_error("invalid sound");
        screen.sound = {string(sound, "cue", 16), string(sound, "id", 64)};
        const auto& cue = screen.sound.cue;
        if (screen.sound.id.empty() || (cue != "accept" && cue != "beep" && cue != "drop" && cue != "error" && cue != "points"))
            throw std::runtime_error("invalid sound cue or id");
    }
    return screen;
}

} // namespace bricks::tet::rg_box
