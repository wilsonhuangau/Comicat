#include "app/reader_view.hpp"
#include "core/threads.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>

using namespace brls;

namespace {

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int gGen = 0;  // page generation counter: callbacks of a freed / reset page never match a new one

constexpr float kDivider = 120.0f;  // webtoon gap between chapters
constexpr int kAhead = 3;           // paged: pages kept decoded on each side of the current one
constexpr int kMaxInFlight = 4;     // image requests outstanding at once

DecodePool& decodePool() {
    static DecodePool* p = new DecodePool(yomi::lowResourceMode() ? 1 : 2);
    return *p;
}

const char* modeName(int m) {
    static const char* names[] = {"paged_rtl", "paged_ltr", "webtoon"};
    return names[m];
}

float clampf(float v, float a, float b) { return std::max(a, std::min(b, v)); }

}  // namespace

ReaderView::ReaderView(ReaderArgs a) : Box(Axis::COLUMN), args(std::move(a)) {
    openCount++;
    setFocusable(true);
    setHideHighlight(true);
    setHideClickAnimation(true);
    setGrow(1.0f);
    pool = &decodePool();

    auto s = yomi::settings();
    std::string m = s.value("reader_mode", "paged_rtl");
    mode = m == "webtoon" ? Mode::Webtoon : m == "paged_ltr" ? Mode::PagedLtr : Mode::PagedRtl;
    splitWide = s.value("split_wide", true);
    cropBorders = s.value("crop_borders", true);
    int r = s.value("reader_rotation", 0);
    rot = r == 90 || r == 270 ? r : 0;
    if (rot) std::swap(vw, vh);  // logical 720x1280 until the first draw reports the real size

    for (auto& c : args.chapters) {
        ChapterState cs;
        cs.url = c.url;
        cs.name = c.name;
        chapters.push_back(std::move(cs));
    }
    if (chapters.empty()) chapters.push_back({});
    args.chapter = std::max(0, std::min(args.chapter, (int)chapters.size() - 1));
    lo = hi = args.chapter;
    pos = {args.chapter, std::max(0, args.page), 0};
    anchor.ch = pos.ch;
    anchor.page = pos.page;
    loadChapter(args.chapter);

    // ---- gamepad ----
    registerAction("返回", BUTTON_B, [this](View*) {
        if (overlay) overlay = false;
        else close();
        return true;
    }, false, false, SOUND_BACK);
    registerAction("菜单", BUTTON_LSB, [this](View*) {
        toggleOverlay();
        return true;
    }, true);
    registerAction("确定", BUTTON_A, [this](View*) {
        if (overlay) {
            if (overlayRow == 2) {
                jumpChapter(overlayChoice == 0 ? -1 : 1);
                overlay = false;
            } else if (overlayRow == 0) overlay = false;
            else if (overlayRow == 3) setRotation(rot == 0 ? 90 : rot == 90 ? 270 : 0);
        } else retryHere();
        return true;
    }, true);
    // The d-pad is physical: it is rotated into the logical (as seen) directions.
    registerAction("左", BUTTON_LEFT, [this](View*) {
        padDir(-1, 0);
        return true;
    }, true, true);
    registerAction("右", BUTTON_RIGHT, [this](View*) {
        padDir(1, 0);
        return true;
    }, true, true);
    registerAction("上", BUTTON_UP, [this](View*) {
        padDir(0, -1);
        return true;
    }, true, true);
    registerAction("下", BUTTON_DOWN, [this](View*) {
        padDir(0, 1);
        return true;
    }, true, true);
    // The navigation buttons (d-pad and both sticks) are taken over so focus never leaves the reader.
    for (ControllerButton b : {BUTTON_NAV_UP, BUTTON_NAV_DOWN, BUTTON_NAV_LEFT, BUTTON_NAV_RIGHT})
        registerAction("", b, [](View*) { return true; }, true);
    // L1 and R1 = next page, L2 and R2 = previous page (reading order, every mode; webtoon = one
    // screen, and the next chapter follows). With the + overlay open they jump 10 pages.
    for (ControllerButton b : {BUTTON_LB, BUTTON_RB}) {
        registerAction("下一页", b, [this](View*) {
            if (overlay) gotoPage(pos.ch, pos.page + 10);
            else stepPage(1);
            return true;
        }, true, true);
    }
    for (ControllerButton b : {BUTTON_LT, BUTTON_RT}) {
        registerAction("上一页", b, [this](View*) {
            if (overlay) gotoPage(pos.ch, pos.page - 10);
            else stepPage(-1);
            return true;
        }, true, true);
    }
    registerAction("缩放", BUTTON_Y, [this](View*) {
        if (!overlay) zoomCycle();
        return true;
    }, true);
    registerAction("重置缩放", BUTTON_RSB, [this](View*) {
        if (!overlay) zoomReset();
        return true;
    }, true);
#if !defined(__SWITCH__) && !defined(__PSV__)
    registerAction(BrlsKeyCombination(BRLS_KBD_KEY_SPACE), [this](View*) {
        stepPage(1);
        return true;
    }, true);
    registerAction(BrlsKeyCombination(BRLS_KBD_KEY_M), [this](View*) {  // desktop stand-in for L3
        toggleOverlay();
        return true;
    }, true);
#endif

    // ---- touch / mouse ----
    addGestureRecognizer(new TapGestureRecognizer([this](TapGestureStatus st, Sound*) {
        if (st.state == GestureState::END) tapAt(st.position.x, st.position.y);
    }));
    addGestureRecognizer(new ScrollGestureRecognizer([this](PanGestureStatus st, Sound*) { onPan(st); }, PanAxis::ANY));
}

ReaderView::~ReaderView() {
    openCount--;
    finish();
    NVGcontext* vg = Application::getNVGContext();
    for (auto& c : chapters) {
        if (c.reqId) yomi::cancel(c.reqId);
        for (auto& p : c.pages) {
            if (p.reqId) yomi::cancel(p.reqId);
            if (p.cancel) p.cancel->store(true);
            for (auto& part : p.parts)
                for (int t : part.tex) nvgDeleteImage(vg, t);
        }
    }
    for (auto& u : uploads)
        for (auto& part : u.done)
            for (int t : part.tex) nvgDeleteImage(vg, t);
}

void ReaderView::finish() {
    if (closed) return;
    closed = true;
    saveProgress();
}

void ReaderView::close() {
    finish();
    Application::popActivity(TransitionAnimation::FADE);
}

int ReaderView::pageCount(int ci) const {
    return ci >= 0 && ci < (int)chapters.size() ? (int)chapters[ci].pages.size() : 0;
}

std::string ReaderView::chapterName(int ci) const {
    return ci >= 0 && ci < (int)chapters.size() ? chapters[ci].name : "";
}

// ---- chapters and pages ----------------------------------------------------------------------

void ReaderView::loadChapter(int ci) {
    if (ci < 0 || ci >= (int)chapters.size()) return;
    auto& c = chapters[ci];
    if (c.st == ChapterState::Loading || c.st == ChapterState::Loaded) return;
    c.st = ChapterState::Loading;
    c.error.clear();
    unitsDirty = true;
    c.reqId = yomi::request(yomi::cmd("pages", {{"source", args.manga.source}, {"chapter_url", c.url}}), alive.weak(),
                            [this, ci](yomi::Result&& r) {
                                auto& c = chapters[ci];
                                c.reqId = 0;
                                unitsDirty = true;
                                if (!r.ok) {
                                    c.st = ChapterState::Failed;
                                    c.error = r.error;
                                    return;
                                }
                                std::vector<std::pair<int, std::string>> list;
                                for (auto& p : r.data["pages"]) list.push_back({p.value("index", (int)list.size()), p.value("url", "")});
                                std::stable_sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.first < b.first; });
                                if (list.empty()) {
                                    c.st = ChapterState::Failed;
                                    c.error = "这一话没有图片";
                                    return;
                                }
                                c.pages.assign(list.size(), PageState());
                                for (size_t i = 0; i < list.size(); i++) c.pages[i].url = list[i].second;
                                c.st = ChapterState::Loaded;
                                onChapterLoaded(ci);
                            });
}

void ReaderView::onChapterLoaded(int ci) {
    int n = (int)chapters[ci].pages.size();
    if (pos.ch == ci) {
        if (pos.page < 0 && wantLast) pos.page = n - 1;
        else if (pos.page < 0) pos.page = 0;
        pos.page = std::min(pos.page, n - 1);
        pos.sub = 0;
        wantLast = false;
    }
    if (anchor.ch == ci) {
        anchor.page = anchor.page < 0 ? std::max(0, pos.page) : std::min(anchor.page, n - 1);
        if (anchor.page == pos.page) anchor.off = 0;
    }
    unitsDirty = true;
}

void ReaderView::reloadChapter(int ci) {
    auto& c = chapters[ci];
    if (c.st == ChapterState::Loading) return;
    c.st = ChapterState::NotLoaded;
    loadChapter(ci);
}

ReaderView::PageState* ReaderView::pageAt(int ci, int p) {
    if (ci < 0 || ci >= (int)chapters.size()) return nullptr;
    auto& c = chapters[ci];
    if (p < 0 || p >= (int)c.pages.size()) return nullptr;
    return &c.pages[p];
}

void ReaderView::fetchPage(int ci, int p, int priority) {
    PageState* ps = pageAt(ci, p);
    if (!ps || ps->st != PageState::Idle) return;
    ps->st = PageState::Fetch;
    ps->error.clear();
    int gen = ps->gen = ++gGen;
    ps->reqId = yomi::request(
        yomi::cmd("image", {{"source", args.manga.source}, {"url", ps->url}}), alive.weak(),
        [this, ci, p, gen, priority](yomi::Result&& r) {
            PageState* ps = pageAt(ci, p);
            if (!ps || ps->gen != gen) return;
            ps->reqId = 0;
            std::string path = r.ok ? r.data.value("path", "") : "";
            if (!r.ok || path.empty()) {
                ps->st = PageState::Error;
                ps->error = r.ok ? "核心没有返回图片路径" : r.error;
                return;
            }
            ps->st = PageState::Decode;
            ps->cancel = DecodePool::newCancel();
            imaging::PrepareOptions opt;
            opt.webtoon = !paged();
            opt.split = splitWide && paged();
            opt.crop = cropBorders;
            opt.maxW = (int)std::lround(rot ? vw * 2.0f : vw);  // rotated: logical width x 2
            opt.boxW = (int)std::lround(vw * 2.0f);
            opt.boxH = (int)std::lround(vh * 2.0f);
            auto cancel = ps->cancel;
            std::weak_ptr<bool> w = alive.weak();
            pool->submit(priority, cancel, [this, w, cancel, opt, path, ci, p, gen] {
                auto parts = std::make_shared<std::vector<imaging::Part>>();
                std::string err;
                bool ok = imaging::prepare(path, opt, *parts, err);
                if (cancel->load()) return;
                brls::sync([this, w, ci, p, gen, ok, parts, err] {
                    auto a = w.lock();
                    if (!a || !*a) return;
                    PageState* ps = pageAt(ci, p);
                    if (!ps || ps->gen != gen || ps->st != PageState::Decode) return;
                    if (!ok) {
                        ps->st = PageState::Error;
                        ps->error = err;
                        return;
                    }
                    int n = std::min<int>(2, (int)parts->size());
                    if (n != ps->nparts) unitsDirty = true;
                    ps->nparts = n;
                    for (int i = 0; i < n; i++) ps->ratio[i] = (*parts)[i].w > 0 ? (float)(*parts)[i].h / (*parts)[i].w : 0;
                    ps->st = PageState::Upload;
                    uploads.push_back({ci, p, gen, parts, {}, 0, 0});
                });
            });
        });
}

void ReaderView::freePage(int ci, int p) {
    PageState* ps = pageAt(ci, p);
    if (!ps || ps->st == PageState::Idle) return;
    if (ps->reqId) yomi::cancel(ps->reqId);
    ps->reqId = 0;
    if (ps->cancel) ps->cancel->store(true);
    ps->cancel.reset();
    NVGcontext* vg = Application::getNVGContext();
    for (auto& part : ps->parts)
        for (int t : part.tex) nvgDeleteImage(vg, t);
    ps->parts.clear();
    ps->st = PageState::Idle;
    ps->gen = 0;
    ps->error.clear();
}

void ReaderView::freeAllPages(bool resetGeometry) {
    for (int ci = 0; ci < (int)chapters.size(); ci++)
        for (int p = 0; p < (int)chapters[ci].pages.size(); p++) {
            freePage(ci, p);
            if (resetGeometry) {
                auto& ps = chapters[ci].pages[p];
                ps.nparts = 1;
                ps.ratio[0] = ps.ratio[1] = 0;
            }
        }
}

void ReaderView::retryHere() {
    if (paged()) {
        if (units.empty()) return;
        Unit u = units[cur];
        if (u.page < 0) {
            if (chapters[u.ch].st == ChapterState::Failed) reloadChapter(u.ch);
        } else if (PageState* ps = pageAt(u.ch, u.page)) {
            if (ps->st == PageState::Error) freePage(u.ch, u.page);
        }
    } else {
        int i = itemAt(scrollY + vh / 2);
        if (i < 0) return;
        Item it = items[i];
        if (it.page == -1) {
            if (chapters[it.ch].st == ChapterState::Failed) reloadChapter(it.ch);
        } else if (it.page >= 0) {
            if (PageState* ps = pageAt(it.ch, it.page))
                if (ps->st == PageState::Error) freePage(it.ch, it.page);
        }
    }
}

int ReaderView::uploadTile(NVGcontext* vg, const imaging::Part& part, size_t tile) {
    const auto& t = part.tiles[tile];
    return nvgCreateImageRGBA(vg, part.w, t.h, NVG_IMAGE_GENERATE_MIPMAPS, t.rgba.data());
}

void ReaderView::processUploads(NVGcontext* vg) {
    int budget = 2;
    while (!uploads.empty() && budget > 0) {
        Upload& u = uploads.front();
        PageState* ps = pageAt(u.ch, u.page);
        if (!ps || ps->gen != u.gen || ps->st != PageState::Upload) {  // freed meanwhile
            for (auto& part : u.done)
                for (int t : part.tex) nvgDeleteImage(vg, t);
            uploads.erase(uploads.begin());
            continue;
        }
        auto& parts = *u.parts;
        auto& pt = parts[u.part];
        if (u.done.size() <= u.part) {
            PartTex t;
            t.w = pt.w;
            t.h = pt.h;
            u.done.push_back(t);
        }
        int tex = uploadTile(vg, pt, u.tile);
        budget--;
        if (tex < 0) {
            for (auto& part : u.done)
                for (int t : part.tex) nvgDeleteImage(vg, t);
            ps->st = PageState::Error;
            ps->error = "无法创建纹理（内存不足？）";
            uploads.erase(uploads.begin());
            continue;
        }
        auto& dt = u.done[u.part];
        dt.tex.push_back(tex);
        dt.ty.push_back(pt.tiles[u.tile].y0);
        dt.th.push_back(pt.tiles[u.tile].h);
        std::vector<uint8_t>().swap(pt.tiles[u.tile].rgba);  // pixels are on the GPU now
        if (++u.tile >= pt.tiles.size()) {
            u.part++;
            u.tile = 0;
        }
        if (u.part >= parts.size()) {
            ps->parts = std::move(u.done);
            ps->st = PageState::Ready;
            uploads.erase(uploads.begin());
        }
    }
}

void ReaderView::manageWindow(const std::vector<std::pair<std::pair<int, int>, int>>& wanted, bool webtoon) {
    // `wanted`: ((chapter, page), priority); pages within the keep radius stay, the rest are freed.
    // Paged: keep = wanted plus one more page each side. Webtoon: the caller passes the wider keep
    // range through the same list with negative priorities (keep only).
    std::set<std::pair<int, int>> keep;
    for (auto& w : wanted) keep.insert(w.first);
    for (int ci = 0; ci < (int)chapters.size(); ci++)
        for (int p = 0; p < (int)chapters[ci].pages.size(); p++)
            if (!keep.count({ci, p})) freePage(ci, p);
    (void)webtoon;
    int inflight = 0;
    for (auto& c : chapters)
        for (auto& p : c.pages)
            if (p.st == PageState::Fetch) inflight++;
    std::vector<std::pair<std::pair<int, int>, int>> order;
    for (auto& w : wanted)
        if (w.second >= 0) order.push_back(w);
    std::stable_sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.second < b.second; });
    for (auto& w : order) {
        if (inflight >= kMaxInFlight) break;
        PageState* ps = pageAt(w.first.first, w.first.second);
        if (ps && ps->st == PageState::Idle) {
            fetchPage(w.first.first, w.first.second, w.second);
            inflight++;
        }
    }
}

// ---- paged mode ----------------------------------------------------------------------------------

void ReaderView::rebuildUnits() {
    units.clear();
    for (int ci = lo; ci <= hi; ci++) {
        auto& c = chapters[ci];
        if (c.st != ChapterState::Loaded) {
            units.push_back({ci, -1, 0});
            continue;
        }
        for (int p = 0; p < (int)c.pages.size(); p++) {
            int n = paged() ? std::max(1, c.pages[p].nparts) : 1;
            for (int s = 0; s < n; s++) units.push_back({ci, p, s});
        }
    }
    unitsDirty = false;
}

int ReaderView::indexOfPos() const {
    for (size_t i = 0; i < units.size(); i++)
        if (units[i].ch == pos.ch && units[i].page == pos.page && units[i].sub == pos.sub) return (int)i;
    for (size_t i = 0; i < units.size(); i++)
        if (units[i].ch == pos.ch && units[i].page == pos.page) return (int)i;
    for (size_t i = 0; i < units.size(); i++)
        if (units[i].ch == pos.ch && units[i].page == -1) return (int)i;
    for (size_t i = 0; i < units.size(); i++)
        if (units[i].ch == pos.ch) return (int)i;
    return 0;
}

void ReaderView::setCur(int n) {
    n = std::max(0, std::min(n, (int)units.size() - 1));
    cur = n;
    Unit u = units[n];
    bool chChanged = u.ch != pos.ch;
    bool forward = u.ch > pos.ch;
    pos = {u.ch, u.page, u.sub};
    onPosChanged(chChanged);
    if (chChanged) notifyChapterBanner(u.ch, forward);
}

void ReaderView::onPosChanged(bool) {
    zoomIdx = 0;
    zoom = 0;
    panX = panY = 0;
    dirty = pos.page >= 0;
    dirtyAt = nowMs();
}

void ReaderView::notifyChapterBanner(int ci, bool forward) {
    bannerText = std::string(forward ? "下一话：" : "上一话：") + chapterName(ci);
    bannerUntil = nowMs() + 2600;
}

void ReaderView::turn(int dir) {
    if (!paged() || units.empty()) return;
    if (unitsDirty) {
        rebuildUnits();
        cur = indexOfPos();
    }
    Unit before = units[cur];
    int n = cur + dir;
    auto find = [this](const Unit& u) {
        for (size_t i = 0; i < units.size(); i++)
            if (units[i] == u) return (int)i;
        return 0;
    };
    if (n >= (int)units.size()) {
        if (hi + 1 >= (int)chapters.size()) {
            Application::notify("已经是最后一话的最后一页");
            return;
        }
        if (chapters[hi].st == ChapterState::Loading) return;
        hi++;
        loadChapter(hi);
        rebuildUnits();
        cur = find(before);
        n = -1;
        for (size_t i = 0; i < units.size(); i++)
            if (units[i].ch == hi) {
                n = (int)i;
                break;
            }
        if (n < 0) return;
    } else if (n < 0) {
        if (lo == 0) {
            Application::notify("已经是第一页");
            return;
        }
        if (chapters[lo].st == ChapterState::Loading) return;
        lo--;
        wantLast = true;
        loadChapter(lo);
        rebuildUnits();
        cur = find(before);
        n = -1;
        for (size_t i = 0; i < units.size(); i++)
            if (units[i].ch == lo) n = (int)i;
        if (n < 0) return;
    }
    setCur(n);
}

int ReaderView::partIndex(const PageState& ps, int sub) const {
    int n = (int)ps.parts.size();
    if (n < 2) return 0;
    return mode == Mode::PagedRtl ? std::min(n - 1, std::max(0, n - 1 - sub)) : std::min(n - 1, sub);
}

bool ReaderView::currentPart(const PageState*& ps, int& part) const {
    if (units.empty() || cur >= (int)units.size()) return false;
    const Unit& u = units[cur];
    if (u.page < 0) return false;
    const auto& c = chapters[u.ch];
    if (u.page >= (int)c.pages.size()) return false;
    ps = &c.pages[u.page];
    if (ps->st != PageState::Ready || ps->parts.empty()) return false;
    part = partIndex(*ps, u.sub);
    return true;
}

void ReaderView::clampPan(float imgW, float imgH) {
    float ox = std::max(0.0f, (imgW - vw) / 2), oy = std::max(0.0f, (imgH - vh) / 2);
    panX = clampf(panX, -ox, ox);
    panY = clampf(panY, -oy, oy);
}

void ReaderView::panBy(float dx, float dy) {
    if (!paged()) return;
    panX += dx;
    panY += dy;
}

void ReaderView::zoomStep(int dir) {
    if (paged()) {
        int old = zoomIdx;
        zoomIdx = std::max(0, std::min(2, zoomIdx + dir));
        if (old == 0 && zoomIdx > 0) panX = panY = 1e6f;  // start at the top / reading-order corner, clamped in draw
        if (zoomIdx == 0) panX = panY = 0;
    } else {
        static const float levels[] = {1.0f, 1.5f, 2.0f};
        int i = 0;
        for (int k = 0; k < 3; k++)
            if (std::fabs(levels[k] - webZoom) < 0.01f) i = k;
        i = std::max(0, std::min(2, i + dir));
        webZoom = levels[i];
        if (i == 0) webPanX = 0;
    }
}

void ReaderView::zoomTo(int idx) {
    int old = zoomIdx;
    zoomIdx = std::max(0, std::min(2, idx));
    if (old == 0 && zoomIdx > 0) panX = panY = 1e6f;  // start at the top / reading-order corner, clamped in draw
    if (zoomIdx == 0) panX = panY = 0;
}

// Y: fit -> fit width -> 2x -> fit (the same levels as the double tap).
void ReaderView::zoomCycle() {
    if (paged()) {
        int n = std::max(1, std::min(3, zoomN));
        zoomTo(zoomIdx + 1 >= n ? 0 : zoomIdx + 1);
    } else {
        static const float levels[] = {1.0f, 1.5f, 2.0f};
        int i = 0;
        for (int k = 0; k < 3; k++)
            if (std::fabs(levels[k] - webZoom) < 0.01f) i = k;
        webZoom = levels[(i + 1) % 3];
        if ((i + 1) % 3 == 0) webPanX = 0;
    }
}

// Right stick click.
void ReaderView::zoomReset() {
    if (paged()) zoomTo(0);
    else {
        webZoom = 1.0f;
        webPanX = 0;
    }
}

void ReaderView::drawTiles(NVGcontext* vg, const PartTex& pt, float dx, float dy, float s) {
    for (size_t i = 0; i < pt.tex.size(); i++) {
        float ty = dy + pt.ty[i] * s, th = pt.th[i] * s, tw = pt.w * s;
        if (ty + th < vy || ty > vy + vh) continue;
        float extra = i + 1 < pt.tex.size() ? 1.0f : 0.0f;  // overlap the next tile: no hairline seams
        nvgBeginPath(vg);
        nvgRect(vg, dx, ty, tw, th + extra);
        nvgFillPaint(vg, nvgImagePattern(vg, dx, ty, tw, th, 0, pt.tex[i], 1.0f));
        nvgFill(vg);
    }
}

void ReaderView::drawPaged(NVGcontext* vg) {
    if (units.empty()) {
        drawPlaceholder(vg, vx, vy, vw, vh, "正在加载…", false, false);
        return;
    }
    const Unit& u = units[cur];
    if (u.page < 0) {
        auto& c = chapters[u.ch];
        if (c.st == ChapterState::Failed) drawPlaceholder(vg, vx, vy, vw, vh, "章节加载失败：" + c.error, true, true);
        else drawPlaceholder(vg, vx, vy, vw, vh, "正在加载 " + c.name + " …", false, false);
        return;
    }
    const PageState* ps = nullptr;
    int part = 0;
    if (!currentPart(ps, part)) {
        PageState* p = pageAt(u.ch, u.page);
        if (p && p->st == PageState::Error) drawPlaceholder(vg, vx, vy, vw, vh, "第 " + std::to_string(u.page + 1) + " 页加载失败：" + p->error, true, true);
        else drawPlaceholder(vg, vx, vy, vw, vh, "正在加载第 " + std::to_string(u.page + 1) + " 页…", false, false);
        return;
    }
    const PartTex& pt = ps->parts[part];
    float contain = std::min(vw / pt.w, vh / pt.h), fitW = vw / pt.w;
    float levels[3];
    int n = 0;
    levels[n++] = contain;
    if (fitW > contain * 1.03f) levels[n++] = fitW;
    levels[n++] = std::max(levels[n - 1], contain) * 2.0f;
    zoomN = n;
    int idx = std::min(zoomIdx, n - 1);
    float target = levels[idx];
    if (zoom <= 0) zoom = target;
    float dt = 1.0f / 60;
    zoom += (target - zoom) * std::min(1.0f, dt * 14);
    if (std::fabs(zoom - target) < 0.002f) zoom = target;
    if (zoom != target) wantFrame = true;
    float imgW = pt.w * zoom, imgH = pt.h * zoom;
    if (std::fabs(panX) > 1e5f || std::fabs(panY) > 1e5f) {
        float tw = pt.w * target, th = pt.h * target;
        float rtl = mode == Mode::PagedRtl ? 1.0f : -1.0f;
        panX = rtl * std::max(0.0f, (tw - vw) / 2);
        panY = std::max(0.0f, (th - vh) / 2);
    }
    clampPan(imgW, imgH);
    float dx = vx + (vw - imgW) / 2 + panX, dy = vy + (vh - imgH) / 2 + panY;
    drawTiles(vg, pt, dx, dy, zoom);
}

// ---- webtoon mode --------------------------------------------------------------------------------

float ReaderView::pageHeight(int ci, int p, float drawW) const {
    const PageState& ps = chapters[ci].pages[p];
    if (ps.ratio[0] > 0) return drawW * ps.ratio[0];
    // Unknown: the average of the pages measured so far in this chapter, else a typical strip.
    float sum = 0;
    int n = 0;
    for (auto& q : chapters[ci].pages)
        if (q.ratio[0] > 0) {
            sum += q.ratio[0];
            n++;
        }
    return drawW * (n ? sum / n : 1.45f);
}

void ReaderView::layoutWebtoon() {
    items.clear();
    float drawW = vw * webZoom, y = 0;
    for (int ci = lo; ci <= hi; ci++) {
        auto& c = chapters[ci];
        if (ci > lo) {
            items.push_back({ci, -2, y, kDivider});
            y += kDivider;
        }
        if (c.st != ChapterState::Loaded) {
            items.push_back({ci, -1, y, vh * 0.8f});
            y += vh * 0.8f;
            continue;
        }
        for (int p = 0; p < (int)c.pages.size(); p++) {
            float h = pageHeight(ci, p, drawW);
            items.push_back({ci, p, y, h});
            y += h;
        }
    }
    totalH = y;
}

int ReaderView::itemAt(float y) const {
    int best = -1;
    for (size_t i = 0; i < items.size(); i++) {
        if (items[i].y <= y) best = (int)i;
        else break;
    }
    return best;
}

void ReaderView::updateWebtoon(float dt) {
    layoutWebtoon();
    // Scroll position from the anchor (so late height changes above never move the view).
    float base = 0;
    bool found = false;
    for (auto& it : items)
        if (it.ch == anchor.ch && it.page == anchor.page) {
            base = it.y;
            found = true;
            break;
        }
    if (!found)
        for (auto& it : items)
            if (it.ch == anchor.ch && it.page == -1) {
                base = it.y;
                found = true;
                break;
            }
    scrollY = base + anchor.off;

    float dy = 0;
    if (!overlay) {
        const ControllerState& cs = Application::getControllerState();
        float speed = 0;
        float lsx, ay;
        rotVec(cs.axes[LEFT_X], cs.axes[LEFT_Y], lsx, ay);
        if (std::fabs(ay) > 0.2f) speed += ay * std::fabs(ay) * 1600.0f;
        bool up = logicalDown(cs, 0, -1), down = logicalDown(cs, 0, 1);
        if (up || down) {
            holdMs += dt * 1000;
            float v = 650.0f + std::min(1.0f, holdMs / 900.0f) * 1500.0f;  // hold = faster
            speed += (down ? v : 0) - (up ? v : 0);
        } else holdMs = 0;
        dy += speed * dt;
        float rx, ry;
        rotVec(cs.axes[RIGHT_X], cs.axes[RIGHT_Y], rx, ry);
        if (std::fabs(rx) > 0.2f) webPanX -= rx * 900.0f * dt;
        if (std::fabs(ry) > 0.2f) dy += ry * std::fabs(ry) * 1600.0f * dt;
    }
    if (jumpLeft != 0) {
        float step = jumpLeft * std::min(1.0f, dt * 12);
        if (std::fabs(jumpLeft) < 1) step = jumpLeft;
        dy += step;
        jumpLeft -= step;
    }
    if (vel != 0) {
        dy += vel * dt;
        float dec = 3000.0f * dt;
        vel = std::fabs(vel) <= dec ? 0 : vel - (vel > 0 ? dec : -dec);
    }
    scrollY += dy;
    float maxScroll = std::max(0.0f, totalH - vh);
    if (scrollY < 0 || scrollY > maxScroll) vel = 0;
    scrollY = clampf(scrollY, 0, maxScroll);
    if (dy < -0.01f && scrollY < vh && lo > 0 && chapters[lo].st == ChapterState::Loaded) {
        lo--;  // scrolling back past the start: prepend the previous chapter
        loadChapter(lo);
    }
    float drawW = vw * webZoom;
    float ox = std::max(0.0f, (drawW - vw) / 2);
    webPanX = clampf(webPanX, -ox, ox);

    // New anchor: the block at the top edge (a divider hands over to the page below it).
    int i = itemAt(scrollY);
    if (i >= 0) {
        if (items[i].page == -2 && i + 1 < (int)items.size()) i++;
        anchor.ch = items[i].ch;
        anchor.page = items[i].page;
        anchor.off = scrollY - items[i].y;
    }
    // Current page: the block at the middle of the screen.
    int m = itemAt(scrollY + vh / 2);
    if (m >= 0 && items[m].page >= 0 && (items[m].ch != pos.ch || items[m].page != pos.page)) {
        bool chChanged = items[m].ch != pos.ch;
        bool forward = items[m].ch > pos.ch;
        pos = {items[m].ch, items[m].page, 0};
        dirty = true;
        dirtyAt = nowMs();
        if (chChanged) notifyChapterBanner(pos.ch, forward);
    }
    // The next chapter is appended as the end approaches.
    if (scrollY + vh > totalH - 3 * vh && hi + 1 < (int)chapters.size() && chapters[hi].st == ChapterState::Loaded) {
        hi++;
        loadChapter(hi);
    }
    // The chapter counts as read once its last page is on screen.
    for (auto& it : items)
        if (it.page >= 0 && it.page == pageCount(it.ch) - 1 && it.y < scrollY + vh && it.y + it.h > scrollY) markRead(it.ch);

    // Pages to decode: visible +-2 screens; kept: +-3 screens.
    std::vector<std::pair<std::pair<int, int>, int>> want;
    float vc = scrollY + vh / 2;
    for (auto& it : items) {
        if (it.page < 0) continue;
        bool inWant = it.y + it.h > scrollY - 2 * vh && it.y < scrollY + 3 * vh;
        bool inKeep = it.y + it.h > scrollY - 3 * vh && it.y < scrollY + 4 * vh;
        if (inWant) want.push_back({{it.ch, it.page}, (int)std::fabs(it.y + it.h / 2 - vc)});
        else if (inKeep) want.push_back({{it.ch, it.page}, -1});
    }
    manageWindow(want, true);
}

void ReaderView::drawWebtoon(NVGcontext* vg) {
    float drawW = vw * webZoom;
    float dx = vx + (vw - drawW) / 2 + webPanX;
    for (auto& it : items) {
        if (it.y + it.h < scrollY || it.y > scrollY + vh) continue;
        float sy = vy + it.y - scrollY;
        if (it.page == -2) {
            drawText(vg, "下一话：" + chapterName(it.ch), vx + vw / 2, sy + it.h / 2, 24, nvgRGB(190, 190, 190), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            continue;
        }
        if (it.page == -1) {
            auto& c = chapters[it.ch];
            bool failed = c.st == ChapterState::Failed;
            drawPlaceholder(vg, vx, sy, vw, it.h, failed ? "章节加载失败：" + c.error : "正在加载 " + c.name + " …", failed, failed);
            continue;
        }
        PageState& ps = chapters[it.ch].pages[it.page];
        if (ps.st == PageState::Ready && !ps.parts.empty()) {
            drawTiles(vg, ps.parts[0], dx, sy, drawW / ps.parts[0].w);
        } else {
            bool err = ps.st == PageState::Error;
            // The message sits in the visible part of the block.
            float top = std::max(sy, vy), bot = std::min(sy + it.h, vy + vh);
            nvgBeginPath(vg);
            nvgRect(vg, vx, sy, vw, it.h);
            nvgFillColor(vg, nvgRGB(24, 24, 28));
            nvgFill(vg);
            drawPlaceholder(vg, vx, top, vw, std::max(60.0f, bot - top), err ? "第 " + std::to_string(it.page + 1) + " 页加载失败：" + ps.error : "第 " + std::to_string(it.page + 1) + " 页", err, err);
        }
    }
}

// ---- common ----------------------------------------------------------------------------------------

void ReaderView::setMode(Mode m) {
    if (m == mode) return;
    bool wasPaged = paged();
    mode = m;
    yomi::setSettings({{"reader_mode", modeName((int)m)}});
    freeAllPages(true);
    uploads.clear();
    unitsDirty = true;
    pos.sub = 0;
    zoomIdx = 0;
    zoom = 0;
    panX = panY = 0;
    webZoom = 1.0f;
    webPanX = 0;
    vel = jumpLeft = 0;
    if (wasPaged && !paged()) {
        anchor.ch = pos.ch;
        anchor.page = pos.page;
        anchor.off = 0;
    }
}

// ---- rotation ----------------------------------------------------------------------------------
// Logical space = what the reader lays out in and the user sees: the window rotated by `rot`
// (portrait, 720x1280 on the Switch). rot 90: Switch turned clockwise, the screen's left edge is the
// top (right Joy-Con at the bottom); rot 270: turned counter-clockwise, the screen's right edge is
// the top. Window (x right, y down) -> logical (u right, v down): 90: u = H - y, v = x;
// 270: u = y, v = W - x.

void ReaderView::rotVec(float px, float py, float& lx, float& ly) const {
    if (rot == 90) {
        lx = -py;
        ly = px;
    } else if (rot == 270) {
        lx = py;
        ly = -px;
    } else {
        lx = px;
        ly = py;
    }
}

void ReaderView::unrotVec(float lx, float ly, float& px, float& py) const {
    if (rot == 90) {
        px = ly;
        py = -lx;
    } else if (rot == 270) {
        px = -ly;
        py = lx;
    } else {
        px = lx;
        py = ly;
    }
}

void ReaderView::toLogical(float sx, float sy, float& u, float& v) const {
    float x = sx - scrX, y = sy - scrY;
    if (rot == 90) {
        u = scrH - y;
        v = x;
    } else if (rot == 270) {
        u = y;
        v = scrW - x;
    } else {
        u = x;
        v = y;
    }
}

// Is the d-pad button that points in the logical direction (lx, ly) held?
bool ReaderView::logicalDown(const ControllerState& cs, int lx, int ly) const {
    float px, py;
    unrotVec((float)lx, (float)ly, px, py);
    if (px < -0.5f) return cs.buttons[BUTTON_LEFT];
    if (px > 0.5f) return cs.buttons[BUTTON_RIGHT];
    if (py < -0.5f) return cs.buttons[BUTTON_UP];
    return cs.buttons[BUTTON_DOWN];
}

void ReaderView::applyViewport() {
    vx = vy = 0;
    vw = rot ? scrH : scrW;
    vh = rot ? scrW : scrH;
}

void ReaderView::clearUploads() {
    if (vgc)
        for (auto& u : uploads)
            for (auto& part : u.done)
                for (int t : part.tex) nvgDeleteImage(vgc, t);
    uploads.clear();
}

void ReaderView::setRotation(int deg) {
    deg = deg == 90 || deg == 270 ? deg : 0;
    if (deg == rot) return;
    bool tall = rot != 0, nowTall = deg != 0;
    rot = deg;
    yomi::setSettings({{"reader_rotation", deg}});
    applyViewport();
    pendingTapAt = lastTapAt = 0;
    vel = jumpLeft = 0;
    panX = panY = 0;
    webPanX = 0;
    zoom = 0;  // paged: snap to the new fit
    zoomIdx = 0;
    stickEdge = 0;
    if (paged() && tall != nowTall) {
        // The paged decode box (viewport x 2) swaps its long side: decode again (the files are
        // cached). Webtoon textures are reused: the width cap only changes by ~12%.
        freeAllPages(false);
        clearUploads();
    }
}

void ReaderView::stepPage(int dir) {
    if (paged()) turn(dir);
    else jumpLeft += dir * vh * 0.88f;
}

// A press in logical directions (the screen as the user sees it).
void ReaderView::navDir(int lx, int ly) {
    if (overlay) {
        if (lx) {
            if (overlayRow == 0) gotoPage(pos.ch, pos.page + lx);
            else if (overlayRow == 1) {
                int c = (int)mode + lx;
                if (c >= 0 && c < 3) setMode((Mode)c);
            } else if (overlayRow == 2) overlayChoice = lx < 0 ? 0 : 1;
            else {
                static const int degs[] = {0, 90, 270};
                int i = rot == 90 ? 1 : rot == 270 ? 2 : 0;
                setRotation(degs[std::max(0, std::min(2, i + lx))]);
            }
        } else if (ly < 0) overlayRow = std::max(0, overlayRow - 1);
        else overlayRow = std::min(3, overlayRow + 1);
        return;
    }
    if (!paged()) return;  // webtoon scrolls from the held buttons in updateWebtoon
    if (lx) turn((lx < 0) == (mode == Mode::PagedRtl) ? 1 : -1);
    else panBy(0, ly < 0 ? 160 : -160);
}

void ReaderView::padDir(int px, int py) {
    float lx, ly;
    rotVec((float)px, (float)py, lx, ly);
    navDir((int)std::lround(lx), (int)std::lround(ly));
}

void ReaderView::gotoPage(int ci, int page) {
    if (ci < 0 || ci >= (int)chapters.size() || chapters[ci].st != ChapterState::Loaded) return;
    page = std::max(0, std::min(page, (int)chapters[ci].pages.size() - 1));
    if (paged()) {
        if (unitsDirty) rebuildUnits();
        for (size_t i = 0; i < units.size(); i++)
            if (units[i].ch == ci && units[i].page == page) {
                setCur((int)i);
                return;
            }
    } else {
        anchor.ch = ci;
        anchor.page = page;
        anchor.off = 0;
        vel = jumpLeft = 0;
        pos = {ci, page, 0};
        dirty = true;
        dirtyAt = nowMs();
    }
}

void ReaderView::resetTo(int ci, int page) {
    freeAllPages(false);
    uploads.clear();
    for (int i = 0; i < (int)chapters.size(); i++) {
        if (i == ci) continue;
        auto& c = chapters[i];
        if (c.reqId) yomi::cancel(c.reqId);
        c.reqId = 0;
        c.st = ChapterState::NotLoaded;
        c.pages.clear();
    }
    lo = hi = ci;
    pos = {ci, page, 0};
    anchor.ch = ci;
    anchor.page = page;
    anchor.off = 0;
    vel = jumpLeft = 0;
    wantLast = false;
    unitsDirty = true;
    zoom = 0;
    zoomIdx = 0;
    panX = panY = 0;
    loadChapter(ci);
    notifyChapterBanner(ci, true);
    bannerText = chapterName(ci);
    dirty = false;
}

void ReaderView::jumpChapter(int dir) {
    int target = pos.ch + dir;
    if (target < 0) {
        Application::notify("已经是第一话");
        return;
    }
    if (target >= (int)chapters.size()) {
        Application::notify("已经是最后一话");
        return;
    }
    saveProgress();
    resetTo(target, 0);
}

void ReaderView::toggleOverlay() {
    overlay = !overlay;
    overlayRow = 0;
    overlayChoice = 1;
}

void ReaderView::saveProgress() {
    dirty = false;
    if (pos.page < 0 || pos.ch < 0 || pos.ch >= (int)chapters.size()) return;
    if (chapters[pos.ch].st != ChapterState::Loaded) return;
    auto& c = chapters[pos.ch];
    lastSavedCh = pos.ch;
    lastSavedPage = pos.page;
    yomi::Json e = {{"source", args.manga.source}, {"url", args.manga.url}, {"title", args.manga.title},
                    {"cover", args.manga.cover}, {"chapter_url", c.url}, {"chapter_name", c.name},
                    {"page", pos.page}, {"updated_at", (int64_t)time(nullptr)}};
    yomi::call(yomi::withBoth("history_save", "entry", e));
    if (args.onProgress) args.onProgress(c.url, c.name, pos.page);
}

void ReaderView::markRead(int ci) {
    if (ci < 0 || ci >= (int)chapters.size()) return;
    auto& c = chapters[ci];
    if (c.readMarked) return;
    c.readMarked = true;
    yomi::call(yomi::cmd("mark_read", {{"source", args.manga.source}, {"manga_url", args.manga.url},
                                       {"chapter_urls", yomi::Json::array({c.url})}, {"read", true}}));
    if (args.onRead) args.onRead(c.url);
}

void ReaderView::update(NVGcontext* vg, float dt) {
    processUploads(vg);
    if (paged()) {
        if (unitsDirty) {
            rebuildUnits();
            int i = indexOfPos();
            cur = i;
            // Keep the canonical position unless it is still waiting for its chapter to load.
            if (!units.empty() && units[i].page >= 0) pos = {units[i].ch, units[i].page, units[i].sub};
        }
        if (cur >= (int)units.size()) cur = std::max(0, (int)units.size() - 1);
        // Right stick pans, a left-stick flick turns the page.
        const ControllerState& cs = Application::getControllerState();
        if (!overlay) {
            float rx, ry, lx, lyUnused;
            rotVec(cs.axes[RIGHT_X], cs.axes[RIGHT_Y], rx, ry);
            if (std::fabs(rx) > 0.2f) panX -= rx * 900.0f * dt;
            if (std::fabs(ry) > 0.2f) panY -= ry * 900.0f * dt;
            rotVec(cs.axes[LEFT_X], cs.axes[LEFT_Y], lx, lyUnused);
            if (std::fabs(lx) > 0.7f && stickEdge == 0) {
                stickEdge = lx;
                turn((lx > 0) == (mode == Mode::PagedLtr) ? 1 : -1);
            } else if (std::fabs(lx) < 0.3f) stickEdge = 0;
        }
        // Chapter continuation: load the next one before the last pages are reached.
        if (!units.empty() && cur + kAhead >= (int)units.size() - 1 && hi + 1 < (int)chapters.size() &&
            chapters[hi].st == ChapterState::Loaded) {
            hi++;
            loadChapter(hi);
            rebuildUnits();
            cur = indexOfPos();
        }
        std::vector<std::pair<std::pair<int, int>, int>> want;
        for (int k = -kAhead - 1; k <= kAhead + 1; k++) {
            int i = cur + k;
            if (i < 0 || i >= (int)units.size() || units[i].page < 0) continue;
            bool inWant = std::abs(k) <= kAhead;
            want.push_back({{units[i].ch, units[i].page}, inWant ? std::abs(k) : -1});
        }
        manageWindow(want, false);
        // A chapter counts as read once its last page is shown.
        if (!units.empty() && units[cur].page >= 0 && units[cur].page == pageCount(units[cur].ch) - 1) {
            const PageState* ps = pageAt(units[cur].ch, units[cur].page);
            int n = ps ? std::max(1, ps->nparts) : 1;
            if (units[cur].sub >= n - 1) markRead(units[cur].ch);
        }
    } else {
        updateWebtoon(dt);
    }
    int64_t now = nowMs();
    if (pendingTapAt && now - pendingTapAt > 280) {
        pendingTapAt = 0;
        if (overlay) return;
        float x = pendingTapX, y = pendingTapY;
        if (paged()) {
            if (x < vw / 3) turn(mode == Mode::PagedRtl ? 1 : -1);
            else if (x > vw * 2 / 3) turn(mode == Mode::PagedRtl ? -1 : 1);
            else toggleOverlay();
        } else {
            if (y < vh / 3 && x > vw / 3 && x < vw * 2 / 3) jumpLeft -= vh * 0.88f;
            else if (y > vh * 2 / 3 && x > vw / 3 && x < vw * 2 / 3) jumpLeft += vh * 0.88f;
            else toggleOverlay();
        }
    }
    if (dirty && now - dirtyAt >= 1000) saveProgress();
}

void ReaderView::tapAt(float sx, float sy) {
    float x, y;
    toLogical(sx, sy, x, y);
    int64_t now = nowMs();
    if (overlay) {
        if (prevRect.hit(x, y)) {
            jumpChapter(-1);
            overlay = false;
        } else if (nextRect.hit(x, y)) {
            jumpChapter(1);
            overlay = false;
        } else if (sliderRect.hit(x, y)) {
            float f = clampf((x - sliderX) / sliderW, 0, 1);
            gotoPage(pos.ch, (int)std::lround(f * std::max(0, pageCount(pos.ch) - 1)));
        } else {
            for (int i = 0; i < 3; i++)
                if (modeRect[i].hit(x, y)) {
                    setMode((Mode)i);
                    return;
                }
            static const int degs[] = {0, 90, 270};
            for (int i = 0; i < 3; i++)
                if (rotRect[i].hit(x, y)) {
                    setRotation(degs[i]);
                    return;
                }
            if (!panelRect.hit(x, y)) overlay = false;
        }
        return;
    }
    bool center = x > vw / 3 && x < vw * 2 / 3;
    if (center && lastTapAt && now - lastTapAt < 320 && std::fabs(x - lastTapX) < 50 && std::fabs(y - lastTapY) < 50) {
        pendingTapAt = 0;
        lastTapAt = 0;
        if (paged()) zoomStep(zoomIdx == 0 ? 1 : -2);
        else zoomStep(webZoom > 1.01f ? -2 : 1);
        return;
    }
    lastTapAt = now;
    lastTapX = x;
    lastTapY = y;
    if (!center && paged()) {  // page turns by tap are immediate
        pendingTapAt = 0;
        if (x < vw / 3) turn(mode == Mode::PagedRtl ? 1 : -1);
        else turn(mode == Mode::PagedRtl ? -1 : 1);
        return;
    }
    pendingTapAt = now;  // single tap in the middle: wait for a possible double tap
    pendingTapX = x;
    pendingTapY = y;
}

void ReaderView::onPan(const PanGestureStatus& st) {
    static float swipeDx = 0, swipeDy = 0, wheelAccum = 0;
    bool wheel = st.deltaOnly;
    // Touch positions and deltas are window space: rotate them into logical space. The mouse wheel
    // keeps its own vertical meaning.
    float pu, pv, su, sv;
    toLogical(st.position.x, st.position.y, pu, pv);
    toLogical(st.startPosition.x, st.startPosition.y, su, sv);
    float dX, dY;
    if (wheel) {
        dX = st.delta.x;
        dY = st.delta.y;
    } else {
        // borealis reports delta as (previous - current), the opposite of the finger's motion.
        // Negate it so dX / dY are the finger's movement and the content follows the finger.
        rotVec(-st.delta.x, -st.delta.y, dX, dY);
    }
    if (overlay) {
        if (st.state == GestureState::START) sliderDrag = sliderRect.hit(su, sv);
        if (sliderDrag && (st.state == GestureState::START || st.state == GestureState::STAY)) {
            float f = clampf((pu - sliderX) / sliderW, 0, 1);
            gotoPage(pos.ch, (int)std::lround(f * std::max(0, pageCount(pos.ch) - 1)));
        }
        if (st.state == GestureState::END) sliderDrag = false;
        return;
    }
    if (st.state == GestureState::START) {
        swipeDx = swipeDy = 0;
        vel = 0;
    }
    if (paged()) {
        bool zoomedIn = zoomIdx > 0;
        if (zoomedIn) {
            panX += dX;
            panY += dY;
            return;
        }
        if (wheel) {
            wheelAccum += dY;
            if (std::fabs(wheelAccum) > 60) {
                turn(wheelAccum < 0 ? 1 : -1);
                wheelAccum = 0;
            }
            return;
        }
        if (st.state == GestureState::START || st.state == GestureState::STAY) {
            swipeDx += dX;
            swipeDy += dY;
        }
        if (st.state == GestureState::END && std::fabs(swipeDx) > 80 && std::fabs(swipeDx) > std::fabs(swipeDy) * 1.2f) {
            // The page follows the finger: dragging right reveals what lies to the left.
            bool next = (swipeDx > 0) == (mode == Mode::PagedRtl);
            turn(next ? 1 : -1);
        }
        return;
    }
    // webtoon: the strip follows the finger (and wheel), with inertia after a fling
    if (st.state == GestureState::START || st.state == GestureState::STAY || wheel) {
        jumpLeft -= dY * (wheel ? 3.0f : 1.0f);
        webPanX += dX;
    }
    // Fling speed along the logical vertical axis: window y (0), window x (90, same sign), or
    // window x reversed (270).
    float dist = rot ? st.acceleration.distance.x : st.acceleration.distance.y;
    float tm = rot ? st.acceleration.time.x : st.acceleration.time.y;
    if (rot == 270) dist = -dist;
    // borealis: time = -|v| / a (always negative) and distance = v * time / 2 with v measured as
    // (previous - current), so 2 * distance / time is that v: the scroll velocity that keeps the
    // strip moving the way the finger flung it.
    if (st.state == GestureState::END && std::fabs(tm) > 0.01f) {
        float v = 2.0f * dist / tm;
        vel = clampf(v, -6000, 6000);
    }
}

// ---- drawing ---------------------------------------------------------------------------------------

void ReaderView::drawText(NVGcontext* vg, const std::string& s, float x, float y, float size, NVGcolor c, int align) {
    nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
    nvgFontSize(vg, size);
    nvgTextAlign(vg, align);
    nvgFillColor(vg, c);
    nvgText(vg, x, y, s.c_str(), nullptr);
}

void ReaderView::drawPlaceholder(NVGcontext* vg, float x, float y, float w, float h, const std::string& msg, bool error, bool retryHint) {
    float cx = x + w / 2, cy = y + h / 2;
    if (!error) {
        wantFrame = true;  // the spinner turns
        float t = nowMs() / 1000.0f;
        nvgBeginPath(vg);
        nvgArc(vg, cx, cy - 20, 22, t * 6.0f, t * 6.0f + 4.2f, NVG_CW);
        nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 200));
        nvgStrokeWidth(vg, 4);
        nvgLineCap(vg, NVG_ROUND);
        nvgStroke(vg);
        drawText(vg, msg, cx, cy + 34, 20, nvgRGBA(255, 255, 255, 170), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        return;
    }
    nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
    nvgFontSize(vg, 22);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
    nvgFillColor(vg, nvgRGB(235, 130, 120));
    float bw = std::min(w - 80, 760.0f);
    nvgTextBox(vg, cx - bw / 2, cy - 40, bw, msg.c_str(), nullptr);
    if (retryHint) drawText(vg, "A 重试", cx, cy + 70, 24, nvgRGBA(255, 255, 255, 220), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
}

void ReaderView::drawBanner(NVGcontext* vg) {
    int64_t now = nowMs();
    if (bannerText.empty() || now > bannerUntil) return;
    float a = clampf((bannerUntil - now) / 500.0f, 0, 1);
    nvgFontFaceId(vg, Application::getFont(FONT_REGULAR));
    nvgFontSize(vg, 24);
    float tw = nvgTextBounds(vg, 0, 0, bannerText.c_str(), nullptr, nullptr);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, vx + vw / 2 - tw / 2 - 24, vy + 24, tw + 48, 48, 24);
    nvgFillColor(vg, nvgRGBA(0, 0, 0, (int)(190 * a)));
    nvgFill(vg);
    drawText(vg, bannerText, vx + vw / 2, vy + 48, 24, nvgRGBA(255, 255, 255, (int)(255 * a)), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
}

void ReaderView::drawCounter(NVGcontext* vg) {
    if (pos.page < 0) return;
    std::string s = std::to_string(pos.page + 1) + " / " + std::to_string(pageCount(pos.ch));
    if (paged() && !units.empty() && units[cur].page >= 0) {
        int n = std::max(1, chapters[units[cur].ch].pages[units[cur].page].nparts);
        if (n > 1) s += "  (" + std::to_string(units[cur].sub + 1) + "/" + std::to_string(n) + ")";
    }
    drawText(vg, s, vx + vw - 16, vy + vh - 12, 16, nvgRGBA(255, 255, 255, 120), NVG_ALIGN_RIGHT | NVG_ALIGN_BOTTOM);
}

void ReaderView::drawOverlay(NVGcontext* vg) {
    // Top bar
    nvgBeginPath(vg);
    nvgRect(vg, vx, vy, vw, 64);
    nvgFillColor(vg, nvgRGBA(0, 0, 0, 200));
    nvgFill(vg);
    drawText(vg, args.manga.title + "  ·  " + chapterName(pos.ch), vx + 28, vy + 32, 24, nvgRGB(255, 255, 255), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

    // Bottom panel
    float ph = 330, py = vy + vh - ph;
    panelRect = {vx, py, vw, ph};
    nvgBeginPath(vg);
    nvgRect(vg, vx, py, vw, ph);
    nvgFillColor(vg, nvgRGBA(10, 10, 14, 235));
    nvgFill(vg);
    NVGcolor accent = nvgRGB(0, 200, 190), dim = nvgRGB(70, 74, 84);
    auto focusBox = [&](float x, float y, float w, float h, bool on) {
        if (!on) return;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x - 4, y - 4, w + 8, h + 8, 10);
        nvgStrokeColor(vg, accent);
        nvgStrokeWidth(vg, 3);
        nvgStroke(vg);
    };

    // Row 0: page slider
    int total = std::max(1, pageCount(pos.ch));
    sliderX = vx + 150;
    sliderW = vw - 300;
    sliderY = py + 52;
    sliderRect = {sliderX - 10, sliderY - 22, sliderW + 20, 44};
    drawText(vg, "页", vx + 40, sliderY, 22, nvgRGB(220, 220, 220), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, sliderX, sliderY - 4, sliderW, 8, 4);
    nvgFillColor(vg, dim);
    nvgFill(vg);
    float f = total > 1 ? (float)std::max(0, pos.page) / (total - 1) : 0;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, sliderX, sliderY - 4, sliderW * f, 8, 4);
    nvgFillColor(vg, accent);
    nvgFill(vg);
    nvgBeginPath(vg);
    nvgCircle(vg, sliderX + sliderW * f, sliderY, 11);
    nvgFillColor(vg, nvgRGB(255, 255, 255));
    nvgFill(vg);
    drawText(vg, std::to_string(std::max(0, pos.page) + 1) + " / " + std::to_string(total), vx + vw - 40, sliderY, 22, nvgRGB(220, 220, 220), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    focusBox(sliderRect.x, sliderRect.y, sliderRect.w, sliderRect.h, overlayRow == 0);

    // Row 1: mode switch
    static const char* labels[] = {"右→左（日漫）", "左→右", "条漫"};
    float chipW = std::min(230.0f, (vw - 150 - 40 - 32) / 3), chipH = 44, cy = py + 112, startX = vx + 150;
    drawText(vg, "模式", vx + 40, cy + chipH / 2, 22, nvgRGB(220, 220, 220), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    for (int i = 0; i < 3; i++) {
        float x = startX + i * (chipW + 16);
        modeRect[i] = {x, cy, chipW, chipH};
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, cy, chipW, chipH, 8);
        nvgFillColor(vg, (int)mode == i ? accent : dim);
        nvgFill(vg);
        drawText(vg, labels[i], x + chipW / 2, cy + chipH / 2, 21, (int)mode == i ? nvgRGB(0, 30, 28) : nvgRGB(230, 230, 230), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    }
    focusBox(startX, cy, 3 * chipW + 32, chipH, overlayRow == 1);

    // Row 2: previous / next chapter
    float by = py + 172, bw = std::min(230.0f, (vw - 150 - 40 - 16) / 2), bh = 44;
    prevRect = {startX, by, bw, bh};
    nextRect = {startX + bw + 16, by, bw, bh};
    drawText(vg, "章节", vx + 40, by + bh / 2, 22, nvgRGB(220, 220, 220), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    bool hasPrev = pos.ch > 0, hasNext = pos.ch + 1 < (int)chapters.size();
    for (int i = 0; i < 2; i++) {
        Rect& r = i == 0 ? prevRect : nextRect;
        bool ok = i == 0 ? hasPrev : hasNext;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, r.x, r.y, r.w, r.h, 8);
        nvgFillColor(vg, dim);
        nvgFill(vg);
        drawText(vg, i == 0 ? "◀ 上一话" : "下一话 ▶", r.x + r.w / 2, r.y + r.h / 2, 21, ok ? nvgRGB(230, 230, 230) : nvgRGB(120, 120, 126), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
        focusBox(r.x, r.y, r.w, r.h, overlayRow == 2 && overlayChoice == i);
    }

    // Row 3: rotation
    static const char* rotLabels[] = {"横屏 0°", "竖屏 90°", "竖屏 270°"};
    static const int rotDegs[] = {0, 90, 270};
    float ry = py + 232;
    drawText(vg, "旋转", vx + 40, ry + chipH / 2, 22, nvgRGB(220, 220, 220), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    for (int i = 0; i < 3; i++) {
        float x = startX + i * (chipW + 16);
        rotRect[i] = {x, ry, chipW, chipH};
        bool on = rot == rotDegs[i];
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, ry, chipW, chipH, 8);
        nvgFillColor(vg, on ? accent : dim);
        nvgFill(vg);
        drawText(vg, rotLabels[i], x + chipW / 2, ry + chipH / 2, 21, on ? nvgRGB(0, 30, 28) : nvgRGB(230, 230, 230), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    }
    focusBox(startX, ry, 3 * chipW + 32, chipH, overlayRow == 3);
    drawText(vg, "←→ 调整 · ↑↓ 选择 · A 确定 · B / L3 关闭", vx + vw / 2, py + ph - 22, 17, nvgRGBA(255, 255, 255, 120), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
}

void ReaderView::draw(NVGcontext* vg, float x, float y, float w, float h, Style, FrameContext*) {
    if (closed) return;
    scrX = x;
    scrY = y;
    scrW = w;
    scrH = h;
    applyViewport();
    vgc = vg;
    int64_t now = nowMs();
    float dt = lastFrame ? std::min(0.1f, (now - lastFrame) / 1000.0f) : 1.0f / 60;
    lastFrame = now;
    wantFrame = false;

    update(vg, dt);

    nvgSave(vg);
    nvgScissor(vg, x, y, w, h);
    nvgBeginPath(vg);
    nvgRect(vg, x, y, w, h);
    nvgFillColor(vg, nvgRGB(0, 0, 0));
    nvgFill(vg);
    // Everything below draws in logical (rotated) space with its origin at (0, 0).
    if (rot == 90) {
        nvgTranslate(vg, x, y + h);
        nvgRotate(vg, -NVG_PI / 2);
    } else if (rot == 270) {
        nvgTranslate(vg, x + w, y);
        nvgRotate(vg, NVG_PI / 2);
    } else nvgTranslate(vg, x, y);
    if (paged()) drawPaged(vg);
    else drawWebtoon(vg);
    drawBanner(vg);
    if (overlay) drawOverlay(vg);
    else drawCounter(vg);
    nvgRestore(vg);
    if (wantFrame || !uploads.empty() || vel != 0 || jumpLeft != 0 || pendingTapAt || now <= bannerUntil ||
        (dirty && now - dirtyAt < 1100))
        Application::requestFrame();
}

// ---- activity -------------------------------------------------------------------------------------

namespace {

class ReaderActivity : public Activity {
public:
    explicit ReaderActivity(ReaderArgs a) : args(std::move(a)) {}
    ~ReaderActivity() override {}
    View* createContentView() override {
        view = new ReaderView(std::move(args));
        view->setDimensions(View::AUTO, View::AUTO);
        return view;
    }
    void onContentAvailable() override { Application::giveFocus(view); }

private:
    ReaderArgs args;
    ReaderView* view = nullptr;
};

}  // namespace

void openReader(ReaderArgs args) { Application::pushActivity(new ReaderActivity(std::move(args))); }
