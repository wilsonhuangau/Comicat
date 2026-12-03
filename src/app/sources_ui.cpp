// 设置 → 漫画源: the source repository, installing / updating / removing source plugins, and the
// settings each plugin declares. Comicat ships without any source; see rust/src/plugin.rs.

#include "app/activities.hpp"

using namespace brls;

namespace {

class ListScreen : public Box {
public:
    ListScreen() : Box(Axis::COLUMN) {
        setGrow(1.0f);
        addView(ui::scrollList(&box));
    }

protected:
    Box* box = nullptr;
    yomi::Alive alive;
};

std::string versionText(const yomi::Json& e) {
    std::string v = e.value("version", "");
    if (!e.contains("installed") || e["installed"].is_null()) return v.empty() ? "未安装" : "未安装 · " + v;
    std::string have = e["installed"].get<std::string>();
    if (!v.empty() && v != have) return "可更新 " + have + " → " + v;
    return "已安装 " + have;
}

// The repository's sources: A installs or updates, or (when up to date) removes.
class RepoScreen : public ListScreen {
public:
    RepoScreen() {
        refresh = ui::cell("刷新列表");
        refresh->registerClickAction([this](View*) {
            reload();
            return true;
        });
        box->addView(refresh);
        list = new Box(Axis::COLUMN);
        box->addView(list);
        reload();
    }

private:
    void reload() {
        // Focus must leave the rows before they are destroyed.
        ui::parkFocus(list, refresh);
        list->clearViews();
        status = ui::note("正在读取源仓库…");
        list->addView(status);
        yomi::request(yomi::cmd("plugin_available"), alive.weak(), [this](yomi::Result&& r) {
            if (!r.ok) {
                status->setText("读取失败：" + r.error);
                return;
            }
            status->setText(r.data.empty() ? "这个仓库里没有漫画源。" : "A 安装 / 更新；已是最新版时 A 卸载。");
            for (auto& e : r.data) addEntry(e);
        });
    }

    void addEntry(const yomi::Json& e) {
        std::string id = e.value("id", "");
        std::string name = e.value("name", id) + (e.value("nsfw", false) ? "（18+）" : "");
        auto* c = ui::cell(name, versionText(e));
        bool installed = e.contains("installed") && !e["installed"].is_null();
        bool upToDate = installed && e["installed"].get<std::string>() == e.value("version", "");
        c->registerClickAction([this, c, id, name, upToDate](View*) {
            if (busy) return true;
            if (upToDate) {
                ui::confirm("卸载「" + name + "」？书架、历史和已下载的章节会保留。", [this, id] {
                    auto r = yomi::call(yomi::cmd("plugin_uninstall", {{"id", id}}));
                    Application::notify(r.ok ? "已卸载" : "卸载失败：" + r.error);
                    reload();
                });
                return true;
            }
            busy = true;
            c->setDetailText("正在下载…");
            yomi::request(yomi::cmd("plugin_install", {{"id", id}}), alive.weak(), [this, c](yomi::Result&& r) {
                busy = false;
                if (r.ok) {
                    c->setDetailText("已安装 " + r.data.value("version", ""));
                    Application::notify("已安装「" + r.data.value("name", "") + "」");
                } else {
                    c->setDetailText("安装失败");
                    Application::notify(r.error);
                }
            });
            return true;
        });
        list->addView(c);
    }

    DetailCell* refresh = nullptr;
    Box* list = nullptr;
    Label* status = nullptr;
    bool busy = false;
};

class PluginSettingsScreen : public ListScreen {
public:
    explicit PluginSettingsScreen(std::string id) : id(std::move(id)) {
        auto r = yomi::call(yomi::cmd("plugin_settings", {{"id", this->id}}));
        if (!r.ok) {
            box->addView(ui::note(r.error));
            return;
        }
        for (auto& s : r.data) add(s);
        auto* reset = ui::cell("恢复默认设置");
        reset->registerClickAction([this, r](View*) {
            ui::confirm("把这个源的设置恢复为默认值？", [this, r] {
                for (auto& s : r.data) set(s.value("key", ""), s.value("default", ""));
                Application::notify("已恢复默认（重新进入后显示）");
            });
            return true;
        });
        box->addView(reset);
    }

private:
    void set(const std::string& key, const std::string& value) {
        auto r = yomi::call(yomi::cmd("plugin_setting_set", {{"id", id}, {"key", key}, {"value", value}}));
        if (!r.ok) Application::notify("保存失败：" + r.error);
    }

    void add(const yomi::Json& s) {
        std::string key = s.value("key", ""), title = s.value("title", key), hint = s.value("hint", "");
        std::string value = s.value("value", "");
        if (s.value("kind", "text") == "bool") {
            auto* b = new BooleanCell();
            b->init(title, value == "true", [this, key](bool on) { set(key, on ? "true" : "false"); });
            box->addView(b);
            if (!hint.empty()) box->addView(ui::note(hint));
            return;
        }
        auto* c = ui::cell(title, value.empty() ? "（空）" : ui::clip(value, 60));
        auto cur = std::make_shared<std::string>(value);
        c->registerClickAction([this, c, key, title, hint, cur](View*) {
            ui::openKeyboard(hint.empty() ? title : hint, *cur, [this, c, key, cur](std::string v) {
                *cur = v;
                set(key, v);
                c->setDetailText(v.empty() ? "（空）" : ui::clip(v, 60));
            }, true);
            return true;
        });
        box->addView(c);
    }

    std::string id;
};

class ScreenActivity : public Activity {
public:
    ScreenActivity(std::string title, std::function<View*()> make) : title(std::move(title)), make(std::move(make)) {}
    View* createContentView() override {
        auto* frame = new AppletFrame(make());
        frame->setTitle(title);
        return frame;
    }

private:
    std::string title;
    std::function<View*()> make;
};

}  // namespace

void openSourceRepo() {
    Application::pushActivity(new ScreenActivity("源仓库", [] { return new RepoScreen(); }));
}

void openPluginSettings(const std::string& id, const std::string& name) {
    Application::pushActivity(new ScreenActivity(name + " 的设置", [id] { return new PluginSettingsScreen(id); }));
}
