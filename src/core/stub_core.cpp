// A C++ stand-in for the Rust core (CMake option YOMI_STUB_CORE=ON): canned data and local test
// images from tools/stub/images, for testing the UI on the desktop without the real core.
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <string>

#include "core/yomi_core_contract.h"

using Json = nlohmann::json;

namespace {

std::mutex mtx;
std::string gStubDir = YOMI_STUB_DATA_DIR;
Json gSettings = {{"reader_mode", "paged_rtl"}, {"split_wide", true}, {"reader_rotation", 0}, {"crop_borders", true}, {"show_nsfw", false},
                  {"disabled_sources", Json::array()}};
std::string gRepo;
Json gPluginSettings = {{"demo", {{"base", "http://127.0.0.1:8080"}, {"hide_keywords", ""}}}};
Json gLibrary = Json::array();
Json gHistory = Json::array();
std::map<std::string, std::set<std::string>> gRead;
Json gDownloads = Json::array();
int gNextDownload = 0;

struct Job {
    std::chrono::steady_clock::time_point ready;
    std::string result;
    bool cancelled = false;
};
std::map<uint64_t, Job> jobs;
uint64_t nextId = 1;

char* dup(const std::string& s) {
    char* p = (char*)malloc(s.size() + 1);
    memcpy(p, s.c_str(), s.size() + 1);
    return p;
}
Json ok(Json data = nullptr) { return {{"ok", true}, {"data", data}}; }
Json err(const std::string& m) { return {{"ok", false}, {"error", m}}; }

Json manga(int i, const std::string& source) {
    static const char* titles[] = {"", "进击的测试", "海贼王（桩）", "灌篮高手 stub", "一拳超人 stub", "间谍过家家 stub", "鬼灭之刃 stub"};
    return {{"source", source}, {"url", "stub://manga/" + std::to_string(i)}, {"title", titles[i]},
            {"cover", "stub://cover" + std::to_string(i) + ".jpg"}, {"author", "作者" + std::to_string(i)}, {"genre", "冒险, 热血"}};
}

Json page(const std::string& source, int pageNo, const std::string& q) {
    Json items = Json::array();
    for (int i = 1; i <= 6; i++) {
        Json m = manga(i, source);
        if (!q.empty() && m["title"].get<std::string>().find(q) == std::string::npos && q != "all") continue;
        items.push_back(m);
    }
    return {{"items", items}, {"has_next", pageNo < 3}};
}

int chapterNo(const std::string& url) { return atoi(url.substr(url.rfind('/') + 1).c_str()); }

Json pagesFor(const std::string& chapterUrl) {
    int n = chapterNo(chapterUrl);
    Json pages = Json::array();
    char buf[64];
    if (n % 3 == 0) {  // webtoon-style strips
        for (int i = 1; i <= 3; i++) pages.push_back({{"index", i - 1}, {"url", "stub://w_" + std::to_string(i) + ".jpg"}});
    } else {
        int set = n % 2 ? 1 : 2;
        const char* ext[] = {"", "jpg", "jpg", "jpg", "jpg", "jpg", "png", "webp", "jpg"};
        for (int i = 1; i <= 8; i++) {
            std::string e = ext[i];
            snprintf(buf, sizeof buf, "stub://c%d_%02d.%s", set, i, e.c_str());
            if (i == 4) snprintf(buf, sizeof buf, "stub://c%d_%02d.jpg", set, i);
            pages.push_back({{"index", i - 1}, {"url", buf}});
        }
        if (n == 2) pages[4]["url"] = "stub://broken.jpg";  // an undecodable page
        if (n == 4) pages[2]["url"] = "stub://missing-404.jpg";  // a failing download
    }
    return pages;
}

std::string handle(const Json& c, bool isAsync, int& delayMs) {
    std::string cmd = c.value("cmd", "");
    std::string source = c.value("source", "");
    delayMs = 250 + rand() % 500;
    if (cmd == "sources") {
        Json filters = Json::array({{{"key", "sort"}, {"title", "排序"}, {"options", Json::array({Json::array({"-popular", "热度"}), Json::array({"-datetime_updated", "更新"})})}, {"default", "-popular"}}});
        Json list = Json::array({
            {{"id", "demo"}, {"name", "示例源"}, {"nsfw", false}, {"enabled", true}, {"filters", filters}},
            {{"id", "demo2"}, {"name", "示例源二"}, {"nsfw", false}, {"enabled", true}, {"filters", Json::array({{{"key", "cat"}, {"title", "分类"}, {"options", Json::array({Json::array({"", "全部"}), Json::array({"1", "热血"}), Json::array({"2", "恋爱"})})}, {"default", ""}}})}},
        });
        if (gSettings.value("show_nsfw", false)) list.push_back({{"id", "demo18"}, {"name", "示例源 18+"}, {"nsfw", true}, {"enabled", true}, {"filters", Json::array()}});
        return ok(list).dump();
    }
    if (cmd == "plugin_repo") return ok({{"url", gRepo}}).dump();
    if (cmd == "plugin_repo_set") {
        gRepo = c.value("url", "");
        return ok({{"url", gRepo}}).dump();
    }
    if (cmd == "plugin_installed")
        return ok({{"plugins", Json::array({{{"id", "demo"}, {"name", "示例源"}, {"version", "1.0.0"}, {"nsfw", false}, {"has_settings", true}},
                                            {{"id", "demo2"}, {"name", "示例源二"}, {"version", "1.0.0"}, {"nsfw", false}, {"has_settings", false}}})},
                   {"errors", Json::array({{{"file", "broken.wasm"}, {"error", "不是有效的 WebAssembly 模块"}}})}}).dump();
    if (cmd == "plugin_available")
        return ok(Json::array({{{"id", "demo"}, {"name", "示例源"}, {"version", "1.1.0"}, {"nsfw", false}, {"installed", "1.0.0"}},
                               {{"id", "demo2"}, {"name", "示例源二"}, {"version", "1.0.0"}, {"nsfw", false}, {"installed", "1.0.0"}},
                               {{"id", "demo3"}, {"name", "示例源三"}, {"version", "0.9.0"}, {"nsfw", false}, {"installed", nullptr}}})).dump();
    if (cmd == "plugin_install") return ok({{"id", c.value("id", "")}, {"name", c.value("id", "")}, {"version", "1.1.0"}}).dump();
    if (cmd == "plugin_uninstall") return ok(Json::object()).dump();
    if (cmd == "plugin_settings" || cmd == "plugin_setting_set") {
        std::string id = c.value("id", "");
        if (cmd == "plugin_setting_set") gPluginSettings[id][c.value("key", "")] = c.value("value", "");
        Json out = Json::array();
        if (id == "demo")
            for (auto& [k, title] : std::vector<std::pair<std::string, std::string>>{{"base", "站点地址"}, {"hide_keywords", "屏蔽章节关键词"}})
                out.push_back({{"key", k}, {"title", title}, {"kind", "text"}, {"hint", ""}, {"default", ""}, {"value", gPluginSettings[id].value(k, "")}});
        return ok(out).dump();
    }
    if (cmd == "popular" || cmd == "latest" || cmd == "search") {
        if (source == "demo" && c.value("page", 1) == 99) return err("源站暂时无法访问 (HTTP 521)").dump();
        return ok(page(source, c.value("page", 1), cmd == "search" ? c.value("query", "") : "")).dump();
    }
    if (cmd == "details") {
        std::string url = c.value("url", "");
        int idx = atoi(url.substr(url.rfind('/') + 1).c_str());
        Json chapters = Json::array();
        for (int n = 40; n >= 1; n--)
            chapters.push_back({{"url", "stub://chapter/" + std::to_string(n)}, {"name", "第" + std::to_string(n) + "话"}, {"number", n}, {"group", source == "demo" ? (n > 30 ? "单话" : "单行本") : Json()}});
        for (auto& ch : chapters) if (ch["group"].is_null()) ch.erase("group");
        Json read = Json::array();
        for (auto& u : gRead[url]) read.push_back(u);
        Json d = manga(idx ? idx : 1, source);
        d["description"] = "这是桩数据的简介。用于在没有真实核心时测试界面：长文本换行、对话框显示全文。\n第二段：测试阅读器的三种模式、宽页拆分、边框裁剪、下一话衔接。\n第三段：第 2 话第 5 页是坏图片，第 4 话第 3 页下载失败。";
        d["status"] = "ongoing";
        Json downloaded = Json::array();
        for (auto& r : gDownloads)
            if (r.value("manga_url", "") == url && r.value("state", "") == "done") downloaded.push_back(r["chapter_url"]);
        Json out = {{"details", d}, {"chapters", chapters}, {"read", read}, {"downloaded", downloaded}};
        for (auto& h : gHistory) if (h["url"] == url) out["history"] = h;
        return ok(out).dump();
    }
    if (cmd == "pages") return ok({{"pages", pagesFor(c.value("chapter_url", ""))}, {"offline", false}}).dump();
    if (cmd == "image") {
        std::string url = c.value("url", "");
        if (url.rfind("stub://", 0) != 0) return err("桩核心只支持 stub:// 图片").dump();
        std::string name = url.substr(7);
        if (name.find("missing") != std::string::npos) return err("图片下载失败 (HTTP 404)").dump();
        delayMs = 150 + rand() % 900;
        return ok({{"path", gStubDir + "/images/" + name}}).dump();
    }
    if (cmd == "library_refresh") {
        Json out = Json::array();
        for (auto& m : gLibrary) out.push_back({{"source", m["source"]}, {"url", m["url"]}, {"unwatched", 2}});
        delayMs = 800;
        return ok(out).dump();
    }
    if (cmd == "library_updates") {
        Json out = Json::array();
        for (auto& m : gLibrary) out.push_back({{"source", m["source"]}, {"url", m["url"]}, {"unwatched", 2}});
        return ok(out).dump();
    }
    if (cmd == "download_enqueue") {
        // Records start queued; download_list advances them (queued -> running -> done) so the UI can be tried.
        int n = 0;
        for (auto& ch : c["chapters"]) {
            bool have = false;
            for (auto& r : gDownloads)
                if (r.value("chapter_url", "") == ch.value("url", "")) have = true;
            if (have) continue;
            gDownloads.push_back({{"id", "s" + std::to_string(++gNextDownload)}, {"source", c.value("source", "")},
                                  {"manga_url", c["manga"].value("url", "")}, {"manga_title", c["manga"].value("title", "")},
                                  {"chapter_url", ch.value("url", "")}, {"chapter_name", ch.value("name", "")},
                                  {"state", "queued"}, {"done", 0}, {"total", 0}});
            n++;
        }
        return ok({{"queued", n}}).dump();
    }
    if (cmd == "download_delete_manga") {
        Json keep = Json::array();
        int n = 0;
        for (auto& r : gDownloads) {
            if (r.value("source", "") == c.value("source", "") && r.value("manga_url", "") == c.value("manga_url", "")) n++;
            else keep.push_back(r);
        }
        gDownloads = keep;
        delayMs = 400;
        return ok({{"deleted", n}}).dump();
    }
    // sync
    if (cmd == "library_list") return ok(gLibrary).dump();
    if (cmd == "library_add") {
        Json m = c.contains("manga") ? c["manga"] : c;
        gLibrary.push_back({{"source", m["source"]}, {"url", m["url"]}, {"title", m.value("title", "")}, {"cover", m.value("cover", "")}, {"added_at", 0}, {"last_chapter_count", 0}});
        return ok().dump();
    }
    if (cmd == "library_remove") {
        Json n = Json::array();
        for (auto& m : gLibrary) if (m["url"] != c.value("url", "")) n.push_back(m);
        gLibrary = n;
        return ok().dump();
    }
    if (cmd == "library_contains") {
        for (auto& m : gLibrary) if (m["url"] == c.value("url", "")) return ok(true).dump();
        return ok(false).dump();
    }
    if (cmd == "history_list") return ok(gHistory).dump();
    if (cmd == "history_save") {
        Json e = c.contains("entry") ? c["entry"] : c;
        Json n = Json::array();
        n.push_back(e);
        for (auto& h : gHistory) if (h["url"] != e["url"]) n.push_back(h);
        gHistory = n;
        return ok(gHistory).dump();
    }
    if (cmd == "history_remove") {
        Json e = c.contains("entry") ? c["entry"] : c;
        Json n = Json::array();
        for (auto& h : gHistory) if (h["url"] != e.value("url", "")) n.push_back(h);
        gHistory = n;
        return ok(gHistory).dump();
    }
    if (cmd == "mark_read") {
        auto& s = gRead[c.value("manga_url", "")];
        for (auto& u : c["chapter_urls"]) { if (c.value("read", true)) s.insert(u); else s.erase(u.get<std::string>()); }
        return ok().dump();
    }
    if (cmd == "settings_get") return ok(gSettings).dump();
    if (cmd == "settings_set") {
        Json p = c.contains("settings") ? c["settings"] : c;
        for (auto it = p.begin(); it != p.end(); ++it) if (it.key() != "cmd" && it.key() != "settings") gSettings[it.key()] = it.value();
        return ok(gSettings).dump();
    }
    if (cmd == "download_list") {
        // Stub progress: the first queued record starts, a running one gains 3 pages per poll.
        bool busy = false;
        for (auto& r : gDownloads) {
            if (r["state"] == "running" && r.contains("manga_url")) {
                int done = r.value("done", 0) + 3, total = r.value("total", 8);
                r["done"] = std::min(done, total);
                if (done >= total) r["state"] = "done";
                else busy = true;
            }
        }
        if (!busy)
            for (auto& r : gDownloads)
                if (r["state"] == "queued") {
                    r["state"] = "running";
                    r["total"] = 8;
                    break;
                }
        return ok(gDownloads).dump();
    }
    if (cmd == "download_pause" || cmd == "download_resume" || cmd == "download_delete") return ok().dump();
    if (cmd == "cache_clear") return ok({{"freed_bytes", 0}}).dump();
    if (cmd == "version") return ok({{"core", "stub"}}).dump();
    (void)isAsync;
    return err("桩核心不支持命令 " + cmd).dump();
}

}  // namespace

extern "C" {

void yomi_init(const char*, const char*) {
    if (const char* e = getenv("YOMI_STUB_DIR")) gStubDir = e;
    gDownloads = Json::array({{{"id", "d1"}, {"source", "demo2"}, {"manga_title", "进击的测试"}, {"chapter_name", "第3话"}, {"state", "running"}, {"done", 4}, {"total", 12}},
                              {{"id", "d2"}, {"source", "demo2"}, {"manga_title", "进击的测试"}, {"chapter_name", "第2话"}, {"state", "done"}, {"done", 8}, {"total", 8}}});
}

uint64_t yomi_request(const char* json_cmd) {
    Json c = Json::parse(json_cmd, nullptr, false);
    std::lock_guard<std::mutex> lk(mtx);
    int delay = 0;
    Job j;
    j.result = c.is_object() ? handle(c, true, delay) : err("bad json").dump();
    j.ready = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay);
    uint64_t id = nextId++;
    jobs[id] = std::move(j);
    return id;
}

char* yomi_poll(uint64_t id) {
    std::lock_guard<std::mutex> lk(mtx);
    auto it = jobs.find(id);
    if (it == jobs.end()) return dup(err("请求已取消").dump());
    if (std::chrono::steady_clock::now() < it->second.ready) return nullptr;
    char* s = dup(it->second.result);
    jobs.erase(it);
    return s;
}

bool yomi_http_shutdown(uint32_t) { return true; }

void yomi_cancel(uint64_t id) {
    std::lock_guard<std::mutex> lk(mtx);
    jobs.erase(id);
}

char* yomi_call(const char* json_cmd) {
    Json c = Json::parse(json_cmd, nullptr, false);
    std::lock_guard<std::mutex> lk(mtx);
    int delay = 0;
    return dup(c.is_object() ? handle(c, false, delay) : err("bad json").dump());
}

void yomi_free(char* s) { free(s); }

}
