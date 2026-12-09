#pragma once
#include "bricks/admin/store.hpp"
#include "bricks/admin/root.hpp"
#include <atomic>
namespace bricks::admin {
// Constructor binds synchronously. One run loop serializes storage and root operations.
class HttpServer {
    Store& store_;
    std::string web_, address_, authorization_;
    unsigned port_;
    RootProxy* root_;
    int socket_ = -1;

  public:
    HttpServer(Store&, std::string web, unsigned port, RootProxy* root = nullptr, std::string address = "127.0.0.1",
               std::string authorization = "");
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    void run(const std::atomic_bool& stop);
};
} // namespace bricks::admin
