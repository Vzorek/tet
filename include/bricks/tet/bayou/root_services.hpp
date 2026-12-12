#pragma once

#include "bricks/tet/full_session.hpp"
#include "bricks/tet/bayou/root_session.hpp"

#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace bricks::tet::bayou {

/**
 * Full-root POSIX storage integration: one archive file per owner history, `<session>-<owner>-<class>.bayou` in `directory`,
 * kept across restarts. The first history a session opens deletes the files of every other session, so that the archive
 * holds one session's histories, not every session's since it was wiped (docs/storage.md).
 */
inline RootSessionServices file_root_services(std::filesystem::path directory, LoadedGameLimits memory) {
    std::filesystem::create_directories(directory);
    return {.memory = memory,
            .open_history = [directory = std::move(directory), cleaned = std::make_shared<std::optional<std::uint32_t>>()](
                                SessionGame& game, const OwnerSessionConfig& config) {
                const auto session = std::to_string(config.epoch.epoch);

                if (*cleaned != config.epoch.epoch) {
                    std::error_code error;
                    std::vector<std::filesystem::path> earlier;

                    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
                        if (!entry.path().filename().string().starts_with(session + "-"))
                            earlier.push_back(entry.path());
                    }

                    for (const auto& path : earlier)
                        std::filesystem::remove(path, error);

                    *cleaned = config.epoch.epoch;
                }

                const auto name =
                    session + "-" + std::to_string(config.epoch.members[1]) + "-" + std::to_string(config.class_id) + ".bayou";
                return std::make_unique<RootSession>(game, directory / name, config);
            }};
}

} // namespace bricks::tet::bayou
