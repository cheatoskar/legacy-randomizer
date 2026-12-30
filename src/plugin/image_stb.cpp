// JPEG/PNG -> RGBA8 with stb_image (third_party/stb), for the OpenTMF build: the Windows Imaging Component of
// image.cpp does not exist on Android or Linux. Same function, same result format; no COM, safe from any thread.
#include "image.h"

#include <algorithm>
#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192
#include "stb/stb_image.h"

namespace lr {

namespace {

// Area average: every target pixel is the mean of the source pixels it covers (down-scaling only).
void shrink(const unsigned char* src, int sw, int sh, unsigned char* dst, int dw, int dh) {
    for (int y = 0; y < dh; ++y) {
        const int y0 = static_cast<int>(static_cast<long long>(y) * sh / dh);
        const int y1 = (std::max)(y0 + 1, static_cast<int>(static_cast<long long>(y + 1) * sh / dh));
        for (int x = 0; x < dw; ++x) {
            const int x0 = static_cast<int>(static_cast<long long>(x) * sw / dw);
            const int x1 = (std::max)(x0 + 1, static_cast<int>(static_cast<long long>(x + 1) * sw / dw));
            unsigned long long acc[4] = {0, 0, 0, 0};
            unsigned long long weightedA = 0;
            for (int yy = y0; yy < y1; ++yy)
                for (int xx = x0; xx < x1; ++xx) {
                    const unsigned char* p = src + (static_cast<size_t>(yy) * sw + xx) * 4;
                    acc[0] += static_cast<unsigned long long>(p[0]) * p[3];  // colour weighted by alpha
                    acc[1] += static_cast<unsigned long long>(p[1]) * p[3];
                    acc[2] += static_cast<unsigned long long>(p[2]) * p[3];
                    acc[3] += p[3];
                    weightedA += p[3];
                }
            const unsigned long long n = static_cast<unsigned long long>(y1 - y0) * (x1 - x0);
            unsigned char* o = dst + (static_cast<size_t>(y) * dw + x) * 4;
            if (weightedA == 0) {
                o[0] = o[1] = o[2] = o[3] = 0;
            } else {
                o[0] = static_cast<unsigned char>(acc[0] / weightedA);
                o[1] = static_cast<unsigned char>(acc[1] / weightedA);
                o[2] = static_cast<unsigned char>(acc[2] / weightedA);
                o[3] = static_cast<unsigned char>(acc[3] / n);
            }
        }
    }
}

}  // namespace

bool decodeImage(const std::string& bytes, int maxW, int maxH, bool flipVertical, Image& out, std::string* err) {
    out = Image();
    if (bytes.empty() || bytes.size() > 16u * 1024 * 1024) {
        if (err) *err = "no image data";
        return false;
    }
    int w = 0, h = 0, comp = 0;
    unsigned char* px = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()), static_cast<int>(bytes.size()),
                                              &w, &h, &comp, 4);
    if (!px) {
        if (err) *err = std::string("image decoder: ") + (stbi_failure_reason() ? stbi_failure_reason() : "failed");
        return false;
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        stbi_image_free(px);
        if (err) *err = "bad image size";
        return false;
    }
    int tw = w, th = h;
    if (maxW > 0 && maxH > 0 && (w > maxW || h > maxH)) {
        const double s = (std::min)(static_cast<double>(maxW) / w, static_cast<double>(maxH) / h);
        tw = (std::max)(1, static_cast<int>(w * s));
        th = (std::max)(1, static_cast<int>(h * s));
    }
    out.w = tw;
    out.h = th;
    out.rgba.resize(static_cast<size_t>(tw) * th * 4);
    if (tw == w && th == h) std::memcpy(out.rgba.data(), px, out.rgba.size());
    else shrink(px, w, h, out.rgba.data(), tw, th);
    stbi_image_free(px);
    if (flipVertical) {
        std::vector<unsigned char> row(static_cast<size_t>(tw) * 4);
        for (int y = 0; y < th / 2; ++y) {
            unsigned char* a = out.rgba.data() + static_cast<size_t>(y) * tw * 4;
            unsigned char* b = out.rgba.data() + static_cast<size_t>(th - 1 - y) * tw * 4;
            std::memcpy(row.data(), a, row.size());
            std::memcpy(a, b, row.size());
            std::memcpy(b, row.data(), row.size());
        }
    }
    return true;
}

}  // namespace lr
