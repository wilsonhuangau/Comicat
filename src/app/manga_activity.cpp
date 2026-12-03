// Manga page: cover, info, actions and the chapter list.
#include <algorithm>
#include <map>
#include <set>

#include "app/activities.hpp"

using namespace brls;

ReaderArgs readerArgsFrom(const MangaRef& manga, const yomi::Json& details, const std::string& chapterUrl, int page) {
    ReaderArgs a;
    a.manga = manga;
    if (details.contains("chapters") && details["chapters"].is_array()) {
        const auto& list = details["chapters"];
        for (auto it = list.rbegin(); it != list.rend(); ++it)  // newest first -> reading order
            a.chapters.push_back({it->value("url", ""), it->value("name", "")});
    }
    a.chapter = 0;
    a.page = 0;
    for (size_t i = 0; i < a.chapters.size(); i++)
        if (!chapterUrl.empty() && a.chapters[i].url == chapterUrl) {
            a.chapter = (int)i;
            a.page = std::max(0, page);
        }
    return a;
}

namespace {

constexpr int kPageSize = 50;  // chapters per page (borealis lays out every row, long lists crawl)

struct Chapter {
    std::string url, name, group;
};

class MangaActivity : public Activity {
public:
    explicit MangaActivity(MangaRef m) : ref(std::move(m)) {
        pollTimer.setPeriod(1000);
        pollTimer.setCallback([this] { refreshDownloads(); });
    }
    ~MangaActivity() override { pollTimer.stop(); }

    View* createContentView() override {
        auto* root = new Box(Axis::ROW);
        root->setGrow(1.0f);

        auto* left = new Box(Axis::COLUMN);
        left->setWidth(300);
        left->setPadding(30, 20, 30, 40);
        cover = new PicView();
        cover->setWidth(240);
        cover->setHeight(336);
        cover->setCornerRadius(8);
        left->addView(cover);
        root->addView(left);
        PicView* c = cover;
        covers::load(ref.source, ref.cover, alive.weak(), [c](std::shared_ptr<imaging::Pixels> px) { c->setPixels(std::move(px)); });

        Box* content;
        root->addView(ui::scrollList(&content));
        content->setPaddingLeft(10);
        body = content;
        status = ui::note("正在加载…");
        body->addView(status);

        frame = new AppletFrame(root);
        frame->setTitle(ref.title);
        load();
        return frame;
    }

private:
    void load() {
        status->setText("正在加载…");
        yomi::request(yomi::cmd("details", {{"source", ref.source}, {"url", ref.url}}), alive.weak(), [this](yomi::Result&& r) {
            if (!r.ok) {
                body->clearViews();
                status = ui::note("加载失败：" + r.error, nvgRGB(230, 120, 110));
                body->addView(status);
                auto* retry = ui::cell("重试", "按 A 重新加载");
                retry->registerClickAction([this, retry](View*) {
                    // Not clearViews here: that would free this focused button. load() rebuilds
                    // the body (and moves focus) when the answer arrives.
                    retry->setDetailText("正在加载…");
                    load();
                    return true;
                });
                body->addView(retry);
                Application::giveFocus(retry);
                return;
            }
            data = std::move(r.data);
            bool offline = data.value("offline", false);
            render();
            if (offline) Application::notify("没有网络，显示的是离线保存的资料");
        });
    }

    void render() {
        body->clearViews();
        auto& d = data["details"];
        if (d.contains("title") && !d.value("title", "").empty()) ref.title = d.value("title", "");
        if (frame) frame->setTitle(ref.title);
        if (ref.cover.empty() && !d.value("cover", "").empty()) {
            // Opened from a list without a cover (history, a source's index pages): use the details one.
            ref.cover = d.value("cover", "");
            PicView* c = cover;
            covers::load(ref.source, ref.cover, alive.weak(), [c](std::shared_ptr<imaging::Pixels> px) { c->setPixels(std::move(px)); });
        }
        chapters.clear();
        for (auto& c : data["chapters"]) chapters.push_back({c.value("url", ""), c.value("name", ""), c.value("group", "")});
        readSet.clear();
        for (auto& u : data["read"]) readSet.insert(u.get<std::string>());
        downloaded.clear();
        for (auto& u : data["downloaded"]) downloaded.insert(u.get<std::string>());
        history = data.contains("history") && data["history"].is_object() ? data["history"] : yomi::Json();
        indexOf.clear();
        for (size_t i = 0; i < chapters.size(); i++) indexOf[chapters[i].url] = i;
        dl.clear();
        pollTimer.stop();

        auto* title = new Label();
        title->setText(ref.title);
        title->setFontSize(30);
        title->setIsWrapping(true);
        title->setMargins(10, 10, 6, 10);
        body->addView(title);

        std::string meta;
        auto add = [&](const std::string& s) {
            if (s.empty()) return;
            meta += (meta.empty() ? "" : "  ·  ") + s;
        };
        add(d.value("author", ""));
        add(d.value("genre", ""));
        std::string st = d.value("status", "unknown");
        add(st == "ongoing" ? "连载中" : st == "completed" ? "已完结" : "");
        add(std::to_string(chapters.size()) + " 章");
        body->addView(ui::note(meta, nvgRGB(190, 190, 190)));

        std::string desc = d.value("description", "");
        if (!desc.empty()) {
            auto* box = new Box(Axis::COLUMN);
            box->setFocusable(true);
            box->setPadding(8, 10, 8, 10);
            box->setMargins(0, 6, 8, 6);
            box->setCornerRadius(6);
            auto* l = new Label();
            l->setFontSize(18);
            l->setTextColor(nvgRGB(185, 185, 185));
            l->setIsWrapping(true);
            l->setText(ui::clip(desc, 360));
            box->addView(l);
            box->registerAction("全文", BUTTON_A, [desc](View*) {
                auto* dlg = new Dialog(ui::clip(desc, 1800));
                dlg->addButton("关闭", [] {});
                dlg->open();
                return true;
            });
            body->addView(box);
        }

        auto* buttons = new Box(Axis::ROW);
        buttons->setMargins(8, 6, 14, 6);
        continueBtn = makeButton(buttons, "", 190, [this] {
            if (chapters.empty()) return;
            if (history.is_object() && !history.value("chapter_url", "").empty())
                read(history.value("chapter_url", ""), history.value("page", 0));
            else read(chapters.back().url, 0);
        });
        updateContinue();
        makeButton(buttons, "从第一话开始", 150, [this] {
            if (!chapters.empty()) read(chapters.back().url, 0);
        });
        favBtn = makeButton(buttons, "收藏", 110, [this] { toggleFavourite(); });
        updateFav();
        makeButton(buttons, "下载全部", 130, [this] { downloadAll(); });
        makeButton(buttons, "删除下载", 130, [this] { deleteDownloads(); });
        body->addView(buttons);

        // The nav cells live outside chapterBox so pressing them never deletes the focused view.
        pageCount = std::max<size_t>(1, (chapters.size() + kPageSize - 1) / kPageSize);
        page = 0;
        if (history.is_object()) {  // open on the page holding the chapter being read
            auto it = indexOf.find(history.value("chapter_url", ""));
            if (it != indexOf.end()) page = it->second / kPageSize;
        }
        addNav(topPrev, topNext);
        chapterBox = new Box(Axis::COLUMN);
        body->addView(chapterBox);
        addNav(bottomPrev, bottomNext);
        rows.assign(chapters.size(), nullptr);
        showPage();
        if (chapters.empty()) chapterBox->addView(ui::note("没有章节"));
        Application::giveFocus(continueBtn);
        refreshDownloads();  // marks the rows and starts polling if this manga is already downloading
    }

    Button* makeButton(Box* row, const std::string& text, float width, std::function<void()> fn) {
        auto* b = new Button();
        b->setText(text);
        b->setFontSize(18);
        b->setWidth(width);
        b->setHeight(48);
        b->setMarginRight(12);
        b->registerClickAction([fn](View*) {
            fn();
            return true;
        });
        row->addView(b);
        return b;
    }

    void updateContinue() {
        std::string t = "开始阅读";
        if (history.is_object() && !history.value("chapter_name", "").empty())
            t = "继续：" + ui::clip(history.value("chapter_name", ""), 18) + " P" + std::to_string(history.value("page", 0) + 1);
        continueBtn->setText(t);
    }

    void updateFav() {
        auto r = yomi::call(yomi::cmd("library_contains", {{"source", ref.source}, {"url", ref.url}}));
        isFav = r.ok && r.data.is_boolean() && r.data.get<bool>();
        favBtn->setText(isFav ? "已收藏" : "收藏");
    }

    void toggleFavourite() {
        if (isFav) {
            yomi::call(yomi::cmd("library_remove", {{"source", ref.source}, {"url", ref.url}}));
            Application::notify("已移出书架");
        } else {
            yomi::call(yomi::withBoth("library_add", "manga", ref.toJson()));
            Application::notify("已加入书架");
        }
        updateFav();
    }

    void addNav(DetailCell*& prev, DetailCell*& next) {
        prev = ui::cell("‹ 上一页", "");
        prev->registerClickAction([this](View*) { return turnPage(-1); });
        next = ui::cell("下一页 ›", "");
        next->registerClickAction([this](View*) { return turnPage(1); });
        body->addView(prev);
        body->addView(next);
    }

    bool turnPage(int delta) {
        long np = std::max(0L, std::min((long)pageCount - 1, (long)page + delta));
        if ((size_t)np == page) return true;
        page = (size_t)np;
        showPage();
        return true;
    }

    void showPage() {
        bool showNav = pageCount > 1;
        size_t begin = page * kPageSize, end = std::min(chapters.size(), begin + kPageSize);
        std::string info = "第 " + std::to_string(page + 1) + " / " + std::to_string(pageCount) + " 页 · 第 " +
                           std::to_string(begin + 1) + "–" + std::to_string(end) + " 章（共 " + std::to_string(chapters.size()) + "）";
        for (auto* c : {topPrev, topNext, bottomPrev, bottomNext}) {
            c->setVisibility(showNav ? Visibility::VISIBLE : Visibility::GONE);
            c->setDetailText(info);
        }
        chapterBox->clearViews();
        std::fill(rows.begin(), rows.end(), nullptr);
        for (size_t i = begin; i < end; i++) {
            const auto& ch = chapters[i];
            if (!ch.group.empty() && (i == begin || chapters[i - 1].group != ch.group)) chapterBox->addView(ui::header(ch.group));
            auto* c = ui::cell(ch.name, "");
            rows[i] = c;
            styleRow(i);
            c->registerClickAction([this, i](View*) {
                read(chapters[i].url, 0);
                return true;
            });
            c->registerAction("下载…", BUTTON_X, [this, i](View*) {
                downloadMenu(i);
                return true;
            });
            c->registerAction("已读/未读", BUTTON_Y, [this, i](View*) {
                bool now = !readSet.count(chapters[i].url);
                yomi::call(yomi::cmd("mark_read", {{"source", ref.source}, {"manga_url", ref.url}, {"chapter_urls", yomi::Json::array({chapters[i].url})}, {"read", now}}));
                if (now) readSet.insert(chapters[i].url);
                else readSet.erase(chapters[i].url);
                styleRow(i);
                return true;
            });
            chapterBox->addView(c);
        }
    }

    void styleRow(size_t i) {
        if (i >= rows.size() || !rows[i]) return;
        const std::string& url = chapters[i].url;
        bool isRead = readSet.count(url) > 0;
        std::string detail;
        auto it = dl.find(url);
        const std::string state = it == dl.end() ? "" : it->second.state;
        if (state == "queued") detail = "排队中";
        else if (state == "running") detail = "下载中" + (it->second.total > 0 ? " " + std::to_string(it->second.done) + "/" + std::to_string(it->second.total) : std::string());
        else if (state == "paused") detail = "已暂停";
        else if (state == "error") detail = "下载失败";
        else if (state == "done" || downloaded.count(url)) detail = "↓ 已下载";
        if (isRead) detail += (detail.empty() ? "" : "  ") + std::string("已读");
        rows[i]->setDetailText(detail);
        rows[i]->setTextColor(isRead ? nvgRGB(120, 120, 120) : nvgRGB(235, 235, 235));
    }

    void styleAll() {
        for (size_t i = 0; i < rows.size(); i++) styleRow(i);
    }

    void styleUrl(const std::string& url) {
        auto it = indexOf.find(url);
        if (it != indexOf.end()) styleRow(it->second);
    }

    // Reads this manga's records from download_list, restyles the rows that changed and keeps the
    // 1 s poll running exactly while some chapter is queued or running.
    void refreshDownloads() {
        auto r = yomi::call(yomi::cmd("download_list"));
        if (!r.ok || !r.data.is_array()) return;
        std::map<std::string, Dl> now;
        bool active = false;
        for (auto& d : r.data) {
            if (d.value("source", "") != ref.source || d.value("manga_url", "") != ref.url) continue;
            Dl x{d.value("state", ""), d.value("done", 0), d.value("total", 0)};
            if (x.state == "queued" || x.state == "running") active = true;
            if (x.state == "done") downloaded.insert(d.value("chapter_url", ""));
            now[d.value("chapter_url", "")] = x;
        }
        std::vector<std::string> changed;
        for (auto& [u, x] : now) {
            auto it = dl.find(u);
            if (it == dl.end() || it->second.state != x.state || it->second.done != x.done || it->second.total != x.total) changed.push_back(u);
        }
        for (auto& [u, x] : dl)
            if (!now.count(u)) {  // the record was removed elsewhere (下载 tab)
                downloaded.erase(u);
                changed.push_back(u);
            }
        dl = std::move(now);
        for (auto& u : changed) styleUrl(u);
        if (active) startPolling();
        else stopPolling();
    }

    void startPolling() {
        if (!pollTimer.isRunning()) pollTimer.start();
    }

    void stopPolling() {
        if (pollTimer.isRunning()) pollTimer.stop();
    }

    void read(const std::string& chapterUrl, int page) {
        ReaderArgs args = readerArgsFrom(ref, data, chapterUrl, page);
        std::weak_ptr<bool> w = alive.weak();
        args.onRead = [this, w](const std::string& url) {
            auto a = w.lock();
            if (!a || !*a) return;
            readSet.insert(url);
            for (size_t i = 0; i < chapters.size(); i++)
                if (chapters[i].url == url) styleRow(i);
        };
        args.onProgress = [this, w](const std::string& url, const std::string& name, int page) {
            auto a = w.lock();
            if (!a || !*a) return;
            history = {{"chapter_url", url}, {"chapter_name", name}, {"page", page}};
            updateContinue();
        };
        openReader(std::move(args));
    }

    bool busy(size_t i) const {
        const std::string& url = chapters[i].url;
        if (downloaded.count(url)) return true;
        auto it = dl.find(url);
        return it != dl.end() && (it->second.state == "queued" || it->second.state == "running" || it->second.state == "done");
    }

    // Queues the given chapters (in the order given), skipping the ones already downloaded or in the queue.
    void download(const std::vector<size_t>& idx) {
        std::vector<size_t> todo;
        for (size_t i : idx)
            if (!busy(i)) todo.push_back(i);
        if (todo.empty()) {
            Application::notify("没有需要下载的章节");
            return;
        }
        yomi::Json list = yomi::Json::array();
        for (size_t i : todo) list.push_back({{"url", chapters[i].url}, {"name", chapters[i].name}});
        yomi::Json c = yomi::cmd("download_enqueue", {{"source", ref.source},
                                                      {"manga", {{"url", ref.url}, {"title", ref.title}, {"cover", ref.cover}}},
                                                      {"chapters", list}});
        yomi::request(c, alive.weak(), [this, todo](yomi::Result&& r) {
            if (!r.ok) {
                Application::notify("加入下载失败：" + r.error);
                return;
            }
            Application::notify("已加入下载队列：" + std::to_string(r.data.value("queued", 0)) + " 章");
            for (size_t i : todo) {
                dl[chapters[i].url] = {"queued", 0, 0};
                styleRow(i);
            }
            startPolling();
        });
    }

    void downloadAll() {
        if (chapters.empty()) return;
        ui::confirm("下载全部 " + std::to_string(chapters.size()) + " 章？", [this] {
            std::vector<size_t> all;
            for (size_t i = chapters.size(); i-- > 0;) all.push_back(i);  // oldest first
            download(all);
        });
    }

    // `chapters` is newest first: chapter i ... 0 is "from here to the latest", queued oldest first.
    void downloadMenu(size_t i) {
        std::weak_ptr<bool> w = alive.weak();
        auto* dlg = new Dialog("下载：" + ui::clip(chapters[i].name, 60));
        dlg->addButton("下载本话", [this, w, i] {
            auto a = w.lock();
            if (a && *a) download({i});
        });
        dlg->addButton("从这一话下载到最新（共 " + std::to_string(i + 1) + " 话）", [this, w, i] {
            auto a = w.lock();
            if (!a || !*a) return;
            std::vector<size_t> range;
            for (size_t k = i + 1; k-- > 0;) range.push_back(k);
            download(range);
        });
        dlg->addButton("取消", [] {});
        dlg->open();
    }

    void deleteDownloads() {
        refreshDownloads();
        if (downloaded.empty() && dl.empty()) {
            Application::notify("没有已下载的章节");
            return;
        }
        ui::confirm("删除本作品全部已下载章节？", [this] {
            yomi::request(yomi::cmd("download_delete_manga", {{"source", ref.source}, {"manga_url", ref.url}}), alive.weak(), [this](yomi::Result&& r) {
                if (!r.ok) {
                    Application::notify("删除下载失败：" + r.error);
                    return;
                }
                downloaded.clear();
                dl.clear();
                stopPolling();
                styleAll();
                Application::notify("已删除 " + std::to_string(r.data.value("deleted", 0)) + " 章下载");
            });
        });
    }

    struct Dl {
        std::string state;
        int done = 0, total = 0;
    };

    MangaRef ref;
    yomi::Json data, history;
    std::vector<Chapter> chapters;
    std::set<std::string> readSet, downloaded;
    std::vector<DetailCell*> rows;
    std::map<std::string, size_t> indexOf;  // chapter url -> index
    std::map<std::string, Dl> dl;           // this manga's download records by chapter url
    RepeatingTimer pollTimer;               // 1 s download_list poll, runs only while something is queued/running
    size_t page = 0, pageCount = 1;
    bool isFav = false;
    PicView* cover = nullptr;
    AppletFrame* frame = nullptr;
    Box *body = nullptr, *chapterBox = nullptr;
    Label* status = nullptr;
    Button *continueBtn = nullptr, *favBtn = nullptr;
    DetailCell *topPrev = nullptr, *topNext = nullptr, *bottomPrev = nullptr, *bottomNext = nullptr;
    yomi::Alive alive;
};

}  // namespace

void openManga(const MangaRef& manga) { Application::pushActivity(new MangaActivity(manga)); }
