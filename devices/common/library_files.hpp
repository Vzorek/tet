#pragma once
// The library's files on a board: the LittleFS partition `tet_lib`, mounted at /tet_lib when first used
// (docs/storage.md#partitions). A partition that does not mount, such as an erased one, is formatted.

#include "bricks/tet/file_store.hpp"

#include "esp_littlefs.h"

#include <stdexcept>
#include <string>

namespace bricks::tet::devices {

class LittleFsFiles final : public DirectoryFileStore {
  public:
    LittleFsFiles() : DirectoryFileStore(mount_point, 0) {}

    std::size_t free_bytes() override {
        prepare();
        std::size_t total = 0;
        std::size_t used = 0;

        if (esp_littlefs_info(label, &total, &used) != ESP_OK)
            throw std::runtime_error("cannot read the library's free space");

        return total > used ? total - used : 0;
    }

  protected:
    void prepare() override {
        if (m_mounted)
            return;

        esp_vfs_littlefs_conf_t config{};
        config.base_path = mount_point;
        config.partition_label = label;
        config.format_if_mount_failed = true;

        if (esp_vfs_littlefs_register(&config) != ESP_OK)
            throw std::runtime_error("cannot mount the library partition tet_lib");

        m_mounted = true;
    }

  private:
    static constexpr const char* mount_point = "/tet_lib";
    static constexpr const char* label = "tet_lib";

    bool m_mounted = false;
};

/// The one store, mounted at its first use, so that a recovery boot that never reads the library never mounts it.
inline LittleFsFiles& library_files() {
    static LittleFsFiles files;
    return files;
}

} // namespace bricks::tet::devices
