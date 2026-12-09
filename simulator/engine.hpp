#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet::simulator {

struct DeviceConfig {
    std::uint64_t mac = 0;
    std::string name;
    std::string class_name;
    std::string device_type = "generic";
    double x = 0;
    double y = 0;
    std::vector<std::pair<std::string, std::uint32_t>> values;
};

struct Scenario {
    std::uint32_t seed = 1;
    double range = 15;
    std::uint32_t poll_ms = 20;
    std::uint32_t delivery_delay_ms = 2;
    std::vector<DeviceConfig> devices;
};

/// The browser and the native test use this same engine. Device zero is the root.
class Engine {
  public:
    Engine(std::vector<std::uint8_t> package, Scenario scenario);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void advance_to(double ms);
    bool dispatch(std::size_t device, const std::string& input);
    void move(std::size_t device, double x, double y);
    void command(const std::string& name);
    std::string read_frame() const;
    std::string export_trace() const;
    static std::vector<std::uint8_t> decode_hex(const std::string& hex);
    static std::string inspect_package(const std::vector<std::uint8_t>& package);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace bricks::tet::simulator
