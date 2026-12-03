#include "core/core.hpp"

#include <borealis.hpp>

#include <sys/stat.h>

#include <cstdlib>
#include <map>
#include <vector>

#ifdef YOMI_REAL_HEADER
#include <yomi_core.h>
#else
#include "core/yomi_core_contract.h"
#endif

namespace yomi {

namespace {

struct Pending {
    std::weak_ptr<bool> alive;
    Callback done;
};
std::map<uint64_t, Pending> pending;

Result parse(char* raw) {
    Result r;
    if (!raw) {
        r.error = "核心没有返回结果";
        return r;
    }
    Json j = Json::parse(raw, nullptr, false);
    yomi_free(raw);
    if (!j.is_object()) {
        r.error = "核心返回了无效数据";
        return r;
    }
    r.ok = j.value("ok", false);
    if (r.ok) {
        if (j.contains("data")) r.data = std::move(j["data"]);
    } else {
        r.error = j.value("error", std::string("未知错误"));
    }
    return r;
}

}  // namespace

std::string dataRoot() {
    static std::string root = [] {
#ifdef __SWITCH__
        return std::string("sdmc:/switch/Comicat");
#elif defined(__PSV__)
        return std::string("ux0:data/Comicat");
#else
        if (const char* env = getenv("COMICAT_HOME")) return std::string(env);
        const char* home = getenv("HOME");
        return std::string(home ? home : ".") + "/.comicat";
#endif
    }();
    return root;
}

void init() {
    std::string root = dataRoot();
#ifdef __SWITCH__
    mkdir("sdmc:/switch", 0777);
#endif
    mkdir(root.c_str(), 0777);
    // A CA bundle is optional: the core runs without one (no verification) when none is given.
    std::string ca;
#ifdef __PSV__
    for (const char* p : {"ux0:data/Comicat/cacert.pem", "app0:resources/nxzoo/cacert.pem"}) {
#else
    for (const char* p : {"sdmc:/switch/Comicat/cacert.pem", "romfs:/cacert.pem"}) {
#endif
        struct stat st;
        if (stat(p, &st) == 0) {
            ca = p;
            break;
        }
    }
    yomi_init(root.c_str(), ca.empty() ? nullptr : ca.c_str());
}

Json cmd(const char* name, Json args) {
    args["cmd"] = name;
    return args;
}

Result call(const Json& command) {
    std::string s = command.dump();
    return parse(yomi_call(s.c_str()));
}

uint64_t request(const Json& command, std::weak_ptr<bool> alive, Callback done) {
    std::string s = command.dump();
    uint64_t id = yomi_request(s.c_str());
    if (id == 0) {
        Result r;
        r.error = "无法提交请求";
        done(std::move(r));
        return 0;
    }
    pending[id] = {std::move(alive), std::move(done)};
    return id;
}

void cancel(uint64_t id) {
    if (id == 0) return;
    if (pending.erase(id)) yomi_cancel(id);
}

void tick() {
    if (pending.empty()) return;
    std::vector<uint64_t> ids;
    ids.reserve(pending.size());
    for (auto& kv : pending) ids.push_back(kv.first);
    for (uint64_t id : ids) {
        auto it = pending.find(id);
        if (it == pending.end()) continue;  // cancelled by an earlier callback
        auto a = it->second.alive.lock();
        if (!a || !*a) {
            pending.erase(it);
            yomi_cancel(id);
            continue;
        }
        char* raw = yomi_poll(id);
        if (!raw) continue;
        Callback cb = std::move(it->second.done);
        pending.erase(it);
        cb(parse(raw));
        brls::Application::requestFrame();  // the result usually changes the screen
    }
}

Json settings() {
    auto r = call(cmd("settings_get"));
    return r.ok && r.data.is_object() ? r.data : Json::object();
}

// DESIGN.md 4 does not say whether the payload of settings_set / library_add / history_save is
// the top-level object or a named field, so both forms are sent (serde ignores unknown keys).
Json withBoth(const char* name, const char* key, const Json& payload) {
    Json c = payload.is_object() ? payload : Json::object();
    c["cmd"] = name;
    c[key] = payload;
    return c;
}

void setSettings(const Json& partial) { call(withBoth("settings_set", "settings", partial)); }

}  // namespace yomi
