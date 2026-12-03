#include "app/cards.hpp"

#include "app/pool.hpp"
#include "core/core.hpp"

using namespace brls;

PicView::~PicView() {
    if (tex >= 0) nvgDeleteImage(Application::getNVGContext(), tex);
}

void PicView::draw(NVGcontext* vg, float x, float y, float w, float h, Style, FrameContext*) {
    if (pending) {
        if (tex >= 0) nvgDeleteImage(vg, tex);
        tex = nvgCreateImageRGBA(vg, pending->w, pending->h, 0, pending->rgba.data());
        iw = pending->w;
        ih = pending->h;
        pending.reset();
    }
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, w, h, getCornerRadius());
    if (tex < 0 || iw <= 0 || ih <= 0) {
        nvgFillColor(vg, nvgRGB(55, 58, 66));
    } else {
        float s = std::max(w / iw, h / ih);
        float dw = iw * s, dh = ih * s;
        nvgFillPaint(vg, nvgImagePattern(vg, x + (w - dw) / 2, y + (h - dh) / 2, dw, dh, 0, tex, 1.0f));
    }
    nvgFill(vg);
}

namespace covers {

namespace {
DecodePool& pool() {
    static DecodePool* p = new DecodePool(1);
    return *p;
}
}  // namespace

void load(const std::string& source, const std::string& url, std::weak_ptr<bool> alive,
          std::function<void(std::shared_ptr<imaging::Pixels>)> done) {
    if (url.empty()) return;
    yomi::request(yomi::cmd("image", {{"source", source}, {"url", url}}), alive, [alive, done](yomi::Result&& r) {
        if (!r.ok) return;
        std::string path = r.data.value("path", "");
        if (path.empty()) return;
        pool().submit(0, nullptr, [alive, done, path] {
            auto px = std::make_shared<imaging::Pixels>();
            std::string err;
            if (!imaging::decodeThumb(path, 360, 504, *px, err)) return;
            brls::sync([alive, done, px] {
                auto a = alive.lock();
                if (a && *a) done(px);
            });
        });
    });
}

}  // namespace covers

CoverCard::CoverCard(const std::string& source, const std::string& t, const std::string& subtitle,
                     const std::string& coverUrl)
    : Box(Axis::COLUMN) {
    setFocusable(true);
    setWidth(kWidth);
    setMargins(0, 12, 22, 12);
    setPadding(6, 6, 6, 6);
    setCornerRadius(6);

    pic = new PicView();
    pic->setWidth(kWidth - 12);
    pic->setHeight(kImageHeight);
    pic->setCornerRadius(4);
    addView(pic);

    title = new Label();
    title->setFontSize(17);
    title->setMarginTop(8);
    title->setSingleLine(true);  // long names are ellipsised; wrapping would overflow the card
    addView(title);
    setTitle(t);

    if (!subtitle.empty()) {
        auto* sub = new Label();
        sub->setFontSize(14);
        sub->setSingleLine(true);
        sub->setTextColor(nvgRGB(150, 150, 150));
        sub->setText(subtitle);
        addView(sub);
    }

    PicView* p = pic;
    covers::load(source, coverUrl, alive, [p](std::shared_ptr<imaging::Pixels> px) { p->setPixels(std::move(px)); });
}

void CoverCard::setTitle(const std::string& t) { title->setText(t); }

void CoverCard::setBadge(int n) {
    if (n <= 0) {
        if (badge) badge->setVisibility(Visibility::GONE);
        return;
    }
    if (!badge) {
        badge = new Box(Axis::ROW);
        badge->setPositionType(PositionType::ABSOLUTE);
        badge->setPositionTop(12);
        badge->setPositionRight(12);
        badge->setPadding(2, 8, 2, 8);
        badge->setCornerRadius(10);
        badge->setBackgroundColor(nvgRGB(220, 50, 60));
        badgeText = new Label();
        badgeText->setFontSize(15);
        badgeText->setTextColor(nvgRGB(255, 255, 255));
        badge->addView(badgeText);
        addView(badge);
    }
    badge->setVisibility(Visibility::VISIBLE);
    badgeText->setText(std::to_string(n) + " 话未看");
}

CardGrid::CardGrid(int perRow) : Box(Axis::COLUMN), perRow(perRow) {}

void CardGrid::addCard(CoverCard* card) {
    if (!row || cards.size() % perRow == 0) {
        row = new Box(Axis::ROW);
        addView(row);
    }
    row->addView(card);
    cards.push_back(card);
}

void CardGrid::clearCards() {
    clearViews();
    row = nullptr;
    cards.clear();
}
