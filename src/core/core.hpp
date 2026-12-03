#pragma once

// Thin C++ wrappers over the Rust core's C ABI (DESIGN.md section 4): JSON commands in, JSON
// results out. Async commands are owned by whoever submitted them and polled once per frame.

#include <nlohmann/json.hpp>
#include <functional>
#include <memory>
#include <string>

namespace yomi {

using Json = nlohmann::json;

struct Result {
    bool ok = false;
    Json data;
    std::string error;  // readable (Chinese) message when !ok
};

// Lifetime token: a view holds one; requests whose token died are cancelled and never called back.
struct Alive {
    std::shared_ptr<bool> flag = std::make_shared<bool>(true);
    ~Alive() { *flag = false; }
    std::weak_ptr<bool> weak() const { return flag; }
};

// Data directory: Switch sdmc:/switch/Comicat, PS Vita ux0:data/Comicat, desktop $COMICAT_HOME or ~/.comicat.
std::string dataRoot();
// Calls yomi_init. Safe to call once, before anything else.
void init();

Json cmd(const char* name, Json args = Json::object());

// Synchronous, for cheap local commands only (never network).
Result call(const Json& command);

// Async: UI thread only. `done` runs on the UI thread from tick(), unless `alive` died first.
using Callback = std::function<void(Result&&)>;
uint64_t request(const Json& command, std::weak_ptr<bool> alive, Callback done);
void cancel(uint64_t id);
// Polls every pending id once. Called once per frame (run loop event).
void tick();

// Builds {"cmd":name, ...payload fields..., key:payload} (see core.cpp).
Json withBoth(const char* name, const char* key, const Json& payload);

// Convenience for settings.
Json settings();
void setSettings(const Json& partial);

}  // namespace yomi
