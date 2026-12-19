#include <algorithm>
#include "ImageCodec.h"

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb_image.h"

#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb_image_write.h"

#include <cstring>

namespace {
void append(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<uint8_t>*>(context);
    const auto* p = static_cast<const uint8_t*>(data);
    out->insert(out->end(), p, p + size);
}
}  // namespace

bool encodeJpeg(const uint8_t* rgba, int width, int height, int quality, std::vector<uint8_t>& out) {
    out.clear();
    return stbi_write_jpg_to_func(append, &out, width, height, 4, rgba, quality) != 0 && !out.empty();
}

bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& width, int& height) {
    int n = 0;
    stbi_uc* px = stbi_load_from_memory(data, int(size), &width, &height, &n, 4);
    if (!px) return false;
    rgba.assign(px, px + size_t(width) * size_t(height) * 4);
    stbi_image_free(px);
    return true;
}

bool decodeJpeg(const uint8_t* data, size_t size, int width, int height, std::vector<uint8_t>& rgba) {
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load_from_memory(data, int(size), &w, &h, &n, 4);
    if (!px) return false;
    const bool ok = w == width && h == height;
    if (ok) rgba.assign(px, px + size_t(w) * size_t(h) * 4);
    stbi_image_free(px);
    return ok;
}

float pictureLight(const uint8_t* rgba, int width, int height) {
    if (!rgba || width <= 0 || height <= 0) return 0.0f;
    double sum = 0.0;
    long n = 0;
    const int step = std::max(1, std::min(width, height) / 64);
    for (int y = 0; y < height; y += step)
        for (int x = 0; x < width; x += step) {
            const uint8_t* p = rgba + (size_t(y) * size_t(width) + size_t(x)) * 4;
            sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
            ++n;
        }
    return n ? float(sum / double(n)) : 0.0f;
}
