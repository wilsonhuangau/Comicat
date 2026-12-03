#pragma once

#include <borealis.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/imaging.hpp"

// A view that draws one RGBA picture (cover) scaled to fill. Pixels are handed over from a worker
// thread and uploaded to a nanovg texture on the first draw.
class PicView : public brls::View {
public:
    ~PicView() override;
    void setPixels(std::shared_ptr<imaging::Pixels> px) { pending = std::move(px); }
    void draw(NVGcontext* vg, float x, float y, float w, float h, brls::Style style, brls::FrameContext* ctx) override;

private:
    std::shared_ptr<imaging::Pixels> pending;
    int tex = -1, iw = 0, ih = 0;
};

namespace covers {
// Fetches the cover through the core's image cache, decodes it on a worker and delivers the pixels
// on the UI thread (only while `alive` holds).
void load(const std::string& source, const std::string& url, std::weak_ptr<bool> alive,
          std::function<void(std::shared_ptr<imaging::Pixels>)> done);
}  // namespace covers

// Focusable poster card: cover + title (+ subtitle) + optional badge. A / X / Y set by the caller.
class CoverCard : public brls::Box {
public:
    CoverCard(const std::string& source, const std::string& title, const std::string& subtitle,
              const std::string& coverUrl);
    ~CoverCard() override { *alive = false; }
    void setTitle(const std::string& t);
    void setBadge(int n);  // "n 话未看" corner badge (favourite with new chapters); 0 hides it
    // Runs when the card gains focus (the grid uses it to load the next page).
    std::function<void()> onFocused;
    void onFocusGained() override {
        Box::onFocusGained();
        if (onFocused) onFocused();
    }

    static constexpr float kWidth = 176;
    static constexpr float kImageHeight = 246;

private:
    PicView* pic = nullptr;
    brls::Label* title = nullptr;
    brls::Box* badge = nullptr;
    brls::Label* badgeText = nullptr;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

// Lays cards out in rows (borealis Box has no wrapping).
class CardGrid : public brls::Box {
public:
    explicit CardGrid(int perRow = 4);
    void addCard(CoverCard* card);
    void clearCards();
    size_t count() const { return cards.size(); }
    CoverCard* cardAt(size_t i) const { return cards[i]; }
    const std::vector<CoverCard*>& all() const { return cards; }
    int columns() const { return perRow; }

private:
    int perRow;
    std::vector<CoverCard*> cards;
    brls::Box* row = nullptr;
};
