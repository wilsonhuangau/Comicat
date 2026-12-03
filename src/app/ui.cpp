#include "app/activities.hpp"

using namespace brls;

namespace ui {

ScrollingFrame* scrollList(Box** content) {
    auto* frame = new ScrollingFrame();
    frame->setGrow(1.0f);
    // CENTERED: borealis' default (NATURAL) parks focus on the frame itself, which draws no
    // highlight, whenever the next item is not fully on screen; with tall cover cards that
    // left the cursor invisible after scrolling down and back up until the page was re-entered.
    frame->setScrollingBehavior(ScrollingBehavior::CENTERED);
    auto* box = new Box(Axis::COLUMN);
    box->setPadding(20, 40, 40, 40);
    frame->setContentView(box);
    *content = box;
    return frame;
}

Label* note(const std::string& text, NVGcolor color) {
    auto* l = new Label();
    l->setText(text);
    l->setFontSize(20);
    l->setMargins(16, 10, 16, 10);
    l->setTextColor(color);
    l->setIsWrapping(true);
    return l;
}

Header* header(const std::string& title, const std::string& subtitle) {
    auto* h = new Header();
    h->setTitle(title);
    if (!subtitle.empty()) h->setSubtitle(subtitle);
    return h;
}

DetailCell* cell(const std::string& title, const std::string& detail) {
    auto* c = new DetailCell();
    c->setText(title);
    // An empty detail label collapses the row's title in borealis' layout; keep a space instead.
    c->setDetailText(detail.empty() ? " " : detail);
    return c;
}

void openKeyboard(const std::string& header, const std::string& initial, std::function<void(std::string)> cb,
                  bool allowEmpty) {
    Application::getImeManager()->openForText(
        [cb, allowEmpty](std::string text) {
            if (allowEmpty || !text.empty()) cb(text);
        },
        header, "", 128, initial);
}

void confirm(const std::string& text, std::function<void()> onYes) {
    auto* d = new Dialog(text);
    d->addButton("取消", [] {});
    d->addButton("确定", [onYes] { onYes(); });
    d->open();
}

bool focusInside(View* container) {
    if (!container) return false;
    for (View* v = Application::getCurrentFocus(); v; v = v->hasParent() ? v->getParent() : nullptr)
        if (v == container) return true;
    return false;
}

bool parkFocus(View* container, View* fallback) {
    if (!focusInside(container)) return false;
    Application::giveFocus(fallback);
    return true;
}

bool onTop(View* v) {
    auto st = Application::getActivitiesStack();
    Activity* a = v->getParentActivity();
    return !a || st.empty() || st.back() == a;
}

static bool isUnder(View* v, View* container) {
    for (; v; v = v->hasParent() ? v->getParent() : nullptr)
        if (v == container) return true;
    return false;
}

void hideFocused(View* v) {
    if (focusInside(v) && v->hasParent()) {
        // Prefer a neighbour in the same list / grid (a card's row, a cell's column); fall back
        // to whatever is below or above so focus never jumps sideways out to the sidebar.
        Box* parent = v->getParent();
        View* scope = parent->hasParent() ? parent->getParent() : parent;
        View* pick = nullptr;
        auto tryDir = [&](FocusDirection dir, bool scoped) {
            if (pick) return;
            View* next = parent->getNextFocus(dir, v);
            View* df = next ? next->getDefaultFocus() : nullptr;
            if (df && !isUnder(df, v) && (!scoped || isUnder(df, scope))) pick = df;
        };
        for (auto d : {FocusDirection::RIGHT, FocusDirection::LEFT, FocusDirection::DOWN, FocusDirection::UP}) tryDir(d, true);
        for (auto d : {FocusDirection::DOWN, FocusDirection::UP}) tryDir(d, false);
        if (pick) Application::giveFocus(pick);
    }
    v->setVisibility(Visibility::GONE);
}

std::string clip(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;  // keep UTF-8 whole
    return s.substr(0, n) + "…";
}

}  // namespace ui
