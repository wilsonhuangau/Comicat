// 历史, 下载, 设置 tabs and the main activity.
#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <ctime>
#include <map>

#include "nxzoo/nxzoo.hpp"
#include "app/activities.hpp"
#include "app/version.hpp"
#include "core/threads.hpp"
#include "host/io_gate.hpp"

using namespace brls;

// ---- 历史 ---------------------------------------------------------------------------------
void resumeFromHistory(const yomi::Json& e, std::weak_ptr<bool> alive) {
    MangaRef m{e.value("source", ""), e.value("url", e.value("manga_url", "")), e.value("title", e.value("manga_title", "")),
               e.value("cover", "")};
    if (m.url.empty()) {
        Application::notify("这条记录没有漫画地址");
        return;
    }
    std::string chapterUrl = e.value("chapter_url", "");
    int page = e.value("page", 0);
    Application::notify("正在打开《" + m.title + "》…");
    yomi::request(yomi::cmd("details", {{"source", m.source}, {"url", m.url}}), alive, [m, chapterUrl, page](yomi::Result&& r) {
        if (!r.ok) {
            Application::notify("打开失败：" + r.error);
            return;
        }
        MangaRef mm = m;
        if (r.data.contains("details")) {
            auto& d = r.data["details"];
            if (mm.cover.empty()) mm.cover = d.value("cover", "");
            if (mm.title.empty()) mm.title = d.value("title", "");
        }
        auto args = readerArgsFrom(mm, r.data, chapterUrl, page);
        if (args.chapters.empty()) {
            Application::notify("这部漫画没有章节");
            return;
        }
        openReader(std::move(args));
    });
}

namespace {

class TabBox : public Box {
public:
    TabBox() : Box(Axis::COLUMN) {
        setGrow(1.0f);
        addView(ui::scrollList(&box));
    }

protected:
    Box* box = nullptr;
    yomi::Alive alive;
};

class HistoryTab : public TabBox {
public:
    HistoryTab() {
        auto r = yomi::call(yomi::cmd("history_list"));
        if (!r.ok || !r.data.is_array() || r.data.empty()) {
            box->addView(ui::note(r.ok ? "还没有阅读记录。" : "读取历史失败：" + r.error));
            return;
        }
        box->addView(ui::header("阅读历史", "A 继续阅读 · X 删除记录"));
        std::map<std::string, int> unwatched;  // favourites with new chapters
        auto u = yomi::call(yomi::cmd("library_updates"));
        if (u.ok && u.data.is_array())
            for (auto& x : u.data) unwatched[x.value("source", "") + "|" + x.value("url", "")] = x.value("unwatched", 0);
        for (auto& e : r.data) {
            std::string detail = e.value("chapter_name", "") + " · 第 " + std::to_string(e.value("page", 0) + 1) + " 页";
            auto un = unwatched.find(e.value("source", "") + "|" + e.value("url", ""));
            if (un != unwatched.end()) detail = "有更新 · " + std::to_string(un->second) + " 话未看 · " + detail;
            auto* c = ui::cell(e.value("title", ""), detail);
            yomi::Json entry = e;
            c->registerClickAction([this, entry](View*) {
                resumeFromHistory(entry, alive.weak());
                return true;
            });
            c->registerAction("删除记录", BUTTON_X, [c, entry](View*) {
                yomi::call(yomi::withBoth("history_remove", "entry", {{"source", entry.value("source", "")}, {"url", entry.value("url", "")}}));
                ui::hideFocused(c);
                Application::notify("已删除记录");
                return true;
            });
            box->addView(c);
        }
    }
};

// ---- 下载 ---------------------------------------------------------------------------------
std::string stateLabel(const std::string& s) {
    if (s == "queued") return "排队中";
    if (s == "running") return "下载中";
    if (s == "paused") return "已暂停";
    if (s == "done") return "已完成";
    if (s == "error") return "失败";
    return s;
}

class DownloadsTab : public TabBox {
public:
    DownloadsTab() {
        box->addView(ui::note("下载保存在 " + yomi::dataRoot() + "/downloads · A 打开 · X 暂停/继续 · Y 删除"));
        // Paging: only kPageSize rows exist at a time; long lists made the tab crawl.
        // The nav cells live outside `list` so pressing them never deletes the focused view.
        auto addNav = [this](DetailCell*& prev, DetailCell*& next) {
            prev = ui::cell("‹ 上一页", "");
            prev->registerClickAction([this](View*) { return turnPage(-1); });
            next = ui::cell("下一页 ›", "");
            next->registerClickAction([this](View*) { return turnPage(1); });
            box->addView(prev);
            box->addView(next);
        };
        addNav(topPrev, topNext);
        list = new Box(Axis::COLUMN);
        box->addView(list);
        addNav(bottomPrev, bottomNext);
        refresh();
        timer.setPeriod(1000);
        timer.setCallback([this] { refresh(); });
        timer.start();
    }
    ~DownloadsTab() override { timer.stop(); }

private:
    struct Row {
        DetailCell* cell;
        std::string state;
    };

    static std::string describe(const yomi::Json& d) {
        std::string s = stateLabel(d.value("state", ""));
        int done = d.value("done", 0), total = d.value("total", 0);
        if (total > 0) s += " " + std::to_string(done) + "/" + std::to_string(total);
        if (d.contains("error") && d["error"].is_string()) s += " · " + d["error"].get<std::string>();
        return s;
    }

    static constexpr int kPageSize = 50;

    bool turnPage(int delta) {
        int np = std::max(0, std::min(pageCount - 1, page + delta));
        if (np == page) return true;
        page = np;
        refresh();
        return true;
    }

    void updateNav(int total) {
        bool show = pageCount > 1;
        std::string info = "第 " + std::to_string(page + 1) + " / " + std::to_string(pageCount) + " 页 · 共 " +
                           std::to_string(total) + " 个";
        for (auto* c : {topPrev, topNext, bottomPrev, bottomNext}) {
            c->setVisibility(show ? Visibility::VISIBLE : Visibility::GONE);
            c->setDetailText(info);
        }
    }

    void refresh() {
        auto r = yomi::call(yomi::cmd("download_list"));
        if (!r.ok || !r.data.is_array()) return;
        int total = (int)r.data.size();
        pageCount = std::max(1, (total + kPageSize - 1) / kPageSize);
        if (page >= pageCount) page = pageCount - 1;
        updateNav(total);
        auto first = r.data.begin() + std::min(total, page * kPageSize);
        auto last = r.data.begin() + std::min(total, (page + 1) * kPageSize);
        // Rebuild only when this page's rows changed, otherwise just update the texts (keeps focus).
        std::string sig = std::to_string(page) + ":";
        for (auto it = first; it != last; ++it) sig += it->value("id", "") + ",";
        // The 1 s timer also runs while a dialog or the reader is open over this tab; the focus
        // stack then holds one of these rows, so the rebuild waits until this tab is on top.
        if (sig != signature && ui::onTop(this)) {
            signature = sig;
            int refocus = -1;  // focus was on a row: put it back on the row at the same position
            if (ui::focusInside(list)) {
                auto& kids = list->getChildren();
                for (size_t k = 0; k < kids.size(); k++)
                    if (ui::focusInside(kids[k])) refocus = (int)k;
            }
            list->clearViews();
            rows.clear();
            if (r.data.empty()) list->addView(ui::note("下载列表为空。在漫画页的章节上按 X 选择下载本话或从这一话下载到最新，或点「下载全部」。"));
            for (auto it = first; it != last; ++it) {
                auto& d = *it;
                std::string id = d.value("id", "");
                auto* c = ui::cell(d.value("manga_title", "") + " · " + d.value("chapter_name", ""), describe(d));
                yomi::Json entry = d;
                c->registerClickAction([this, entry](View*) {
                    if (entry.contains("manga_url") || entry.contains("url")) resumeFromHistory(entry, alive.weak());
                    else Application::notify("这条下载没有漫画地址，请从书架或搜索打开");
                    return true;
                });
                c->registerAction("暂停/继续", BUTTON_X, [this, id](View*) {
                    auto it = rows.find(id);
                    std::string st = it == rows.end() ? "" : it->second.state;
                    if (st == "done") return true;
                    yomi::call(yomi::cmd(st == "paused" ? "download_resume" : "download_pause", {{"id", id}}));
                    refresh();
                    return true;
                });
                c->registerAction("删除", BUTTON_Y, [this, id, c](View*) {
                    ui::confirm("删除这个下载及其文件？", [this, id, c] {
                        yomi::call(yomi::cmd("download_delete", {{"id", id}}));
                        ui::hideFocused(c);
                    });
                    return true;
                });
                list->addView(c);
                rows[id] = {c, d.value("state", "")};
            }
            if (refocus >= 0) {
                auto& kids = list->getChildren();
                View* target = kids.empty() ? nullptr : kids[std::min(kids.size() - 1, (size_t)refocus)]->getDefaultFocus();
                if (!target) target = topPrev->getVisibility() == Visibility::VISIBLE ? topPrev : nullptr;
                // Removed rows are freed at the end of this frame: never leave focus on one.
                if (target) Application::giveFocus(target);
                else Application::giveFocus(getParentActivity()->getContentView());
            }
        }
        for (auto i = first; i != last; ++i) {
            auto& d = *i;
            auto it = rows.find(d.value("id", ""));
            if (it == rows.end()) continue;
            it->second.state = d.value("state", "");
            it->second.cell->setDetailText(describe(d));
        }
    }

    Box* list = nullptr;
    DetailCell *topPrev, *topNext, *bottomPrev, *bottomNext;
    int page = 0, pageCount = 1;
    std::map<std::string, Row> rows;
    std::string signature = "?";
    RepeatingTimer timer;
};

// ---- 设置 ---------------------------------------------------------------------------------
long long dirSize(const std::string& path) {
    iogate::Op io;
    if (!io) return 0;
    long long total = 0;
    DIR* d = opendir(path.c_str());
    if (!d) return 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string p = path + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        total += S_ISDIR(st.st_mode) ? dirSize(p) : (long long)st.st_size;
    }
    closedir(d);
    return total;
}

std::string humanSize(long long b) {
    char buf[32];
    if (b >= 1024LL * 1024 * 1024) snprintf(buf, sizeof buf, "%.2f GB", b / 1073741824.0);
    else if (b >= 1024 * 1024) snprintf(buf, sizeof buf, "%.1f MB", b / 1048576.0);
    else snprintf(buf, sizeof buf, "%lld KB", b / 1024);
    return buf;
}

class SettingsTab : public TabBox {
public:
    SettingsTab() {
        s = yomi::settings();
        box->addView(ui::header("阅读"));
        {
            std::vector<std::string> modes = {"paged_rtl", "paged_ltr", "webtoon"};
            int sel = 0;
            for (int i = 0; i < 3; i++)
                if (modes[i] == s.value("reader_mode", "paged_rtl")) sel = i;
            auto* sc = new SelectorCell();
            sc->init("阅读模式", {"翻页（从右到左，日漫）", "翻页（从左到右）", "条漫（纵向连续）"}, sel,
                     [modes](int i) { yomi::setSettings({{"reader_mode", modes[i]}}); });
            box->addView(sc);
        }
        {
            int r = s.value("reader_rotation", 0);
            int sel = r == 90 ? 1 : r == 270 ? 2 : 0;
            auto* sc = new SelectorCell();
            sc->init("阅读旋转", {"横屏（0°）", "竖屏 90°（右 Joy-Con 在下）", "竖屏 270°（右 Joy-Con 在上）"}, sel,
                     [](int i) { yomi::setSettings({{"reader_rotation", i == 1 ? 90 : i == 2 ? 270 : 0}}); });
            box->addView(sc);
        }
        addBool("拆分横向宽页", "split_wide", "宽度大于高度 1.2 倍的页面，在翻页模式里按阅读顺序拆成两半", true);
        addBool("裁剪空白边框", "crop_borders", "裁掉页面四周纯白或纯黑的边", true);

        box->addView(ui::header("下载"));
        {
            int n = std::max(1, std::min(6, (int)s.value("download_threads", 2)));
            auto* sc = new SelectorCell();
            sc->init("下载线程数", {"1（最稳）", "2（推荐）", "3", "4", "5", "6（最快）"}, n - 1, [](int i) {
                yomi::setSettings({{"download_threads", i + 1}});
                Application::notify("下载线程数：" + std::to_string(i + 1) + "（下一话开始生效）");
            });
            box->addView(sc);
            box->addView(ui::note("一次下载一话，这里是同时下载的图片数。下载经常出错时调低。"));
        }

        box->addView(ui::header("漫画源"));
        addSourceSettings();

        box->addView(ui::header("存储"));
        cacheCell = ui::cell("清除图片缓存", "正在计算…");
        cacheCell->registerClickAction([this](View*) {
            ui::confirm("清除所有已缓存的图片（不含已下载的章节）？", [this] {
                auto r = yomi::call(yomi::cmd("cache_clear"));
                if (r.ok) {
                    Application::notify("已释放 " + humanSize(r.data.value("freed_bytes", 0LL)));
                    cacheCell->setDetailText("0 KB");
                } else {
                    Application::notify("清除失败：" + r.error);
                }
            });
            return true;
        });
        box->addView(cacheCell);
        std::weak_ptr<bool> w = alive.weak();
        yomi::runAsync([this, w] {
            long long n = dirSize(yomi::dataRoot() + "/cache");
            brls::sync([this, w, n] {
                auto a = w.lock();
                if (a && *a) cacheCell->setDetailText(humanSize(n));
            });
        });

        box->addView(ui::header("关于"));
        auto v = yomi::call(yomi::cmd("version"));
        box->addView(ui::cell("漫猫 Comicat", yomi::versionLabel()));
        box->addView(ui::cell("核心版本", v.ok ? v.data.value("core", "?") : "?"));
        box->addView(ui::cell("GitHub", nxzoo::repoLabel()));
        box->addView(ui::cell("许可证", "Apache-2.0"));
        box->addView(ui::cell("数据目录", yomi::dataRoot()));
        box->addView(ui::note("漫猫不内置任何漫画源。阅读器的设计参考 Uchiyomi（MPL-2.0）。"
                              "界面基于 borealis，字体 Noto Sans SC（OFL）。"));
        box->addView(ui::header("更新与反馈"));
        for (auto* v : nxzoo::settingsCells()) box->addView(v);
    }

private:
    void addBool(const std::string& title, const std::string& key, const std::string& desc, bool def) {
        auto* b = new BooleanCell();
        b->init(title, s.value(key, def), [key](bool on) { yomi::setSettings({{key, on}}); });
        box->addView(b);
        box->addView(ui::note(desc));
    }

    // 漫画源: the repository, then each installed source (on/off, its settings).
    void addSourceSettings() {
        box->addView(ui::note("漫猫不内置任何漫画源。填入你自己选择的源仓库地址（含 index.json 的目录或 GitHub 仓库地址），"
                              "再从仓库安装漫画源；也可以把 .wasm 源文件放到 " + yomi::dataRoot() + "/plugins/。"
                              "请只使用你有权访问的内容来源，源和内容与本项目无关。"));
        auto repo = yomi::call(yomi::cmd("plugin_repo"));
        std::string url = repo.ok ? repo.data.value("url", "") : "";
        auto* repoCell = ui::cell("源仓库地址", url.empty() ? "未设置" : ui::clip(url, 60));
        repoCell->registerClickAction([repoCell](View*) {
            auto cur = yomi::call(yomi::cmd("plugin_repo"));
            ui::openKeyboard("输入源仓库地址（http…）", cur.ok ? cur.data.value("url", "") : "", [repoCell](std::string v) {
                yomi::call(yomi::cmd("plugin_repo_set", {{"url", v}}));
                repoCell->setDetailText(v.empty() ? "未设置" : ui::clip(v, 60));
                if (!v.empty()) openSourceRepo();
            }, true);
            return true;
        });
        box->addView(repoCell);
        auto* manage = ui::cell("安装 / 更新漫画源", "从源仓库");
        manage->registerClickAction([](View*) {
            auto cur = yomi::call(yomi::cmd("plugin_repo"));
            if (!cur.ok || cur.data.value("url", "").empty()) {
                Application::notify("请先填写源仓库地址");
                return true;
            }
            openSourceRepo();
            return true;
        });
        box->addView(manage);
        {
            auto* b = new BooleanCell();
            b->init("显示 18+ 源", s.value("show_nsfw", false), [](bool on) {
                yomi::setSettings({{"show_nsfw", on}});
                Application::notify(on ? "已显示 18+ 源（重新进入浏览页生效）" : "已隐藏 18+ 源");
            });
            box->addView(b);
        }
        auto inst = yomi::call(yomi::cmd("plugin_installed"));
        if (!inst.ok) return;
        bool showNsfw = s.value("show_nsfw", false);
        yomi::Json disabled = s.contains("disabled_sources") ? s["disabled_sources"] : yomi::Json::array();
        for (auto& p : inst.data.value("plugins", yomi::Json::array())) {
            std::string id = p.value("id", ""), name = p.value("name", id);
            if (p.value("nsfw", false) && !showNsfw) continue;
            bool on = std::find(disabled.begin(), disabled.end(), id) == disabled.end();
            auto* b = new BooleanCell();
            b->init("启用 " + name + "  " + p.value("version", ""), on, [this, id](bool en) { toggleSource(id, en); });
            box->addView(b);
            if (p.value("has_settings", false)) {
                auto* c = ui::cell("　" + name + " 的设置");
                c->registerClickAction([id, name](View*) {
                    openPluginSettings(id, name);
                    return true;
                });
                box->addView(c);
            }
        }
        for (auto& e : inst.data.value("errors", yomi::Json::array()))
            box->addView(ui::note("无法载入 " + e.value("file", "") + "：" + e.value("error", ""), nvgRGB(230, 120, 100)));
    }

    void toggleSource(const std::string& id, bool on) {
        auto cur = yomi::settings();
        yomi::Json list = yomi::Json::array();
        for (auto& x : cur.value("disabled_sources", yomi::Json::array()))
            if (x.is_string() && x.get<std::string>() != id) list.push_back(x);
        if (!on) list.push_back(id);
        s["disabled_sources"] = list;
        yomi::setSettings({{"disabled_sources", list}});
    }

    yomi::Json s;
    DetailCell* cacheCell = nullptr;
};

}  // namespace

View* createHistoryTab() { return new HistoryTab(); }
View* createDownloadsTab() { return new DownloadsTab(); }
View* createSettingsTab() { return new SettingsTab(); }

View* MainActivity::createContentView() {
    auto* tabs = new TabFrame();
    tabs->addTab("书架", createLibraryTab);
    tabs->addTab("浏览", createBrowseTab);
    tabs->addTab("搜索", createSearchTab);
    tabs->addTab("历史", createHistoryTab);
    tabs->addTab("下载", createDownloadsTab);
    tabs->addSeparator();
    tabs->addTab("设置", createSettingsTab);
    auto* frame = new AppletFrame(tabs);
    frame->setTitle("漫猫  " + yomi::versionLabel());
    return frame;
}
