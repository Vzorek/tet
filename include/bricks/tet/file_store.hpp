#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace bricks::tet {

/**
 * @brief The files of the library (docs/storage.md#the-library): flat names in one folder, each written whole.
 *
 * On a board a LittleFS partition holds them; on a computer a folder; in tests memory. Free space is counted in blocks,
 * as LittleFS counts it: a file takes whole blocks.
 */
class FileStore {
  public:
    struct Entry {
        std::string name;
        std::size_t size;
    };

    virtual ~FileStore() = default;

    /// Every file, in no particular order.
    virtual std::vector<Entry> list() = 0;

    /**
     * @brief Read up to `out.size()` bytes from `offset`.
     * @return How many were read: fewer at the file's end.
     * @throws std::runtime_error If the file is missing or cannot be read.
     */
    virtual std::size_t read(const std::string& name, std::size_t offset, std::span<std::uint8_t> out) = 0;

    /**
     * @brief Make the file `name` hold `bytes`, durably once this returns.
     * @throws std::runtime_error If it failed, such as when there is no room. The file may then be left part written.
     */
    virtual void write(const std::string& name, std::span<const std::uint8_t> bytes) = 0;

    /// Put `from` in the place of `to`, atomically: after a power cut either is there whole.
    virtual void rename(const std::string& from, const std::string& to) = 0;

    /// Remove the file if it is there.
    virtual void remove(const std::string& name) = 0;

    /// Bytes free, as whole blocks.
    virtual std::size_t free_bytes() = 0;

    virtual std::size_t block_size() const = 0;
};

/// The block model of LittleFS that the host stores count by: a file takes whole blocks less the pointers each holds,
/// at least one; the superblock and the root folder take two.
struct BlockModel {
    static constexpr std::size_t pointer_bytes = 32; ///< At most 8 skip-list pointers per block, below 256 blocks a file.

    std::size_t capacity;
    std::size_t block = 4096;

    std::size_t blocks(std::size_t size) const {
        return std::max<std::size_t>(1, (size + block - pointer_bytes - 1) / (block - pointer_bytes));
    }

    std::size_t free(std::size_t used_blocks) const {
        const auto total = capacity / block;
        return total > used_blocks + 2 ? (total - used_blocks - 2) * block : 0;
    }
};

/**
 * @brief The library's files in memory, for tests and the simulator. A copy is a copy of the files.
 *
 * `writes_until_failure` cuts the power after that many changes: the next write leaves half its file, a rename or
 * removal does nothing, and each throws, as does every change after it while `_off`.
 */
class MemoryFileStore final : public FileStore {
  public:
    std::map<std::string, std::vector<std::uint8_t>> _files;
    int writes_until_failure = -1;
    bool _off = false; ///< The power was cut; set it back to restart.

    explicit MemoryFileStore(std::size_t capacity, std::size_t block = 4096) : m_model{.capacity = capacity, .block = block} {}

    std::vector<Entry> list() override {
        std::vector<Entry> out;

        for (const auto& [name, bytes] : _files)
            out.push_back({.name = name, .size = bytes.size()});

        return out;
    }

    std::size_t read(const std::string& name, std::size_t offset, std::span<std::uint8_t> out) override {
        const auto it = _files.find(name);

        if (it == _files.end())
            throw std::runtime_error("no file " + name);

        const auto& bytes = it->second;
        const auto count = offset < bytes.size() ? std::min(out.size(), bytes.size() - offset) : 0;
        std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(std::min(offset, bytes.size())), count, out.begin());
        return count;
    }

    void write(const std::string& name, std::span<const std::uint8_t> bytes) override {
        const auto old = _files.contains(name) ? m_model.blocks(_files[name].size()) : 0;

        if (m_model.free(used() - old) < m_model.blocks(bytes.size()) * m_model.block)
            throw std::runtime_error("no room for " + name);

        if (const bool was_off = _off; cut()) {
            if (!was_off)
                _files[name].assign(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2));

            throw std::runtime_error("power cut");
        }

        _files[name].assign(bytes.begin(), bytes.end());
    }

    void rename(const std::string& from, const std::string& to) override {
        const auto it = _files.find(from);

        if (it == _files.end())
            throw std::runtime_error("no file " + from);

        if (cut())
            throw std::runtime_error("power cut");

        auto bytes = std::move(it->second);
        _files.erase(it);
        _files[to] = std::move(bytes);
    }

    void remove(const std::string& name) override {
        if (!_files.contains(name))
            return;

        if (cut())
            throw std::runtime_error("power cut");

        _files.erase(name);
    }

    std::size_t free_bytes() override {
        return m_model.free(used());
    }

    std::size_t block_size() const override {
        return m_model.block;
    }

  private:
    BlockModel m_model;

    std::size_t used() const {
        std::size_t out = 0;

        for (const auto& [name, bytes] : _files)
            out += m_model.blocks(bytes.size());

        return out;
    }

    bool cut() {
        if (!_off && writes_until_failure >= 0)
            _off = writes_until_failure-- == 0;

        return _off;
    }
};

/**
 * @brief The library's files in a folder, through POSIX calls: a folder on a computer, or a mounted LittleFS partition
 * on a board (which overrides `free_bytes` with what LittleFS counts). Each write is synced before it returns.
 */
class DirectoryFileStore : public FileStore {
  public:
    /// The folder must exist when the store is first used. `capacity` bounds the files, by the block model.
    DirectoryFileStore(std::string directory, std::size_t capacity, std::size_t block = 4096)
        : m_directory(std::move(directory)), m_model{.capacity = capacity, .block = block} {}

    std::vector<Entry> list() override {
        prepare();
        std::vector<Entry> out;
        auto* dir = ::opendir(m_directory.c_str());

        if (!dir)
            throw std::runtime_error("cannot list " + m_directory);

        while (const auto* entry = ::readdir(dir)) {
            const std::string name = entry->d_name;
            struct stat info{};

            if (name == "." || name == ".." || ::stat(path(name).c_str(), &info) != 0 || !S_ISREG(info.st_mode))
                continue;

            out.push_back({.name = name, .size = static_cast<std::size_t>(info.st_size)});
        }

        ::closedir(dir);
        return out;
    }

    std::size_t read(const std::string& name, std::size_t offset, std::span<std::uint8_t> out) override {
        prepare();
        const auto fd = ::open(path(name).c_str(), O_RDONLY);

        if (fd < 0)
            throw std::runtime_error("cannot open " + name);

        std::size_t done = 0;

        if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) >= 0) {
            while (done < out.size()) {
                const auto n = ::read(fd, out.data() + done, out.size() - done);

                if (n <= 0)
                    break;

                done += static_cast<std::size_t>(n);
            }
        }

        ::close(fd);
        return done;
    }

    void write(const std::string& name, std::span<const std::uint8_t> bytes) override {
        prepare();
        const auto fd = ::open(path(name).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);

        if (fd < 0)
            throw std::runtime_error("cannot create " + name + ": " + std::strerror(errno));

        bool ok = true;

        for (std::size_t done = 0; ok && done < bytes.size();) {
            const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
            ok = n > 0;
            done += ok ? static_cast<std::size_t>(n) : 0;
        }

        ok = ok && sync(fd);
        ok = ::close(fd) == 0 && ok;

        if (!ok)
            throw std::runtime_error("cannot write " + name + ": " + std::strerror(errno));
    }

    void rename(const std::string& from, const std::string& to) override {
        prepare();

        if (::rename(path(from).c_str(), path(to).c_str()) != 0)
            throw std::runtime_error("cannot rename " + from + ": " + std::strerror(errno));

        sync_directory();
    }

    void remove(const std::string& name) override {
        prepare();

        if (::unlink(path(name).c_str()) != 0 && errno != ENOENT)
            throw std::runtime_error("cannot remove " + name + ": " + std::strerror(errno));
    }

    std::size_t free_bytes() override {
        std::size_t used = 0;

        for (const auto& entry : list())
            used += m_model.blocks(entry.size);

        return m_model.free(used);
    }

    std::size_t block_size() const override {
        return m_model.block;
    }

  protected:
    /// Before every use: a board mounts its partition here.
    virtual void prepare() {}

  private:
    std::string m_directory;
    BlockModel m_model;

    std::string path(const std::string& name) const {
        return m_directory + "/" + name;
    }

    static bool sync(int fd) {
#if defined(ESP_PLATFORM)
        return ::fsync(fd) == 0;
#else
        return ::fdatasync(fd) == 0;
#endif
    }

    /// A rename is durable once its folder is synced, on a computer; LittleFS commits it in the rename itself.
    void sync_directory() const {
#if !defined(ESP_PLATFORM)
        if (const auto fd = ::open(m_directory.c_str(), O_RDONLY); fd >= 0) {
            ::fsync(fd);
            ::close(fd);
        }
#endif
    }
};

} // namespace bricks::tet
