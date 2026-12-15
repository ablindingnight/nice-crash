// Reads a .zip held in memory (stored and deflated files, no zip64, no encryption): enough for our own release packages,
// so an update needs no other program to unpack. Every length in the file is checked against what is really there.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace unzip {

struct Entry {
    std::string name;  // as in the zip, with forward slashes; a folder ends in one
    uint32_t crc = 0, packed = 0, size = 0, offset = 0;
    int method = 0;
};

inline uint32_t U16(const uint8_t* p) { return p[0] | p[1] << 8; }
inline uint32_t U32(const uint8_t* p) { return U16(p) | U16(p + 2) << 16; }

inline uint32_t Crc32(const uint8_t* p, size_t n) {
    static const std::vector<uint32_t> t = [] {
        std::vector<uint32_t> v(256);
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            v[i] = c;
        }
        return v;
    }();
    uint32_t c = ~0u;
    while (n--) c = t[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}

// The list of files; false if this isn't a whole zip.
inline bool List(const std::vector<uint8_t>& z, std::vector<Entry>& out) {
    out.clear();
    if (z.size() < 22) return false;
    size_t e = z.size() - 22;
    const size_t stop = e > 65535 ? e - 65535 : 0;
    while (U32(&z[e]) != 0x06054B50) {
        if (e == stop) return false;
        e--;
    }
    const size_t n = U16(&z[e + 10]);
    size_t p = U32(&z[e + 16]);
    for (size_t i = 0; i < n; i++) {
        if (p + 46 > z.size() || U32(&z[p]) != 0x02014B50) return false;
        const size_t nameLen = U16(&z[p + 28]), skip = U16(&z[p + 30]) + U16(&z[p + 32]);
        if (p + 46 + nameLen > z.size() || (U16(&z[p + 8]) & 1)) return false;
        Entry x;
        x.method = (int)U16(&z[p + 10]);
        x.crc = U32(&z[p + 16]);
        x.packed = U32(&z[p + 20]);
        x.size = U32(&z[p + 24]);
        x.offset = U32(&z[p + 42]);
        x.name.assign((const char*)&z[p + 46], nameLen);
        out.push_back(x);
        p += 46 + nameLen + skip;
    }
    return n != 0;
}

// RFC 1951. `out` has its final size already; false unless exactly that much comes out.
class Inflater {
    const uint8_t *in_, *end_;
    uint32_t bits_ = 0;
    int have_ = 0;
    bool bad_ = false;

    struct Codes { uint16_t count[16], symbol[288]; };

    uint32_t Bits(int n) {
        while (have_ < n) {
            if (in_ == end_) { bad_ = true; return 0; }
            bits_ |= (uint32_t)*in_++ << have_;
            have_ += 8;
        }
        const uint32_t v = bits_ & ((1u << n) - 1);
        bits_ >>= n;
        have_ -= n;
        return v;
    }
    static bool Build(Codes& c, const uint8_t* len, int n) {
        memset(c.count, 0, sizeof c.count);
        for (int i = 0; i < n; i++) c.count[len[i]]++;
        c.count[0] = 0;
        int left = 1;
        for (int l = 1; l < 16; l++) {
            left = left * 2 - c.count[l];
            if (left < 0) return false;
        }
        uint16_t at[16] = {};
        for (int l = 1; l < 15; l++) at[l + 1] = at[l] + c.count[l];
        for (int i = 0; i < n; i++)
            if (len[i]) c.symbol[at[len[i]]++] = (uint16_t)i;
        return true;
    }
    int Symbol(const Codes& c) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= (int)Bits(1);
            if (bad_) return -1;
            const int count = c.count[l];
            if (code - count < first) return c.symbol[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

public:
    Inflater(const uint8_t* in, size_t n) : in_(in), end_(in + n) {}

    bool Run(std::vector<uint8_t>& out) {
        static const uint16_t lenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                             67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t lenBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t distBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                              1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t distBits[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        size_t at = 0;
        for (bool last = false; !last;) {
            last = Bits(1) != 0;
            const uint32_t type = Bits(2);
            if (bad_ || type == 3) return false;
            if (type == 0) {
                bits_ = 0;
                have_ = 0;
                if (end_ - in_ < 4) return false;
                const size_t n = U16(in_);
                if (n != (~U16(in_ + 2) & 0xFFFF)) return false;
                in_ += 4;
                if ((size_t)(end_ - in_) < n || out.size() - at < n) return false;
                if (n) memcpy(&out[at], in_, n);
                in_ += n;
                at += n;
                continue;
            }
            uint8_t len[320] = {};
            int nl = 288, nd = 30;
            if (type == 1) {
                for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                for (int i = 0; i < 30; i++) len[288 + i] = 5;
            } else {
                static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                nl = (int)Bits(5) + 257;
                nd = (int)Bits(5) + 1;
                const int nc = (int)Bits(4) + 4;
                if (nl > 286 || nd > 30) return false;
                uint8_t cl[19] = {};
                for (int i = 0; i < nc; i++) cl[order[i]] = (uint8_t)Bits(3);
                Codes c;
                if (bad_ || !Build(c, cl, 19)) return false;
                for (int i = 0; i < nl + nd;) {
                    const int s = Symbol(c);
                    if (s < 0) return false;
                    if (s < 16) { len[i++] = (uint8_t)s; continue; }
                    if (s == 16 && !i) return false;
                    const uint8_t v = s == 16 ? len[i - 1] : 0;
                    int rep = s == 16 ? 3 + (int)Bits(2) : s == 17 ? 3 + (int)Bits(3) : 11 + (int)Bits(7);
                    if (bad_ || i + rep > nl + nd) return false;
                    while (rep--) len[i++] = v;
                }
            }
            Codes lit, dist;
            if (!Build(lit, len, nl) || !Build(dist, len + nl, nd)) return false;
            for (;;) {
                int s = Symbol(lit);
                if (s < 0) return false;
                if (s == 256) break;
                if (s < 256) {
                    if (at == out.size()) return false;
                    out[at++] = (uint8_t)s;
                    continue;
                }
                s -= 257;
                if (s >= 29) return false;
                const size_t n = lenBase[s] + Bits(lenBits[s]);
                const int ds = Symbol(dist);
                if (ds < 0 || ds >= 30) return false;
                const size_t d = distBase[ds] + Bits(distBits[ds]);
                if (bad_ || d > at || out.size() - at < n) return false;
                for (size_t i = 0; i < n; i++, at++) out[at] = out[at - d];
            }
        }
        return at == out.size();
    }
};

// One file's contents, checked against its checksum.
inline bool Extract(const std::vector<uint8_t>& z, const Entry& e, std::vector<uint8_t>& out) {
    if ((size_t)e.offset + 30 > z.size() || U32(&z[e.offset]) != 0x04034B50) return false;
    const size_t at = (size_t)e.offset + 30 + U16(&z[e.offset + 26]) + U16(&z[e.offset + 28]);
    if (at > z.size() || z.size() - at < e.packed) return false;
    out.assign(e.size, 0);
    if (e.method == 0) {
        if (e.packed != e.size) return false;
        if (e.size) memcpy(out.data(), z.data() + at, e.size);
    } else if (e.method != 8 || !Inflater(z.data() + at, e.packed).Run(out)) {
        return false;
    }
    return Crc32(out.data(), out.size()) == e.crc;
}

}  // namespace unzip
