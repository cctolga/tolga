#pragma once
// JPEG in memory, for the seek bar previews kept on disk (stb_image, public domain).

#include <cstddef>
#include <cstdint>
#include <vector>

bool encodeJpeg(const uint8_t* rgba, int width, int height, int quality, std::vector<uint8_t>& out);
// A PNG or JPEG of any size, as RGBA.
bool decodeImage(const uint8_t* data, size_t size, std::vector<uint8_t>& rgba, int& width, int& height);
// How light a picture is, 0..255: the mean brightness of a sample of its pixels. Under
// kDarkPicture it reads as (nearly) black on a card: another frame is looked for.
float pictureLight(const uint8_t* rgba, int width, int height);
constexpr float kDarkPicture = 45.0f;
// The picture must be width x height; false if it isn't, or isn't a JPEG.
bool decodeJpeg(const uint8_t* data, size_t size, int width, int height, std::vector<uint8_t>& rgba);
