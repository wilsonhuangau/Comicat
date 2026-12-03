#include "app/imaging.hpp"
#include "host/io_gate.hpp"

#include <webp/decode.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// borealis' nanovg.c holds the single STB_IMAGE_IMPLEMENTATION; here only the declarations.
#include <borealis/extern/nanovg/stb_image.h>

namespace imaging {

namespace {

bool readFile(const std::string& path, std::vector<uint8_t>& out, std::string& err) {
    iogate::Op io;  // runs on workers; refused once quitting has begun
    if (!io) {
        err = "正在退出";
        return false;
    }
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        err = "找不到图片文件";
        return false;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        err = "图片文件是空的";
        return false;
    }
    out.resize((size_t)n);
    size_t got = fread(out.data(), 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        err = "读取图片文件失败";
        return false;
    }
    return true;
}

enum class Kind { Unknown, Stb, Webp };

Kind sniff(const std::vector<uint8_t>& d) {
    if (d.size() >= 12 && !memcmp(d.data(), "RIFF", 4) && !memcmp(d.data() + 8, "WEBP", 4)) return Kind::Webp;
    if (d.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return Kind::Stb;          // jpeg
    if (d.size() >= 8 && !memcmp(d.data(), "\x89PNG\r\n\x1a\n", 8)) return Kind::Stb;            // png
    if (d.size() >= 4 && !memcmp(d.data(), "GIF8", 4)) return Kind::Stb;                          // gif
    if (d.size() >= 2 && d[0] == 'B' && d[1] == 'M') return Kind::Stb;                            // bmp
    return Kind::Unknown;
}

void flattenAlpha(Pixels& p) {
    uint8_t* q = p.rgba.data();
    size_t n = (size_t)p.w * p.h;
    for (size_t i = 0; i < n; i++, q += 4) {
        unsigned a = q[3];
        if (a == 255) continue;
        q[0] = (uint8_t)((q[0] * a + 255 * (255 - a)) / 255);
        q[1] = (uint8_t)((q[1] * a + 255 * (255 - a)) / 255);
        q[2] = (uint8_t)((q[2] * a + 255 * (255 - a)) / 255);
        q[3] = 255;
    }
}

bool near(const uint8_t* a, const uint8_t* b, int tol) {
    return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol && std::abs(a[2] - b[2]) <= tol;
}

}  // namespace

bool decodeFile(const std::string& path, Pixels& out, std::string& err) {
    std::vector<uint8_t> data;
    if (!readFile(path, data, err)) return false;
    Kind k = sniff(data);
    if (k == Kind::Unknown) {
        err = (data[0] == '<' || data[0] == '{') ? "下载到的不是图片（可能是网页或验证页）" : "不支持的图片格式";
        return false;
    }
    if (k == Kind::Webp) {
        int w = 0, h = 0;
        uint8_t* p = WebPDecodeRGBA(data.data(), data.size(), &w, &h);
        if (!p) {
            err = "WebP 图片无法解码";
            return false;
        }
        out.w = w;
        out.h = h;
        out.rgba.assign(p, p + (size_t)w * h * 4);
        WebPFree(p);
    } else {
        int w = 0, h = 0, comp = 0;
        uint8_t* p = stbi_load_from_memory(data.data(), (int)data.size(), &w, &h, &comp, 4);
        if (!p) {
            err = "图片无法解码（文件可能不完整）";
            return false;
        }
        out.w = w;
        out.h = h;
        out.rgba.assign(p, p + (size_t)w * h * 4);
        stbi_image_free(p);
    }
    flattenAlpha(out);
    return true;
}

void cropBorders(Pixels& p, bool vertical) {
    if (p.w < 16 || p.h < 16) return;
    const int tol = 16;
    auto px = [&](int x, int y) { return p.rgba.data() + ((size_t)y * p.w + x) * 4; };
    auto edgeColor = [&](const uint8_t* c) {
        bool white = c[0] >= 255 - tol && c[1] >= 255 - tol && c[2] >= 255 - tol;
        bool black = c[0] <= tol && c[1] <= tol && c[2] <= tol;
        return white || black;
    };
    auto rowUniform = [&](int y, const uint8_t* ref) {
        for (int x = 0; x < p.w; x++)
            if (!near(px(x, y), ref, tol)) return false;
        return true;
    };
    auto colUniform = [&](int x, const uint8_t* ref) {
        for (int y = 0; y < p.h; y++)
            if (!near(px(x, y), ref, tol)) return false;
        return true;
    };
    int top = 0, bottom = 0, left = 0, right = 0;
    const int maxV = p.h * 35 / 100, maxH = p.w * 35 / 100;
    if (vertical) {
        if (edgeColor(px(0, 0)))
            while (top < maxV && rowUniform(top, px(0, top))) top++;
        if (edgeColor(px(0, p.h - 1)))
            while (bottom < maxV && rowUniform(p.h - 1 - bottom, px(0, p.h - 1 - bottom))) bottom++;
    }
    if (edgeColor(px(0, 0)))
        while (left < maxH && colUniform(left, px(left, 0))) left++;
    if (edgeColor(px(p.w - 1, 0)))
        while (right < maxH && colUniform(p.w - 1 - right, px(p.w - 1 - right, 0))) right++;
    if (!top && !bottom && !left && !right) return;
    int nw = p.w - left - right, nh = p.h - top - bottom;
    if (nw < p.w / 3 || nh < p.h / 3) return;  // nearly blank page: leave it alone
    p = cropRect(p, left, top, nw, nh);
}

Pixels cropRect(const Pixels& p, int x, int y, int w, int h) {
    Pixels o;
    o.w = w;
    o.h = h;
    o.rgba.resize((size_t)w * h * 4);
    for (int r = 0; r < h; r++)
        memcpy(o.rgba.data() + (size_t)r * w * 4, p.rgba.data() + ((size_t)(y + r) * p.w + x) * 4, (size_t)w * 4);
    return o;
}

Pixels resize(const Pixels& p, int nw, int nh) {
    nw = std::max(1, nw);
    nh = std::max(1, nh);
    if (nw == p.w && nh == p.h) return p;
    // Horizontal pass into a w'=nw, h=p.h buffer, then a vertical pass. Box weights with
    // fractional edge coverage (an exact area average when shrinking).
    std::vector<uint8_t> tmp((size_t)nw * p.h * 4);
    const double sx = (double)p.w / nw;
    for (int y = 0; y < p.h; y++) {
        const uint8_t* row = p.rgba.data() + (size_t)y * p.w * 4;
        for (int ox = 0; ox < nw; ox++) {
            double a = ox * sx, b = (ox + 1) * sx;
            int i0 = (int)a, i1 = std::min(p.w - 1, (int)std::ceil(b) - 1);
            double acc[3] = {0, 0, 0}, wsum = 0;
            for (int i = i0; i <= i1; i++) {
                double wgt = std::min<double>(b, i + 1) - std::max<double>(a, i);
                if (wgt <= 0) continue;
                acc[0] += row[i * 4] * wgt;
                acc[1] += row[i * 4 + 1] * wgt;
                acc[2] += row[i * 4 + 2] * wgt;
                wsum += wgt;
            }
            uint8_t* o = tmp.data() + ((size_t)y * nw + ox) * 4;
            if (wsum <= 0) wsum = 1;
            o[0] = (uint8_t)(acc[0] / wsum + 0.5);
            o[1] = (uint8_t)(acc[1] / wsum + 0.5);
            o[2] = (uint8_t)(acc[2] / wsum + 0.5);
            o[3] = 255;
        }
    }
    Pixels out;
    out.w = nw;
    out.h = nh;
    out.rgba.resize((size_t)nw * nh * 4);
    const double sy = (double)p.h / nh;
    std::vector<double> acc((size_t)nw * 3);
    for (int oy = 0; oy < nh; oy++) {
        double a = oy * sy, b = (oy + 1) * sy;
        int j0 = (int)a, j1 = std::min(p.h - 1, (int)std::ceil(b) - 1);
        std::fill(acc.begin(), acc.end(), 0.0);
        double wsum = 0;
        for (int j = j0; j <= j1; j++) {
            double wgt = std::min<double>(b, j + 1) - std::max<double>(a, j);
            if (wgt <= 0) continue;
            const uint8_t* row = tmp.data() + (size_t)j * nw * 4;
            for (int x = 0; x < nw; x++) {
                acc[x * 3] += row[x * 4] * wgt;
                acc[x * 3 + 1] += row[x * 4 + 1] * wgt;
                acc[x * 3 + 2] += row[x * 4 + 2] * wgt;
            }
            wsum += wgt;
        }
        if (wsum <= 0) wsum = 1;
        uint8_t* o = out.rgba.data() + (size_t)oy * nw * 4;
        for (int x = 0; x < nw; x++) {
            o[x * 4] = (uint8_t)(acc[x * 3] / wsum + 0.5);
            o[x * 4 + 1] = (uint8_t)(acc[x * 3 + 1] / wsum + 0.5);
            o[x * 4 + 2] = (uint8_t)(acc[x * 3 + 2] / wsum + 0.5);
            o[x * 4 + 3] = 255;
        }
    }
    return out;
}

static void tilePart(Pixels&& scaled, Part& part) {
    part.w = scaled.w;
    part.h = scaled.h;
    for (int y0 = 0; y0 < scaled.h; y0 += kMaxTile) {
        Tile t;
        t.y0 = y0;
        t.h = std::min(kMaxTile, scaled.h - y0);
        t.rgba.assign(scaled.rgba.begin() + (size_t)y0 * scaled.w * 4,
                      scaled.rgba.begin() + (size_t)(y0 + t.h) * scaled.w * 4);
        part.tiles.push_back(std::move(t));
    }
}

bool prepare(const std::string& path, const PrepareOptions& opt, std::vector<Part>& parts, std::string& err) {
    Pixels img;
    if (!decodeFile(path, img, err)) return false;
    if (opt.crop) cropBorders(img, !opt.webtoon);
    std::vector<Pixels> halves;
    if (opt.split && !opt.webtoon && img.w > img.h * 1.2) {
        int lw = img.w / 2;
        halves.push_back(cropRect(img, 0, 0, lw, img.h));
        halves.push_back(cropRect(img, lw, 0, img.w - lw, img.h));
        img = Pixels();
    } else {
        halves.push_back(std::move(img));
    }
    for (auto& h : halves) {
        double s = 1.0;
        if (opt.webtoon) s = std::min(1.0, (double)opt.maxW / h.w);
        else s = std::min({1.0, (double)opt.boxW / h.w, (double)opt.boxH / h.h});
        Pixels scaled = s < 1.0 ? resize(h, std::max(1, (int)std::lround(h.w * s)), std::max(1, (int)std::lround(h.h * s)))
                                : std::move(h);
        Part part;
        tilePart(std::move(scaled), part);
        parts.push_back(std::move(part));
    }
    return true;
}

bool decodeThumb(const std::string& path, int maxW, int maxH, Pixels& out, std::string& err) {
    Pixels img;
    if (!decodeFile(path, img, err)) return false;
    double s = std::min({1.0, (double)maxW / img.w, (double)maxH / img.h});
    out = s < 1.0 ? resize(img, std::max(1, (int)std::lround(img.w * s)), std::max(1, (int)std::lround(img.h * s)))
                  : std::move(img);
    return true;
}

}  // namespace imaging
