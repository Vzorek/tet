#pragma once
#include "bricks/admin/stream_console.hpp"
#include <string>
namespace bricks::admin {
/// A serial port as the root's console wants it: raw, 115200 baud, nonblocking and held by this program alone.
/// @throws std::runtime_error If it cannot be opened so.
int open_serial(const std::string& path);
/// Closes what `open_serial` opened, so that it can be opened again; nothing for -1.
void close_serial(int fd);
// POSIX host adapter; path is trusted startup configuration, never HTTP input.
class SerialRootConsole final : public RootConsole {
  public:
    explicit SerialRootConsole(const std::string& path);
    ~SerialRootConsole() override;
    SerialRootConsole(const SerialRootConsole&) = delete;
    SerialRootConsole& operator=(const SerialRootConsole&) = delete;

    std::string exchange(std::string_view command) override {
        return stream_.exchange(command);
    }

    std::string listing(std::string_view command, std::vector<std::string>& lines) override {
        return stream_.listing(command, lines);
    }

    void resync() override {
        stream_.resync();
    }

  private:
    void open();
    void close();
    int transfer(bool write, std::uint8_t* bytes, std::size_t size, int timeout_ms);
    std::string path_;
    int fd_ = -1;
    StreamConsole stream_;
};
} // namespace bricks::admin
