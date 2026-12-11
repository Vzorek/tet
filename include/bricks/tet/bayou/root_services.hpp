#pragma once

#include "bricks/tet/full_session.hpp"
#include "bricks/tet/bayou/root_session.hpp"

namespace bricks::tet::bayou {

/** Full-root POSIX storage integration. Keep archive directories across process restarts. */
inline RootSessionServices file_root_services(std::filesystem::path directory, LoadedGameLimits memory) {
    std::filesystem::create_directories(directory);
    return {.memory = memory,
            .open_history = [directory = std::move(directory)](SessionGame& game, const OwnerSessionConfig& config) {
                const auto name = std::to_string(config.epoch.epoch) + "-" + std::to_string(config.epoch.members[1]) +
                                  "-" + std::to_string(config.class_id) + ".bayou";
                return std::make_unique<RootSession>(game, directory / name, config);
            }};
}

} // namespace bricks::tet::bayou
