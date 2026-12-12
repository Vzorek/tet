#pragma once
#include "bricks/admin/root.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
namespace bricks::tet::computer {
class ComputerRoot;
}
namespace bricks::admin {
/**
 * The full root run by the service itself, with a board at its USB as its radio (docs/full-root.md#on-a-computer). Its
 * journal and library are files in `directory`. A thread runs the root and the board's port every 20 ms, and opens the
 * port again each second while it is gone; the console answers in this process, so it never needs resynchronising.
 */
class ComputerRootConsole final : public RootConsole {
  public:
    /// The board's port.
    class Port {
      public:
        virtual ~Port() = default;
        /// False if it is not there.
        virtual bool open() = 0;
        /// What it has, without waiting: the count, 0 for nothing, -1 if it is gone.
        virtual int read(char* buffer, std::size_t size) = 0;
        /// All of it; false if it is gone.
        virtual bool write(std::string_view bytes) = 0;
        virtual void close() = 0;
    };

    /// A serial port at `path`, as the root's console is opened (`open_serial`).
    static std::unique_ptr<Port> serial(std::string path);
    /// A port read and written by `transfer`, as `StreamConsole::Transfer`, such as Android's USB: always open; it is
    /// lost when a write fails, and when the board stops answering.
    static std::unique_ptr<Port> transfer(std::function<int(bool, std::uint8_t*, std::size_t, int)> transfer);

    ComputerRootConsole(std::unique_ptr<Port> port, std::filesystem::path directory);
    ~ComputerRootConsole() override;
    ComputerRootConsole(const ComputerRootConsole&) = delete;
    ComputerRootConsole& operator=(const ComputerRootConsole&) = delete;

    std::string exchange(std::string_view command) override;
    std::string listing(std::string_view command, std::vector<std::string>& lines) override;
    void resync() override {}

  private:
    void run();
    bool write(std::string_view line);
    std::uint64_t now() const;
    std::unique_ptr<Port> port_;
    bool open_ = false;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    std::mutex mutex_;
    std::unique_ptr<tet::computer::ComputerRoot> root_;
    std::atomic_bool stop_{false};
    std::thread thread_;
};
} // namespace bricks::admin
