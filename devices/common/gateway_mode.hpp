#pragma once
// A board as the radio of a full root on a computer (`gateway 1`, kept in NVS; docs/full-root.md#on-a-computer): it runs no
// Node, keeps its mesh, and carries the root's messages over its serial console (bricks/tet/radio/gateway.hpp). Shared by
// the firmwares that offer it; each gives its console, its radio's test aids and its status fields.
#include "bricks/tet/format.hpp"
#include "bricks/tet/radio/gateway.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "recovery.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace bricks::tet::gateway_mode {

/// A mesh that sends nothing while the board is isolated (`isolate 1`), as the device's own sends do not.
template <class Mesh> struct Gated {
    Mesh& mesh;
    const bool& isolated;

    bool writable(std::uint8_t priority) const {
        return mesh.writable(priority);
    }

    disnet::mesh::SendResult send(const disnet::mesh::SendOptions& options, std::span<const std::uint8_t> bytes) {
        return isolated ? disnet::mesh::SendResult::Queued : mesh.send(options, bytes);
    }

    template <class Handler> void poll(std::uint64_t now, Handler&& handler) {
        mesh.poll(now, std::forward<Handler>(handler));
    }
};

/// What a firmware lends the gateway.
template <class Network> struct Parts {
    Network& network;          ///< The mesh, as the board sends: `writable(priority)`, `send`, `poll`.
    std::uint64_t mac;
    const char* type;          ///< The device type, which the root on the computer takes as its own.
    std::function<std::uint64_t()> now_ms;
    std::function<AirHeard()> air;
    /// Reads what the console has, without waiting: the count, or 0.
    std::function<int(char* buffer, int size)> read;
    /// Its own commands (`gateway`, `restart`, test aids): the answer's result, or nothing for a command it has not.
    std::function<std::optional<std::uint64_t>(const std::string& line)> command;
    /// `status` fields of the firmware's own, after the gateway's.
    std::function<std::string()> status;
};

/// The gateway's loop, in place of the device's: mesh, console, queue, every `firmware_loop_ms`.
template <class Network> [[noreturn]] void run(Parts<Network> parts) {
    gateway::Board<Network> board(parts.network, [](std::string_view line) {
        std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
    });
    std::string line;
    unsigned received = 0;

    const auto execute = [&] {
        const auto now = parts.now_ms();

        if (board.command(line, now, {.mac = parts.mac, .type = parts.type, .air = parts.air()}))
            return;

        const auto verb = line.substr(0, line.find(' '));

        if (verb.empty())
            return;

        if (verb == "status") {
            std::printf("TET STATUS mac=%012llx root=0 gateway=1 format=%u computer=%d received=%u free=%u dropped=%llu uptime=%llu "
                        "%s\n",
                        static_cast<unsigned long long>(parts.mac), static_cast<unsigned>(format_version),
                        board.computer(), received,
                        static_cast<unsigned>(board.free()), static_cast<unsigned long long>(board.dropped()),
                        static_cast<unsigned long long>(now), parts.status().c_str());
            return;
        }

        try {
            if (const auto result = parts.command(line))
                std::printf("TET OK %s %llx\n", verb.c_str(), static_cast<unsigned long long>(*result));
            else
                std::printf("TET ERROR %s: this board is the radio of a root on a computer (gateway 0 ends it)\n",
                            verb.c_str());
        } catch (const std::exception& error) {
            std::printf("TET ERROR %s: %s\n", verb.c_str(), error.what());
        }
    };

    recovery::watch();

    while (true) {
        recovery::feed();
        const auto now = parts.now_ms();
        parts.network.poll(now, [&](const disnet::mesh::Received& message) {
            ++received;
            board.heard(message);
        });

        char buffer[256];
        int count;

        while ((count = parts.read(buffer, sizeof(buffer))) > 0) {
            for (int i = 0; i < count; ++i) {
                if (buffer[i] == '\n') {
                    execute();
                    line.clear();
                } else if (line.size() < gateway::line_bytes) {
                    line += buffer[i];
                }
            }
        }

        board.poll(parts.now_ms());
        std::fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(firmware_loop_ms));
    }
}

} // namespace bricks::tet::gateway_mode
