#pragma once

#include <borealis.hpp>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "app/activities.hpp"
#include "app/imaging.hpp"
#include "app/pool.hpp"

// The manga reader: a full-screen view that does its own nanovg drawing (DESIGN.md section 5).
//
//  - paged_rtl / paged_ltr: one page (or one half of a split wide page) at a time, with zoom / pan;
//  - webtoon: one continuous vertical strip, the next chapter appended as the end approaches.
//
// Pages are fetched through the core (`image` command, polled once per frame), decoded + cropped
// + split + downscaled + tiled (<= 2048 px) on worker threads, and uploaded to nanovg on the UI
// thread, a tile or two per frame. Nothing here blocks the UI thread on network or decode.
class ReaderView : public brls::Box {
public:
    explicit ReaderView(ReaderArgs args);
    ~ReaderView() override;
    static bool anyOpen() { return openCount > 0; }

    void draw(NVGcontext* vg, float x, float y, float w, float h, brls::Style style, brls::FrameContext* ctx) override;

    // Saves progress right away and detaches (called when the reader closes).
    void finish();

private:
    enum class Mode { PagedRtl, PagedLtr, Webtoon };
    bool paged() const { return mode != Mode::Webtoon; }

    struct PartTex {
        int w = 0, h = 0;
        std::vector<int> tex, ty, th;  // one entry per tile
    };
    struct PageState {
        std::string url;
        enum St { Idle, Fetch, Decode, Upload, Ready, Error } st = Idle;
        std::string error;
        uint64_t reqId = 0;
        DecodePool::Cancel cancel;
        int gen = 0;
        int nparts = 1;          // known after a decode; kept when the textures are freed
        float ratio[2] = {0, 0};  // part height / width, 0 = unknown
        std::vector<PartTex> parts;
    };
    struct ChapterState {
        std::string url, name;
        enum St { NotLoaded, Loading, Loaded, Failed } st = NotLoaded;
        std::string error;
        uint64_t reqId = 0;
        std::vector<PageState> pages;
        bool readMarked = false;
    };
    struct Unit {  // paged mode: one screenful
        int ch, page, sub;  // page -1 = chapter placeholder (loading / failed)
        bool operator==(const Unit& o) const { return ch == o.ch && page == o.page && sub == o.sub; }
    };
    struct Upload {
        int ch, page, gen;
        std::shared_ptr<std::vector<imaging::Part>> parts;
        std::vector<PartTex> done;
        size_t part = 0, tile = 0;
    };
    struct Item {  // webtoon mode: one block of the strip
        int ch, page;  // page -1 placeholder, -2 chapter divider
        float y, h;
    };

    // ---- chapters and pages ----
    void loadChapter(int ci);
    void onChapterLoaded(int ci);
    void reloadChapter(int ci);
    PageState* pageAt(int ci, int p);
    void fetchPage(int ci, int p, int priority);
    void freePage(int ci, int p);
    void freeAllPages(bool resetGeometry);
    void retryHere();
    void processUploads(NVGcontext* vg);
    void finishUpload(Upload& u);
    int uploadTile(NVGcontext* vg, const imaging::Part& part, size_t tile);
    void manageWindow(const std::vector<std::pair<std::pair<int, int>, int>>& wanted, bool webtoon);

    // ---- paged ----
    void rebuildUnits();
    int indexOfPos() const;
    void turn(int dir);
    void setCur(int n);
    void onPosChanged(bool chapterChanged);
    void zoomStep(int dir);
    void zoomCycle();
    void zoomReset();
    void zoomTo(int idx);
    void panBy(float dx, float dy);
    int partIndex(const PageState& ps, int sub) const;
    bool currentPart(const PageState*& ps, int& part) const;
    void clampPan(float imgW, float imgH);
    void drawPaged(NVGcontext* vg);
    void drawTiles(NVGcontext* vg, const PartTex& pt, float dx, float dy, float scale);

    // ---- webtoon ----
    void layoutWebtoon();
    float pageHeight(int ci, int p, float drawW) const;
    void updateWebtoon(float dt);
    void drawWebtoon(NVGcontext* vg);
    int itemAt(float y) const;

    // ---- common ----
    void update(NVGcontext* vg, float dt);
    void setMode(Mode m);
    void setRotation(int deg);
    void applyViewport();
    void clearUploads();
    void stepPage(int dir);  // +1 = next in reading order, -1 = previous (every mode)
    void navDir(int lx, int ly);  // a logical (screen as seen) direction press
    void padDir(int px, int py);  // a physical d-pad press, rotated into logical space
    void rotVec(float px, float py, float& lx, float& ly) const;    // physical -> logical vector
    void unrotVec(float lx, float ly, float& px, float& py) const;  // logical -> physical vector
    void toLogical(float sx, float sy, float& u, float& v) const;   // window point -> logical point
    bool logicalDown(const brls::ControllerState& cs, int lx, int ly) const;
    void gotoPage(int ci, int page);
    void jumpChapter(int dir);
    void resetTo(int ci, int page);
    void toggleOverlay();
    void saveProgress();
    void markRead(int ci);
    void notifyChapterBanner(int ci, bool forward);
    void tapAt(float x, float y);
    void onPan(const brls::PanGestureStatus& st);
    void drawOverlay(NVGcontext* vg);
    void drawBanner(NVGcontext* vg);
    void drawCounter(NVGcontext* vg);
    void drawPlaceholder(NVGcontext* vg, float x, float y, float w, float h, const std::string& msg, bool error, bool retryHint);
    void drawText(NVGcontext* vg, const std::string& s, float x, float y, float size, NVGcolor c, int align);
    void close();
    int pageCount(int ci) const;
    std::string chapterName(int ci) const;

    ReaderArgs args;
    std::vector<ChapterState> chapters;
    Mode mode = Mode::PagedRtl;
    bool splitWide = true, cropBorders = true;
    int lo = 0, hi = 0;  // loaded chapter range
    struct Pos {
        int ch = 0, page = 0, sub = 0;
    } pos;  // canonical position (both modes)
    bool wantLast = false;  // arrived backwards into a chapter: open it on its last page

    // paged
    std::vector<Unit> units;
    bool unitsDirty = true;
    int cur = 0;
    int zoomIdx = 0, zoomN = 3;  // zoomN: distinct zoom levels of the current page
    float zoom = 0, zoomTarget = 0;  // screen px per image px (0 = fit)
    float panX = 0, panY = 0;
    // webtoon
    std::vector<Item> items;
    float totalH = 0, scrollY = 0, vel = 0, jumpLeft = 0;
    struct {
        int ch = 0, page = 0;
        float off = 0;
    } anchor;
    float webZoom = 1.0f, webPanX = 0;
    float holdMs = 0;
    bool needPrepend = false;

    // overlay / banner
    bool overlay = false;
    int overlayRow = 0, overlayChoice = 0;  // rows: 0 slider, 1 mode, 2 chapter, 3 rotation
    std::string bannerText;
    int64_t bannerUntil = 0;
    int lastBannerCh = -1;
    float sliderX = 0, sliderY = 0, sliderW = 0;
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool hit(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
    } modeRect[3], rotRect[3], prevRect, nextRect, panelRect, sliderRect;

    // touch / stick
    int64_t lastTapAt = 0;
    float lastTapX = 0, lastTapY = 0;
    int64_t pendingTapAt = 0;
    float pendingTapX = 0, pendingTapY = 0;
    bool sliderDrag = false;
    float stickEdge = 0;

    // progress
    int64_t dirtyAt = 0;
    bool dirty = false;
    int lastSavedCh = -1, lastSavedPage = -1;

    // plumbing
    std::vector<Upload> uploads;
    // Something moves on its own (fling, jump, zoom easing, spinner, banner fade): the reader
    // asks for the next frame, since the idle main loop draws only on change.
    bool wantFrame = false;
    static inline int openCount = 0;
    DecodePool* pool = nullptr;
    yomi::Alive alive;
    // Logical viewport (what layout works in): the view rotated by `rot`, origin (0, 0). The window
    // rectangle itself is scrX/scrY/scrW/scrH.
    int rot = 0;  // 0 | 90 | 270: 90 = Switch turned clockwise (right Joy-Con at the bottom)
    float scrX = 0, scrY = 0, scrW = 1280, scrH = 720;
    float vx = 0, vy = 0, vw = 1280, vh = 720;
    int64_t lastFrame = 0;
    bool closed = false;
    NVGcontext* vgc = nullptr;
};
