#pragma once

// Image decoding for the reader and the cover cards. Everything here is pure CPU work and runs
// on worker threads; nothing touches OpenGL / nanovg.
#include <cstdint>
#include <string>
#include <vector>

namespace imaging {

struct Pixels {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;  // w * h * 4, opaque
    bool empty() const { return w <= 0 || h <= 0; }
};

// Reads the file, sniffs the magic bytes (jpeg / png / gif / bmp via stb_image, webp via libwebp;
// the extension is ignored) and decodes to RGBA. Transparent pixels are flattened onto white.
bool decodeFile(const std::string& path, Pixels& out, std::string& err);

// Trims uniform white or black margins (tolerance 16 per channel). `vertical` false = only the
// left and right edges (webtoon strips must stay seamless at top and bottom).
void cropBorders(Pixels& p, bool vertical);

Pixels cropRect(const Pixels& p, int x, int y, int w, int h);
// Area-average downscale (also fine for small upscales).
Pixels resize(const Pixels& p, int nw, int nh);

struct Tile {
    int y0 = 0, h = 0;          // in the scaled part, rows [y0, y0 + h)
    std::vector<uint8_t> rgba;  // part.w * h * 4
};
struct Part {
    int w = 0, h = 0;
    std::vector<Tile> tiles;  // each at most kMaxTile rows tall
};
constexpr int kMaxTile = 2048;

struct PrepareOptions {
    bool webtoon = false;  // width capped at maxW; otherwise fit inside boxW x boxH
    int maxW = 1280;       // webtoon width cap (logical viewport width, x2 when the reader is rotated)
    int boxW = 2560, boxH = 1440;  // paged fit box (logical viewport x 2 for zoom headroom)
    bool split = false;    // paged only: split wide pages into two halves
    bool crop = false;
};

// Decodes, crops, splits, downscales and tiles. Parts come out left to right.
bool prepare(const std::string& path, const PrepareOptions& opt, std::vector<Part>& parts, std::string& err);

// Decodes and downscales to fit inside maxW x maxH (covers).
bool decodeThumb(const std::string& path, int maxW, int maxH, Pixels& out, std::string& err);

}  // namespace imaging
