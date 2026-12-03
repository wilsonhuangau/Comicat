// Desktop test driver for the Comicat core (no UI).
//   yomi_cli probe <source> [query]   popular -> search -> details -> pages -> first image
//   yomi_cli call '<json>'            yomi_call, prints the result
//   yomi_cli request '<json>'         yomi_request + poll, prints the result
// Data dir: $COMICAT_HOME, else ~/.comicat-cli. Set YOMI_DUMP_DIR to save every response.
#include <libxml/parser.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "yomi_core.h"

// ---- a small JSON reader (enough for the core's results) -----------------------------------
struct J {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    const J& operator[](const char* k) const {
        static const J none;
        for (auto& kv : o)
            if (kv.first == k) return kv.second;
        return none;
    }
    const J& at(size_t i) const {
        static const J none;
        return i < a.size() ? a[i] : none;
    }
    size_t size() const { return t == Arr ? a.size() : o.size(); }
};

struct Parser {
    const char* p;
    void ws() {
        while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++;
    }
    static void utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 63)); out += (char)(0x80 | (cp & 63)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 63)); out += (char)(0x80 | ((cp >> 6) & 63)); out += (char)(0x80 | (cp & 63)); }
    }
    std::string str() {
        std::string r;
        p++;
        while (*p && *p != '"') {
            if (*p == '\\') {
                p++;
                switch (*p) {
                    case 'n': r += '\n'; break;
                    case 't': r += '\t'; break;
                    case 'r': r += '\r'; break;
                    case 'b': r += '\b'; break;
                    case 'f': r += '\f'; break;
                    case 'u': {
                        unsigned cp = (unsigned)strtoul(std::string(p + 1, 4).c_str(), nullptr, 16);
                        p += 4;
                        if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
                            unsigned lo = (unsigned)strtoul(std::string(p + 3, 4).c_str(), nullptr, 16);
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                        utf8(r, cp);
                        break;
                    }
                    default: r += *p;
                }
                p++;
            } else {
                r += *p++;
            }
        }
        if (*p == '"') p++;
        return r;
    }
    J val() {
        ws();
        J j;
        if (*p == '{') {
            j.t = J::Obj;
            p++;
            ws();
            while (*p && *p != '}') {
                ws();
                std::string k = str();
                ws();
                if (*p == ':') p++;
                j.o.emplace_back(k, val());
                ws();
                if (*p == ',') p++;
                ws();
            }
            if (*p == '}') p++;
        } else if (*p == '[') {
            j.t = J::Arr;
            p++;
            ws();
            while (*p && *p != ']') {
                j.a.push_back(val());
                ws();
                if (*p == ',') p++;
                ws();
            }
            if (*p == ']') p++;
        } else if (*p == '"') {
            j.t = J::Str;
            j.s = str();
        } else if (!strncmp(p, "true", 4)) { j.t = J::Bool; j.b = true; p += 4; }
        else if (!strncmp(p, "false", 5)) { j.t = J::Bool; p += 5; }
        else if (!strncmp(p, "null", 4)) { p += 4; }
        else { j.t = J::Num; char* e; j.n = strtod(p, &e); p = e; }
        return j;
    }
};

static J parse(const std::string& s) {
    Parser ps{s.c_str()};
    return ps.val();
}

static std::string q(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { r += '\\'; r += c; }
        else if (c == '\n') r += "\\n";
        else if ((unsigned char)c < 32) r += ' ';
        else r += c;
    }
    return r + "\"";
}

// ---- running commands ----------------------------------------------------------------------
static long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::string requestRaw(const std::string& cmd, long long* ms) {
    long long t0 = nowMs();
    uint64_t id = yomi_request(cmd.c_str());
    std::string out;
    for (;;) {
        char* r = yomi_poll(id);
        if (r) { out = r; yomi_free(r); break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (ms) *ms = nowMs() - t0;
    return out;
}

struct Result {
    bool ok = false;
    J data;
    std::string error;
    long long ms = 0;
};

static Result run(const char* stage, const std::string& cmd) {
    Result r;
    std::string raw = requestRaw(cmd, &r.ms);
    J j = parse(raw);
    r.ok = j["ok"].b;
    r.data = j["data"];
    r.error = j["error"].s;
    if (!r.ok) printf("[%s] FAIL after %lld ms: %s\n", stage, r.ms, r.error.c_str());
    return r;
}

static const char* magic(const std::string& path, long* size) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return "missing";
    unsigned char h[16] = {0};
    size_t n = fread(h, 1, 16, f);
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fclose(f);
    if (n >= 3 && h[0] == 0xff && h[1] == 0xd8) return "jpeg";
    if (n >= 4 && !memcmp(h, "\x89PNG", 4)) return "png";
    if (n >= 4 && !memcmp(h, "GIF8", 4)) return "gif";
    if (n >= 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WEBP", 4)) return "webp";
    return "UNKNOWN";
}

static int probe(const std::string& src, std::string query) {
    if (query.empty()) query = "斗罗";
    std::string S = "\"source\":" + q(src);
    int fails = 0;
    long long total = nowMs();

    auto popular = run("popular", "{\"cmd\":\"popular\"," + S + ",\"page\":1}");
    if (popular.ok) {
        printf("[popular] ok %lld ms: %zu items, has_next=%d, first=\"%s\" %s\n", popular.ms, popular.data["items"].size(),
               (int)popular.data["has_next"].b, popular.data["items"].at(0)["title"].s.c_str(), popular.data["items"].at(0)["url"].s.c_str());
        if (popular.data["items"].size() == 0) { printf("[popular] EMPTY list\n"); fails++; }
    } else fails++;

    auto latest = run("latest", "{\"cmd\":\"latest\"," + S + ",\"page\":1}");
    if (latest.ok) printf("[latest] ok %lld ms: %zu items\n", latest.ms, latest.data["items"].size());
    else fails++;

    auto search = run("search", "{\"cmd\":\"search\"," + S + ",\"page\":1,\"query\":" + q(query) + ",\"filters\":{}}");
    if (search.ok) {
        printf("[search \"%s\"] ok %lld ms: %zu items, first=\"%s\"\n", query.c_str(), search.ms, search.data["items"].size(),
               search.data["items"].at(0)["title"].s.c_str());
        if (search.data["items"].size() == 0) { printf("[search] EMPTY list\n"); fails++; }
    } else fails++;

    // Candidate manga: the first popular ones, then the search hits. Old titles often have dead
    // image hosts (content rot), so up to 4 are tried until one image downloads.
    std::vector<std::string> cands;
    if (popular.ok)
        for (size_t i = 0; i < popular.data["items"].size() && cands.size() < 3; i++) cands.push_back(popular.data["items"].at(i)["url"].s);
    if (search.ok)
        for (size_t i = 0; i < search.data["items"].size() && cands.size() < 4; i++) cands.push_back(search.data["items"].at(i)["url"].s);
    if (cands.empty()) { printf("probe %s: no manga to continue with\n", src.c_str()); return 1; }

    for (auto& url : cands) {
        auto det = run("details", "{\"cmd\":\"details\"," + S + ",\"url\":" + q(url) + "}");
        if (!det.ok) continue;
        const J& chs = det.data["chapters"];
        printf("[details] ok %lld ms: \"%s\" author=\"%s\" status=%s genre=\"%s\" chapters=%zu desc=%zu bytes\n", det.ms,
               det.data["details"]["title"].s.c_str(), det.data["details"]["author"].s.c_str(), det.data["details"]["status"].s.c_str(),
               det.data["details"]["genre"].s.c_str(), chs.size(), det.data["details"]["description"].s.size());
        if (chs.size() == 0) { printf("[details] no chapters\n"); continue; }
        // Newest chapter first (site order), then the oldest.
        std::vector<size_t> order = {0, chs.size() - 1};
        for (size_t ci : order) {
            std::string chap = chs.at(ci)["url"].s;
            printf("         chapter: \"%s\" %s\n", chs.at(ci)["name"].s.c_str(), chap.c_str());
            auto pg = run("pages", "{\"cmd\":\"pages\"," + S + ",\"chapter_url\":" + q(chap) + "}");
            if (!pg.ok) continue;
            const J& pages = pg.data["pages"];
            printf("[pages] ok %lld ms: %zu pages, first=%s\n", pg.ms, pages.size(), pages.at(0)["url"].s.c_str());
            if (pages.size() == 0) continue;
            auto img = run("image", "{\"cmd\":\"image\"," + S + ",\"url\":" + q(pages.at(0)["url"].s) + "}");
            if (!img.ok) continue;
            long size = 0;
            const char* m = magic(img.data["path"].s, &size);
            printf("[image] ok %lld ms: %s (%ld bytes, %s)\n", img.ms, img.data["path"].s.c_str(), size, m);
            bool good = strcmp(m, "UNKNOWN") && strcmp(m, "missing") && size > 1000;
            printf("probe %s: %s in %lld ms\n", src.c_str(), good ? "OK" : "BAD IMAGE", nowMs() - total);
            return good ? 0 : 1;
        }
    }
    printf("probe %s: FAILED, no candidate reached a downloaded image\n", src.c_str());
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s probe <installed source id> [query] | call '<json>' | request '<json>'\n", argv[0]);
        return 2;
    }
    xmlInitParser();
    std::string dir;
    if (const char* e = getenv("COMICAT_HOME")) dir = e;
    else dir = std::string(getenv("HOME") ? getenv("HOME") : ".") + "/.comicat-cli";
    yomi_init(dir.c_str(), nullptr);
    std::string cmd = argv[1];
    if (cmd == "probe" && argc >= 3) return probe(argv[2], argc >= 4 ? argv[3] : "");
    if (cmd == "call" && argc >= 3) {
        char* r = yomi_call(argv[2]);
        printf("%s\n", r);
        yomi_free(r);
        return 0;
    }
    if (cmd == "request" && argc >= 3) {
        printf("%s\n", requestRaw(argv[2], nullptr).c_str());
        return 0;
    }
    fprintf(stderr, "bad arguments\n");
    return 2;
}
