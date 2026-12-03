// 搜索: one `search` request per enabled source, in parallel; results are grouped by source and
// appear as each source answers. A failing source shows its error line.
#include "app/activities.hpp"

using namespace brls;

namespace {

class SearchTab : public Box {
public:
    SearchTab() : Box(Axis::COLUMN) {
        setGrow(1.0f);
        Box* content;
        addView(ui::scrollList(&content));
        input = ui::cell("搜索漫画", "按 A 输入关键词");
        input->registerClickAction([this](View*) {
            ask();
            return true;
        });
        content->addView(input);
        status = ui::note("会同时搜索所有已启用的漫画源，结果按源分组显示。");
        content->addView(status);
        results = new Box(Axis::COLUMN);
        content->addView(results);
        registerAction("搜索", BUTTON_Y, [this](View*) {
            ask();
            return true;
        });
    }

private:
    void ask() {
        ui::openKeyboard("输入漫画名称", lastQuery, [this](std::string q) { start(q); });
    }

    void start(const std::string& q) {
        lastQuery = q;
        input->setDetailText(q);
        for (uint64_t id : ids) yomi::cancel(id);
        ids.clear();
        ui::parkFocus(results, input);  // Y can be pressed on a result card
        results->clearViews();
        auto s = yomi::call(yomi::cmd("sources"));
        if (!s.ok || !s.data.is_array()) {
            status->setText("读取漫画源失败：" + s.error);
            return;
        }
        total = 0;
        finished = 0;
        hits = 0;
        for (auto& src : s.data) {
            if (!src.value("enabled", true)) continue;
            std::string id = src.value("id", "");
            std::string name = src.value("name", id);
            auto* group = new Box(Axis::COLUMN);
            auto* head = ui::header(name, "搜索中…");
            group->addView(head);
            results->addView(group);
            total++;
            uint64_t rid = yomi::request(
                yomi::cmd("search", {{"source", id}, {"page", 1}, {"query", q}, {"filters", yomi::Json::object()}}),
                alive.weak(), [this, group, head, id](yomi::Result&& r) {
                    finished++;
                    if (!r.ok) {
                        head->setSubtitle("失败");
                        group->addView(ui::note(r.error, nvgRGB(230, 120, 110)));
                    } else {
                        auto& items = r.data["items"];
                        head->setSubtitle(std::to_string(items.size()) + " 个结果");
                        if (items.empty()) group->addView(ui::note("没有结果"));
                        else hits++;
                        auto* grid = new CardGrid(4);
                        for (auto& it : items) {
                            MangaRef m{it.value("source", id), it.value("url", ""), it.value("title", ""), it.value("cover", "")};
                            auto* card = new CoverCard(m.source, m.title, it.value("author", ""), m.cover);
                            card->registerClickAction([m](View*) {
                                openManga(m);
                                return true;
                            });
                            grid->addCard(card);
                        }
                        group->addView(grid);
                    }
                    updateStatus();
                });
            ids.push_back(rid);
        }
        if (total == 0) status->setText("没有可用的漫画源：漫猫不内置任何源，请在 设置 → 漫画源 安装或启用");
        else updateStatus();
    }

    void updateStatus() {
        if (finished < total)
            status->setText("正在搜索「" + lastQuery + "」 " + std::to_string(finished) + "/" + std::to_string(total) + " 个源…");
        else
            status->setText("「" + lastQuery + "」搜索完成：" + std::to_string(hits) + " 个源有结果 · A 打开");
    }

    DetailCell* input = nullptr;
    Label* status = nullptr;
    Box* results = nullptr;
    std::string lastQuery;
    std::vector<uint64_t> ids;
    int total = 0, finished = 0, hits = 0;
    yomi::Alive alive;
};

}  // namespace

View* createSearchTab() { return new SearchTab(); }
