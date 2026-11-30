// QOI ("Quite OK Image") lossless compression, after the public spec at qoiformat.org.
// Typical UI screenshots shrink 5-20x, and it is far faster than PNG, which matters on low-end
// CPUs. No header is written: the caller keeps width and height. Channels are taken as stored
// (BGRA here); encode and decode use the same order.
#include "genie.h"

namespace {
struct Px { uint8_t c0, c1, c2, a; };
inline int Hash(Px p) { return (p.c0 * 3 + p.c1 * 5 + p.c2 * 7 + p.a * 11) % 64; }
enum : uint8_t { OP_INDEX = 0x00, OP_DIFF = 0x40, OP_LUMA = 0x80, OP_RUN = 0xc0, OP_RGB = 0xfe, OP_RGBA = 0xff };
} // namespace

std::vector<uint8_t> QoiEncode(const uint8_t* bgra, int w, int h) {
    std::vector<uint8_t> out;
    out.reserve((size_t)w * h); // usually plenty; grows if needed
    Px index[64] = {};
    Px prev{0, 0, 0, 255};
    int run = 0;
    const size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; i++) {
        const uint8_t* s = bgra + i * 4;
        Px px{s[0], s[1], s[2], s[3]};
        if (px.c0 == prev.c0 && px.c1 == prev.c1 && px.c2 == prev.c2 && px.a == prev.a) {
            if (++run == 62 || i == n - 1) { out.push_back(OP_RUN | (run - 1)); run = 0; }
            continue;
        }
        if (run > 0) { out.push_back(OP_RUN | (run - 1)); run = 0; }
        int hp = Hash(px);
        Px& slot = index[hp];
        if (slot.c0 == px.c0 && slot.c1 == px.c1 && slot.c2 == px.c2 && slot.a == px.a) {
            out.push_back(OP_INDEX | hp);
        } else {
            slot = px;
            if (px.a == prev.a) {
                int8_t d0 = (int8_t)(px.c0 - prev.c0), d1 = (int8_t)(px.c1 - prev.c1), d2 = (int8_t)(px.c2 - prev.c2);
                int8_t d0g = (int8_t)(d0 - d1), d2g = (int8_t)(d2 - d1);
                if (d0 > -3 && d0 < 2 && d1 > -3 && d1 < 2 && d2 > -3 && d2 < 2) {
                    out.push_back(OP_DIFF | (uint8_t)((d0 + 2) << 4) | (uint8_t)((d1 + 2) << 2) | (uint8_t)(d2 + 2));
                } else if (d0g > -9 && d0g < 8 && d1 > -33 && d1 < 32 && d2g > -9 && d2g < 8) {
                    out.push_back(OP_LUMA | (uint8_t)(d1 + 32));
                    out.push_back((uint8_t)((d0g + 8) << 4) | (uint8_t)(d2g + 8));
                } else {
                    out.push_back(OP_RGB);
                    out.push_back(px.c0); out.push_back(px.c1); out.push_back(px.c2);
                }
            } else {
                out.push_back(OP_RGBA);
                out.push_back(px.c0); out.push_back(px.c1); out.push_back(px.c2); out.push_back(px.a);
            }
        }
        prev = px;
    }
    out.shrink_to_fit();
    return out;
}

bool QoiDecode(const std::vector<uint8_t>& data, int w, int h, std::vector<uint8_t>& bgra) {
    const size_t n = (size_t)w * h;
    bgra.resize(n * 4);
    Px index[64] = {};
    Px px{0, 0, 0, 255};
    size_t p = 0, size = data.size();
    int run = 0;
    for (size_t i = 0; i < n; i++) {
        if (run > 0) run--;
        else if (p < size) {
            uint8_t b1 = data[p++];
            if (b1 == OP_RGB) {
                if (p + 3 > size) return false;
                px.c0 = data[p++]; px.c1 = data[p++]; px.c2 = data[p++];
            } else if (b1 == OP_RGBA) {
                if (p + 4 > size) return false;
                px.c0 = data[p++]; px.c1 = data[p++]; px.c2 = data[p++]; px.a = data[p++];
            } else if ((b1 & 0xc0) == OP_INDEX) {
                px = index[b1];
            } else if ((b1 & 0xc0) == OP_DIFF) {
                px.c0 += ((b1 >> 4) & 3) - 2; px.c1 += ((b1 >> 2) & 3) - 2; px.c2 += (b1 & 3) - 2;
            } else if ((b1 & 0xc0) == OP_LUMA) {
                if (p >= size) return false;
                uint8_t b2 = data[p++];
                int dg = (b1 & 0x3f) - 32;
                px.c0 += dg - 8 + ((b2 >> 4) & 0x0f); px.c1 += dg; px.c2 += dg - 8 + (b2 & 0x0f);
            } else { // OP_RUN
                run = b1 & 0x3f;
            }
            index[Hash(px)] = px;
        } else return false;
        uint8_t* d = bgra.data() + i * 4;
        d[0] = px.c0; d[1] = px.c1; d[2] = px.c2; d[3] = px.a;
    }
    return true;
}
