// 书架: favourite covers; one that got new chapters shows how many chapters after the one last
// read are left ("n 话未看", kept by the core until the newest is read). The core checks every
// favourite at startup; Y checks again.
#include <map>

#include "app/activities.hpp"

using namespace brls;

namespace {

std::string keyOf(const std::string& source, const std::string& url) { return source + "|" + url; }

class LibraryTab : public Box {
public:
    LibraryTab() : Box(Axis::COLUMN) {
        setGrow(1.0f);
        Box* content;
        addView(ui::scrollList(&content));
        status = ui::note("");
        content->addView(status);
        grid = new CardGrid(4);
        content->addView(grid);
        registerAction("检查更新", BUTTON_Y, [this](View*) {
            refresh();
            return true;
        });
        build();
    }
    ~LibraryTab() override {}

private:
    void build() {
        auto r = yomi::call(yomi::cmd("library_list"));
        if (!r.ok) {
            status->setText("读取书架失败：" + r.error);
            return;
        }
        if (!r.data.is_array() || r.data.empty()) {
            status->setText("书架是空的。在漫画页点「收藏」，或在浏览 / 搜索结果里按 X 收藏。");
            return;
        }
        status->setText(std::to_string(r.data.size()) + " 部 · A 打开 · X 移出书架 · Y 检查更新");
        std::map<std::string, int> unwatched;
        auto u = yomi::call(yomi::cmd("library_updates"));
        if (u.ok && u.data.is_array())
            for (auto& x : u.data) unwatched[keyOf(x.value("source", ""), x.value("url", ""))] = x.value("unwatched", 0);
        for (auto& e : r.data) {
            MangaRef m{e.value("source", ""), e.value("url", ""), e.value("title", ""), e.value("cover", "")};
            auto* card = new CoverCard(m.source, m.title, "", m.cover);
            auto it = unwatched.find(keyOf(m.source, m.url));
            if (it != unwatched.end()) card->setBadge(it->second);
            card->registerClickAction([m](View*) {
                openManga(m);
                return true;
            });
            card->registerAction("移出书架", BUTTON_X, [m, card](View*) {
                ui::confirm("把「" + m.title + "」移出书架？", [m, card] {
                    yomi::call(yomi::cmd("library_remove", {{"source", m.source}, {"url", m.url}}));
                    ui::hideFocused(card);  // never delete the focused view from its own action
                    Application::notify("已移出书架");
                });
                return true;
            });
            grid->addCard(card);
            cards[keyOf(m.source, m.url)] = card;
        }
    }

    void refresh() {
        if (refreshing) return;
        refreshing = true;
        Application::notify("正在检查更新…");
        yomi::request(yomi::cmd("library_refresh"), alive.weak(), [this](yomi::Result&& r) {
            refreshing = false;
            if (!r.ok) {
                Application::notify("检查更新失败：" + r.error);
                return;
            }
            int total = 0;
            for (auto& e : r.data) {
                int n = e.value("unwatched", 0);
                total += n > 0;
                auto it = cards.find(keyOf(e.value("source", ""), e.value("url", "")));
                if (it != cards.end()) it->second->setBadge(n);
            }
            Application::notify(total ? std::to_string(total) + " 部有更新" : "没有新章节");
        });
    }

    Label* status = nullptr;
    CardGrid* grid = nullptr;
    std::map<std::string, CoverCard*> cards;
    bool refreshing = false;
    yomi::Alive alive;
};

}  // namespace

View* createLibraryTab() { return new LibraryTab(); }
