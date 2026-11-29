#pragma once
// JPEG in memory, for the seek bar previews kept on disk (stb_image, public domain).

#include <cstddef>
#include <cstdint>
#include <vector>

bool encodeJpeg(const uint8_t* rgba, int width, int height, int quality, std::vector<uint8_t>& out);
// A PNG or JPEG of any size, as RGBA.
bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& width, int& height);
// The picture must be width x height; false if it isn't, or isn't a JPEG.
bool decodeJpeg(const uint8_t* data, size_t size, int width, int height, std::vector<uint8_t>& rgba);
