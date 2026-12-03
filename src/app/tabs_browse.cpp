// 浏览: the source list, and one source's screen (热门 / 最新 / filters / search, endless paging).
#include <map>

#include "app/activities.hpp"

using namespace brls;

namespace {

MangaRef refFrom(const yomi::Json& it, const std::string& fallbackSource) {
    return {it.value("source", fallbackSource), it.value("url", ""), it.value("title", ""), it.value("cover", "")};
}

void bindMangaCard(CoverCard* card, const MangaRef& m) {
    card->registerClickAction([m](View*) {
        openManga(m);
        return true;
    });
    card->registerAction("收藏", BUTTON_X, [m](View*) {
        auto has = yomi::call(yomi::cmd("library_contains", {{"source", m.source}, {"url", m.url}}));
        bool fav = has.ok && has.data.is_boolean() && has.data.get<bool>();
        if (fav) {
            yomi::call(yomi::cmd("library_remove", {{"source", m.source}, {"url", m.url}}));
            Application::notify("已移出书架：" + m.title);
        } else {
            yomi::call(yomi::withBoth("library_add", "manga", m.toJson()));
            Application::notify("已加入书架：" + m.title);
        }
        return true;
    });
}

class SourceScreen : public Box {
public:
    explicit SourceScreen(yomi::Json src) : Box(Axis::ROW), source(std::move(src)) {
        sourceId = source.value("id", "");
        setGrow(1.0f);

        // Left: mode and filters.
        auto* left = new Box(Axis::COLUMN);
        left->setWidth(300);
        left->setPadding(20, 10, 20, 30);
        addView(left);
        popularCell = ui::cell("热门", "");
        popularCell->registerClickAction([this](View*) {
            setMode(0);
            return true;
        });
        left->addView(popularCell);
        latestCell = ui::cell("最新", "");
        latestCell->registerClickAction([this](View*) {
            setMode(1);
            return true;
        });
        left->addView(latestCell);
        searchCell = ui::cell("搜索", "按 A 输入关键词");
        searchCell->registerClickAction([this](View*) {
            ui::openKeyboard("输入漫画名称", query, [this](std::string q) {
                query = q;
                setMode(2);
            });
            return true;
        });
        left->addView(searchCell);

        for (auto& f : source["filters"]) {
            std::string key = f.value("key", "");
            std::vector<std::string> labels;
            std::vector<std::string> values;
            int sel = 0;
            std::string def = f.value("default", "");
            for (auto& o : f["options"]) {
                values.push_back(o.at(0).get<std::string>());
                labels.push_back(o.at(1).get<std::string>());
                if (values.back() == def) sel = (int)values.size() - 1;
            }
            if (values.empty()) continue;
            filters[key] = values[sel];
            auto* sc = new SelectorCell();
            sc->init(f.value("title", key), labels, sel, [this, key, values](int i) {
                filters[key] = values[i];
                setMode(2);  // filters apply through search with an empty query
            });
            left->addView(sc);
        }

        // Right: results.
        Box* content;
        addView(ui::scrollList(&content));
        status = ui::note("");
        content->addView(status);
        retry = ui::cell("重试", "");
        retry->setVisibility(Visibility::GONE);
        retry->registerClickAction([this](View*) {
            retry->setDetailText("正在加载…");  // stays visible (and focused) until the page arrives
            loadNext();
            return true;
        });
        content->addView(retry);
        grid = new CardGrid(4);
        content->addView(grid);
        setMode(0);
    }

    ~SourceScreen() override {}

private:
    void setMode(int m) {
        mode = m;
        popularCell->setDetailText(m == 0 ? "●" : " ");
        latestCell->setDetailText(m == 1 ? "●" : " ");
        searchCell->setDetailText(m == 2 ? (query.empty() ? "筛选中" : query) : (query.empty() ? "按 A 输入关键词" : query));
        yomi::cancel(reqId);
        reqId = 0;
        loading = false;
        generation++;
        grid->clearCards();
        retry->setVisibility(Visibility::GONE);
        page = 0;
        hasNext = true;
        loadNext();
    }

    void loadNext() {
        if (loading || !hasNext) return;
        loading = true;
        int gen = generation;
        int nextPage = page + 1;
        status->setText(nextPage == 1 ? "正在加载…" : "正在加载第 " + std::to_string(nextPage) + " 页…");
        yomi::Json c;
        if (mode == 0) c = yomi::cmd("popular");
        else if (mode == 1) c = yomi::cmd("latest");
        else {
            c = yomi::cmd("search");
            c["query"] = query;
            c["filters"] = filters;
        }
        c["source"] = sourceId;
        c["page"] = nextPage;
        reqId = yomi::request(c, alive.weak(), [this, gen, nextPage](yomi::Result&& r) {
            if (gen != generation) return;
            loading = false;
            reqId = 0;
            if (!r.ok) {
                status->setText("加载失败：" + r.error);
                retry->setVisibility(Visibility::VISIBLE);
                retry->setDetailText("按 A 重试");
                if (nextPage == 1) Application::giveFocus(retry);
                return;
            }
            page = nextPage;
            hasNext = r.data.value("has_next", false);
            size_t before = grid->count();
            bool retryFocused = ui::focusInside(retry);
            for (auto& it : r.data["items"]) {
                MangaRef m = refFrom(it, sourceId);
                std::string sub = it.value("author", "");
                auto* card = new CoverCard(m.source, m.title, sub, m.cover);
                bindMangaCard(card, m);
                size_t idx = grid->count();
                card->onFocused = [this, idx] {
                    // Endless paging: focus reached the last row.
                    if (idx + grid->columns() >= grid->count()) loadNext();
                };
                grid->addCard(card);
            }
            if (retryFocused) Application::giveFocus(grid->count() > before ? (View*)grid->cardAt(before) : (View*)popularCell);
            retry->setVisibility(Visibility::GONE);
            if (grid->count() == 0) status->setText("没有结果");
            else status->setText(std::to_string(grid->count()) + " 部 · A 打开 · X 收藏" + (hasNext ? "" : " · 已到末尾"));
        });
    }

    yomi::Json source;
    std::string sourceId;
    int mode = 0;
    std::string query;
    std::map<std::string, std::string> filters;
    int page = 0, generation = 0;
    bool hasNext = true, loading = false;
    uint64_t reqId = 0;
    DetailCell *popularCell, *latestCell, *searchCell, *retry;
    Label* status = nullptr;
    CardGrid* grid = nullptr;
    yomi::Alive alive;
};

class SourceActivity : public Activity {
public:
    explicit SourceActivity(yomi::Json s) : src(std::move(s)) {}
    View* createContentView() override {
        auto* frame = new AppletFrame(new SourceScreen(src));
        frame->setTitle(src.value("name", src.value("id", "")));
        return frame;
    }

private:
    yomi::Json src;
};

class BrowseTab : public Box {
public:
    BrowseTab() : Box(Axis::COLUMN) {
        setGrow(1.0f);
        Box* content;
        addView(ui::scrollList(&content));
        auto r = yomi::call(yomi::cmd("sources"));
        if (!r.ok || !r.data.is_array()) {
            content->addView(ui::note("读取漫画源失败：" + (r.ok ? std::string("格式错误") : r.error)));
            return;
        }
        content->addView(ui::header("漫画源", "A 进入"));
        int shown = 0;
        for (auto& s : r.data) {
            if (!s.value("enabled", true)) continue;
            shown++;
            std::string name = s.value("name", s.value("id", ""));
            auto* c = ui::cell(name, s.value("nsfw", false) ? "18+" : "");
            yomi::Json sj = s;
            c->registerClickAction([sj](View*) {
                openSource(sj);
                return true;
            });
            content->addView(c);
        }
        if (shown == 0)
            content->addView(ui::note("还没有可用的漫画源。漫猫不内置任何源：请在 设置 → 漫画源 填入源仓库地址并安装，"
                                      "或在那里启用已安装的源。"));
    }
};

}  // namespace

void openSource(const yomi::Json& source) { Application::pushActivity(new SourceActivity(source)); }

View* createBrowseTab() { return new BrowseTab(); }
