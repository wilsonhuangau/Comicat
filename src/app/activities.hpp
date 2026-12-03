#pragma once

#include <borealis.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/cards.hpp"
#include "core/core.hpp"

// ---- shared UI helpers --------------------------------------------------------------------
namespace ui {
brls::ScrollingFrame* scrollList(brls::Box** content);
brls::Label* note(const std::string& text, NVGcolor color = nvgRGB(160, 160, 160));
brls::Header* header(const std::string& title, const std::string& subtitle = "");
brls::DetailCell* cell(const std::string& title, const std::string& detail = "");
void openKeyboard(const std::string& header, const std::string& initial, std::function<void(std::string)> cb,
                  bool allowEmpty = false);
void confirm(const std::string& text, std::function<void()> onYes);
std::string clip(const std::string& s, size_t maxBytes);  // UTF-8 safe, adds "…"

// Focus safety. Views removed with clearViews/removeView are deleted at the end of the frame;
// if focus (or the focus stack, while another activity is on top) still points at one, the
// next focus change calls into freed memory and the app crashes.
bool focusInside(brls::View* container);  // current focus is `container` or inside it
// If focus is inside `container`, move it to `fallback`. Call before clearing `container`.
bool parkFocus(brls::View* container, brls::View* fallback);
// No other activity (dialog, dropdown, reader) sits above the one holding `v`. When one does,
// the focus stack may hold a view of `v`, so lists under `v` must not be rebuilt yet.
bool onTop(brls::View* v);
// Hides `v` (GONE). If it held the focus, focus first moves to a neighbour so the cursor
// does not vanish on an invisible view.
void hideFocused(brls::View* v);
}  // namespace ui

// ---- models shared between screens ---------------------------------------------------------
struct MangaRef {
    std::string source, url, title, cover;
    yomi::Json toJson() const { return {{"source", source}, {"url", url}, {"title", title}, {"cover", cover}}; }
};

struct ReaderChapter {
    std::string url, name;
};

struct ReaderArgs {
    MangaRef manga;
    std::vector<ReaderChapter> chapters;  // reading order: oldest first
    int chapter = 0;
    int page = 0;
    // Both run on the UI thread (the manga page uses them to update its read marks).
    std::function<void(const std::string& chapterUrl)> onRead;
    std::function<void(const std::string& chapterUrl, const std::string& chapterName, int page)> onProgress;
};

// Builds reader arguments from a `details` result (chapters are newest first there).
ReaderArgs readerArgsFrom(const MangaRef& manga, const yomi::Json& details, const std::string& chapterUrl, int page);

// ---- activities -----------------------------------------------------------------------------
class MainActivity : public brls::Activity {
public:
    brls::View* createContentView() override;
};

void openManga(const MangaRef& manga);
void openReader(ReaderArgs args);
void openSource(const yomi::Json& source);  // one element of the `sources` result
void openSourceRepo();                                                   // 设置 → 漫画源 → 源仓库
void openPluginSettings(const std::string& id, const std::string& name);  // one source's settings

// Tab views
brls::View* createLibraryTab();
brls::View* createBrowseTab();
brls::View* createSearchTab();
brls::View* createHistoryTab();
brls::View* createDownloadsTab();
brls::View* createSettingsTab();

// Opens the reader for a history / download entry: loads the chapter list first.
void resumeFromHistory(const yomi::Json& entry, std::weak_ptr<bool> alive);
