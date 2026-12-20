// Decoder for the textures in assets/crt_composite/bezel_pack.bin (CRTB v3).
// The encoder is scratch/webtune/bezel_codec.py; keep the two in step.
//
// Each texture is RGBA with 16-bit channels, stored as:
//   residual = 2D gradient prediction (left + up - upleft), mod 2^16
//   zigzag, then planar: all of R, G, B, A
//   split into one plane of low bytes followed by one of high bytes
//   compressed with Windows LZMS (Compression API, buffer mode)
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <compressapi.h>
#pragma comment(lib, "cabinet.lib")

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bezel {

// Returns w*h*4 interleaved 16-bit channels, or an empty vector on failure.
inline std::vector<uint16_t> decode_rgba16(const std::vector<uint8_t>& packed,
                                           uint32_t w, uint32_t h) {
    const size_t pixels = size_t(w) * h;
    const size_t count = pixels * 4;
    std::vector<uint8_t> planes(count * 2);

    DECOMPRESSOR_HANDLE dec = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &dec)) return {};
    SIZE_T got = 0;
    const BOOL ok = Decompress(dec, packed.data(), packed.size(),
                               planes.data(), planes.size(), &got);
    CloseDecompressor(dec);
    if (!ok || got != planes.size()) return {};

    std::vector<uint16_t> out(count);
    for (size_t c = 0; c < 4; c++) {
        const uint8_t* lo = planes.data() + c * pixels;
        const uint8_t* hi = lo + count;
        for (size_t y = 0; y < h; y++) {
            uint16_t* row = out.data() + y * w * 4 + c;
            const uint16_t* up = y ? row - size_t(w) * 4 : nullptr;
            uint16_t run = 0;  // sum of this row's residuals so far
            for (size_t x = 0; x < w; x++) {
                const size_t i = y * w + x;
                const uint32_t z = lo[i] | (uint32_t(hi[i]) << 8);
                run = uint16_t(run + ((z >> 1) ^ (0u - (z & 1))));
                row[x * 4] = uint16_t(run + (up ? up[x * 4] : 0));
            }
        }
    }
    return out;
}

}  // namespace bezel
