#include "p3fes/video/mpeg_video.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace p3fes::video {

namespace {

// ---------------------------------------------------------------------------------------------
// Bit reading
// ---------------------------------------------------------------------------------------------

struct BitReader {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0; // bytes
    std::size_t bit = 0;

    std::uint32_t peek(int n) const
    {
        // Up to 32 bits; bits past the end read as zero.
        std::uint64_t v = 0;
        const std::size_t byte = bit >> 3;
        for (int i = 0; i < 5; ++i) {
            v <<= 8;
            if (byte + i < size) v |= data[byte + i];
        }
        const int shift = 40 - static_cast<int>(bit & 7) - n;
        return static_cast<std::uint32_t>((v >> shift) & ((n == 32) ? 0xFFFFFFFFull : ((1ull << n) - 1)));
    }
    std::uint32_t read(int n)
    {
        const std::uint32_t v = peek(n);
        bit += static_cast<std::size_t>(n);
        return v;
    }
    void skip(int n) { bit += static_cast<std::size_t>(n); }
    [[nodiscard]] std::size_t bitsLeft() const { return bit >= size * 8 ? 0 : size * 8 - bit; }
    [[nodiscard]] bool overrun() const { return bit > size * 8; }
};

// ---------------------------------------------------------------------------------------------
// Variable-length code tables (ISO/IEC 11172-2 Annex B, ISO/IEC 13818-2 Annex B)
// ---------------------------------------------------------------------------------------------

struct VlcEntry {
    std::int32_t value = 0;
    std::uint8_t length = 0; // 0: invalid code
};

struct VlcCode {
    const char* bits;
    std::int32_t value;
};

class Vlc {
public:
    Vlc(int maxBits, std::initializer_list<VlcCode> codes) : maxBits_(maxBits), table_(std::size_t{1} << maxBits)
    {
        for (const auto& c : codes) {
            std::uint32_t code = 0;
            int len = 0;
            for (const char* p = c.bits; *p; ++p) {
                if (*p == ' ') continue;
                code = (code << 1) | static_cast<std::uint32_t>(*p == '1');
                ++len;
            }
            const std::uint32_t first = code << (maxBits_ - len);
            const std::uint32_t count = 1u << (maxBits_ - len);
            for (std::uint32_t i = 0; i < count; ++i) {
                VlcEntry& e = table_[first + i];
                if (e.length != 0) conflicts_ = true; // not prefix-free: a table error
                e.value = c.value;
                e.length = static_cast<std::uint8_t>(len);
            }
        }
    }
    // Returns false for an invalid code.
    bool decode(BitReader& br, std::int32_t& value) const
    {
        const VlcEntry& e = table_[br.peek(maxBits_)];
        if (e.length == 0) return false;
        br.skip(e.length);
        value = e.value;
        return true;
    }
    [[nodiscard]] bool conflicts() const { return conflicts_; }

private:
    int maxBits_;
    std::vector<VlcEntry> table_;
    bool conflicts_ = false;
};

constexpr std::int32_t kStuffing = 1000, kEscape = 1001;

const Vlc& addressIncrement()
{
    static const Vlc t(11, {
        {"1", 1}, {"011", 2}, {"010", 3}, {"0011", 4}, {"0010", 5}, {"00011", 6}, {"00010", 7},
        {"0000111", 8}, {"0000110", 9}, {"00001011", 10}, {"00001010", 11}, {"00001001", 12},
        {"00001000", 13}, {"00000111", 14}, {"00000110", 15}, {"0000010111", 16}, {"0000010110", 17},
        {"0000010101", 18}, {"0000010100", 19}, {"0000010011", 20}, {"0000010010", 21},
        {"00000100011", 22}, {"00000100010", 23}, {"00000100001", 24}, {"00000100000", 25},
        {"00000011111", 26}, {"00000011110", 27}, {"00000011101", 28}, {"00000011100", 29},
        {"00000011011", 30}, {"00000011010", 31}, {"00000011001", 32}, {"00000011000", 33},
        {"00000001111", kStuffing}, {"00000001000", kEscape},
    });
    return t;
}

// Macroblock type flags.
constexpr int kQuant = 1, kForward = 2, kBackward = 4, kPattern = 8, kIntra = 16;

const Vlc& typeI()
{
    static const Vlc t(2, {{"1", kIntra}, {"01", kIntra | kQuant}});
    return t;
}
const Vlc& typeP()
{
    static const Vlc t(6, {
        {"1", kForward | kPattern}, {"01", kPattern}, {"001", kForward}, {"00011", kIntra},
        {"00010", kQuant | kForward | kPattern}, {"00001", kQuant | kPattern}, {"000001", kQuant | kIntra},
    });
    return t;
}
const Vlc& typeB()
{
    static const Vlc t(6, {
        {"10", kForward | kBackward}, {"11", kForward | kBackward | kPattern}, {"010", kBackward},
        {"011", kBackward | kPattern}, {"0010", kForward}, {"0011", kForward | kPattern}, {"00011", kIntra},
        {"00010", kQuant | kForward | kBackward | kPattern}, {"000011", kQuant | kForward | kPattern},
        {"000010", kQuant | kBackward | kPattern}, {"000001", kQuant | kIntra},
    });
    return t;
}

const Vlc& codedBlockPattern()
{
    static const Vlc t(9, {
        {"111", 60}, {"1101", 4}, {"1100", 8}, {"1011", 16}, {"1010", 32}, {"10011", 12}, {"10010", 48},
        {"10001", 20}, {"10000", 40}, {"01111", 28}, {"01110", 44}, {"01101", 52}, {"01100", 56},
        {"01011", 1}, {"01010", 61}, {"01001", 2}, {"01000", 62}, {"001111", 24}, {"001110", 36},
        {"001101", 3}, {"001100", 63}, {"0010111", 5}, {"0010110", 9}, {"0010101", 17}, {"0010100", 33},
        {"0010011", 6}, {"0010010", 10}, {"0010001", 18}, {"0010000", 34}, {"00011111", 7}, {"00011110", 11},
        {"00011101", 19}, {"00011100", 35}, {"00011011", 13}, {"00011010", 49}, {"00011001", 21},
        {"00011000", 41}, {"00010111", 14}, {"00010110", 50}, {"00010101", 22}, {"00010100", 42},
        {"00010011", 15}, {"00010010", 51}, {"00010001", 23}, {"00010000", 43}, {"00001111", 25},
        {"00001110", 37}, {"00001101", 26}, {"00001100", 38}, {"00001011", 29}, {"00001010", 45},
        {"00001001", 53}, {"00001000", 57}, {"00000111", 30}, {"00000110", 46}, {"00000101", 54},
        {"00000100", 58}, {"000000111", 31}, {"000000110", 47}, {"000000101", 55}, {"000000100", 59},
        {"000000011", 27}, {"000000010", 39}, {"000000001", 0},
    });
    return t;
}

const Vlc& motionCode()
{
    static const Vlc t(11, {
        {"00000011001", -16}, {"00000011011", -15}, {"00000011101", -14}, {"00000011111", -13},
        {"00000100001", -12}, {"00000100011", -11}, {"0000010011", -10}, {"0000010101", -9},
        {"0000010111", -8}, {"00000111", -7}, {"00001001", -6}, {"00001011", -5}, {"0000111", -4},
        {"00011", -3}, {"0011", -2}, {"011", -1}, {"1", 0}, {"010", 1}, {"0010", 2}, {"00010", 3},
        {"0000110", 4}, {"00001010", 5}, {"00001000", 6}, {"00000110", 7}, {"0000010110", 8},
        {"0000010100", 9}, {"0000010010", 10}, {"00000100010", 11}, {"00000100000", 12},
        {"00000011110", 13}, {"00000011100", 14}, {"00000011010", 15}, {"00000011000", 16},
    });
    return t;
}

const Vlc& dcSizeLuma()
{
    static const Vlc t(9, {
        {"100", 0}, {"00", 1}, {"01", 2}, {"101", 3}, {"110", 4}, {"1110", 5}, {"11110", 6}, {"111110", 7},
        {"1111110", 8}, {"11111110", 9}, {"111111110", 10}, {"111111111", 11},
    });
    return t;
}
const Vlc& dcSizeChroma()
{
    static const Vlc t(10, {
        {"00", 0}, {"01", 1}, {"10", 2}, {"110", 3}, {"1110", 4}, {"11110", 5}, {"111110", 6}, {"1111110", 7},
        {"11111110", 8}, {"111111110", 9}, {"1111111110", 10}, {"1111111111", 11},
    });
    return t;
}

constexpr std::int32_t kEob = -1, kDctEscape = -2;
constexpr std::int32_t rl(int run, int level) { return (run << 8) | level; }

// Table B.14 (dct_coeff_first/next); codes without the sign bit. "1" for run 0 level 1 as the
// first coefficient of a non-intra block is handled by the caller.
const Vlc& dctTableZero()
{
    static const Vlc t(16, {
        {"10", kEob}, {"11", rl(0, 1)}, {"011", rl(1, 1)}, {"0100", rl(0, 2)}, {"0101", rl(2, 1)},
        {"00101", rl(0, 3)}, {"00111", rl(3, 1)}, {"00110", rl(4, 1)}, {"000110", rl(1, 2)},
        {"000111", rl(5, 1)}, {"000101", rl(6, 1)}, {"000100", rl(7, 1)}, {"0000110", rl(0, 4)},
        {"0000100", rl(2, 2)}, {"0000111", rl(8, 1)}, {"0000101", rl(9, 1)}, {"000001", kDctEscape},
        {"00100110", rl(0, 5)}, {"00100001", rl(0, 6)}, {"00100101", rl(1, 3)}, {"00100100", rl(3, 2)},
        {"00100111", rl(10, 1)}, {"00100011", rl(11, 1)}, {"00100010", rl(12, 1)}, {"00100000", rl(13, 1)},
        {"0000001010", rl(0, 7)}, {"0000001100", rl(1, 4)}, {"0000001011", rl(2, 3)}, {"0000001111", rl(4, 2)},
        {"0000001001", rl(5, 2)}, {"0000001110", rl(14, 1)}, {"0000001101", rl(15, 1)}, {"0000001000", rl(16, 1)},
        {"000000011101", rl(0, 8)}, {"000000011000", rl(0, 9)}, {"000000010011", rl(0, 10)},
        {"000000010000", rl(0, 11)}, {"000000011011", rl(1, 5)}, {"000000010100", rl(2, 4)},
        {"000000011100", rl(3, 3)}, {"000000010010", rl(4, 3)}, {"000000011110", rl(6, 2)},
        {"000000010101", rl(7, 2)}, {"000000010001", rl(8, 2)}, {"000000011111", rl(17, 1)},
        {"000000011010", rl(18, 1)}, {"000000011001", rl(19, 1)}, {"000000010111", rl(20, 1)},
        {"000000010110", rl(21, 1)}, {"0000000011010", rl(0, 12)}, {"0000000011001", rl(0, 13)},
        {"0000000011000", rl(0, 14)}, {"0000000010111", rl(0, 15)}, {"0000000010110", rl(1, 6)},
        {"0000000010101", rl(1, 7)}, {"0000000010100", rl(2, 5)}, {"0000000010011", rl(3, 4)},
        {"0000000010010", rl(5, 3)}, {"0000000010001", rl(9, 2)}, {"0000000010000", rl(10, 2)},
        {"0000000011111", rl(22, 1)}, {"0000000011110", rl(23, 1)}, {"0000000011101", rl(24, 1)},
        {"0000000011100", rl(25, 1)}, {"0000000011011", rl(26, 1)}, {"00000000011111", rl(0, 16)},
        {"00000000011110", rl(0, 17)}, {"00000000011101", rl(0, 18)}, {"00000000011100", rl(0, 19)},
        {"00000000011011", rl(0, 20)}, {"00000000011010", rl(0, 21)}, {"00000000011001", rl(0, 22)},
        {"00000000011000", rl(0, 23)}, {"00000000010111", rl(0, 24)}, {"00000000010110", rl(0, 25)},
        {"00000000010101", rl(0, 26)}, {"00000000010100", rl(0, 27)}, {"00000000010011", rl(0, 28)},
        {"00000000010010", rl(0, 29)}, {"00000000010001", rl(0, 30)}, {"00000000010000", rl(0, 31)},
        {"000000000011000", rl(0, 32)}, {"000000000010111", rl(0, 33)}, {"000000000010110", rl(0, 34)},
        {"000000000010101", rl(0, 35)}, {"000000000010100", rl(0, 36)}, {"000000000010011", rl(0, 37)},
        {"000000000010010", rl(0, 38)}, {"000000000010001", rl(0, 39)}, {"000000000010000", rl(0, 40)},
        {"000000000011111", rl(1, 8)}, {"000000000011110", rl(1, 9)}, {"000000000011101", rl(1, 10)},
        {"000000000011100", rl(1, 11)}, {"000000000011011", rl(1, 12)}, {"000000000011010", rl(1, 13)},
        {"000000000011001", rl(1, 14)}, {"0000000000010011", rl(1, 15)}, {"0000000000010010", rl(1, 16)},
        {"0000000000010001", rl(1, 17)}, {"0000000000010000", rl(1, 18)}, {"0000000000010100", rl(6, 3)},
        {"0000000000011010", rl(11, 2)}, {"0000000000011001", rl(12, 2)}, {"0000000000011000", rl(13, 2)},
        {"0000000000010111", rl(14, 2)}, {"0000000000010110", rl(15, 2)}, {"0000000000010101", rl(16, 2)},
        {"0000000000011111", rl(27, 1)}, {"0000000000011110", rl(28, 1)}, {"0000000000011101", rl(29, 1)},
        {"0000000000011100", rl(30, 1)}, {"0000000000011011", rl(31, 1)},
    });
    return t;
}

// Table B.15 (intra blocks with intra_vlc_format = 1, MPEG-2 only).
const Vlc& dctTableOne()
{
    static const Vlc t(16, {
        {"0110", kEob}, {"10", rl(0, 1)}, {"010", rl(1, 1)}, {"110", rl(0, 2)}, {"00101", rl(2, 1)},
        {"0111", rl(0, 3)}, {"00111", rl(3, 1)}, {"000110", rl(4, 1)}, {"00110", rl(1, 2)},
        {"000111", rl(5, 1)}, {"0000110", rl(6, 1)}, {"0000100", rl(7, 1)}, {"11100", rl(0, 4)},
        {"0000111", rl(2, 2)}, {"0000101", rl(8, 1)}, {"1111000", rl(9, 1)}, {"000001", kDctEscape},
        {"11101", rl(0, 5)}, {"000101", rl(0, 6)}, {"1111001", rl(1, 3)}, {"00100110", rl(3, 2)},
        {"1111010", rl(10, 1)}, {"00100001", rl(11, 1)}, {"00100101", rl(12, 1)}, {"00100100", rl(13, 1)},
        {"000100", rl(0, 7)}, {"00100111", rl(1, 4)}, {"11111100", rl(2, 3)}, {"11111101", rl(4, 2)},
        {"000000100", rl(5, 2)}, {"000000101", rl(14, 1)}, {"000000111", rl(15, 1)}, {"0000001101", rl(16, 1)},
        {"1111011", rl(0, 8)}, {"1111100", rl(0, 9)}, {"00100011", rl(0, 10)}, {"00100010", rl(0, 11)},
        {"00100000", rl(1, 5)}, {"0000001100", rl(2, 4)}, {"000000011100", rl(3, 3)},
        {"000000010010", rl(4, 3)}, {"000000011110", rl(6, 2)}, {"000000010101", rl(7, 2)},
        {"000000010001", rl(8, 2)}, {"000000011111", rl(17, 1)}, {"000000011010", rl(18, 1)},
        {"000000011001", rl(19, 1)}, {"000000010111", rl(20, 1)}, {"000000010110", rl(21, 1)},
        {"11111010", rl(0, 12)}, {"11111011", rl(0, 13)}, {"11111110", rl(0, 14)}, {"11111111", rl(0, 15)},
        {"0000000010110", rl(1, 6)}, {"0000000010101", rl(1, 7)}, {"0000000010100", rl(2, 5)},
        {"0000000010011", rl(3, 4)}, {"0000000010010", rl(5, 3)}, {"0000000010001", rl(9, 2)},
        {"0000000010000", rl(10, 2)}, {"0000000011111", rl(22, 1)}, {"0000000011110", rl(23, 1)},
        {"0000000011101", rl(24, 1)}, {"0000000011100", rl(25, 1)}, {"0000000011011", rl(26, 1)},
        {"00000000011111", rl(0, 16)}, {"00000000011110", rl(0, 17)}, {"00000000011101", rl(0, 18)},
        {"00000000011100", rl(0, 19)}, {"00000000011011", rl(0, 20)}, {"00000000011010", rl(0, 21)},
        {"00000000011001", rl(0, 22)}, {"00000000011000", rl(0, 23)}, {"00000000010111", rl(0, 24)},
        {"00000000010110", rl(0, 25)}, {"00000000010101", rl(0, 26)}, {"00000000010100", rl(0, 27)},
        {"00000000010011", rl(0, 28)}, {"00000000010010", rl(0, 29)}, {"00000000010001", rl(0, 30)},
        {"00000000010000", rl(0, 31)}, {"000000000011000", rl(0, 32)}, {"000000000010111", rl(0, 33)},
        {"000000000010110", rl(0, 34)}, {"000000000010101", rl(0, 35)}, {"000000000010100", rl(0, 36)},
        {"000000000010011", rl(0, 37)}, {"000000000010010", rl(0, 38)}, {"000000000010001", rl(0, 39)},
        {"000000000010000", rl(0, 40)}, {"000000000011111", rl(1, 8)}, {"000000000011110", rl(1, 9)},
        {"000000000011101", rl(1, 10)}, {"000000000011100", rl(1, 11)}, {"000000000011011", rl(1, 12)},
        {"000000000011010", rl(1, 13)}, {"000000000011001", rl(1, 14)}, {"0000000000010011", rl(1, 15)},
        {"0000000000010010", rl(1, 16)}, {"0000000000010001", rl(1, 17)}, {"0000000000010000", rl(1, 18)},
        {"0000000000010100", rl(6, 3)}, {"0000000000011010", rl(11, 2)}, {"0000000000011001", rl(12, 2)},
        {"0000000000011000", rl(13, 2)}, {"0000000000010111", rl(14, 2)}, {"0000000000010110", rl(15, 2)},
        {"0000000000010101", rl(16, 2)}, {"0000000000011111", rl(27, 1)}, {"0000000000011110", rl(28, 1)},
        {"0000000000011101", rl(29, 1)}, {"0000000000011100", rl(30, 1)}, {"0000000000011011", rl(31, 1)},
    });
    return t;
}

constexpr std::array<std::uint8_t, 64> kZigzag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

constexpr std::array<std::uint8_t, 64> kDefaultIntra = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34,
    34, 38, 22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32,
    35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83,
};

constexpr std::array<std::uint8_t, 32> kNonLinearScale = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12, 14, 16, 18,  20,  22,
    24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112,
};

// Separable 8x8 inverse DCT in double precision (meets IEEE 1180 accuracy).
struct Idct {
    double c[8][8];
    Idct()
    {
        for (int x = 0; x < 8; ++x)
            for (int u = 0; u < 8; ++u)
                c[x][u] = (u == 0 ? std::sqrt(0.125) : 0.5) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
    }
    void run(const int in[64], int out[64]) const
    {
        double tmp[64];
        for (int v = 0; v < 8; ++v) {
            const int* row = &in[v * 8];
            if (!(row[0] | row[1] | row[2] | row[3] | row[4] | row[5] | row[6] | row[7])) {
                for (int x = 0; x < 8; ++x) tmp[v * 8 + x] = 0;
                continue;
            }
            for (int x = 0; x < 8; ++x) {
                double s = 0;
                for (int u = 0; u < 8; ++u) s += c[x][u] * row[u];
                tmp[v * 8 + x] = s;
            }
        }
        for (int x = 0; x < 8; ++x)
            for (int y = 0; y < 8; ++y) {
                double s = 0;
                for (int v = 0; v < 8; ++v) s += c[y][v] * tmp[v * 8 + x];
                out[y * 8 + x] = static_cast<int>(std::floor(s + 0.5));
            }
    }
};

const Idct& idct()
{
    static const Idct i;
    return i;
}

std::uint8_t clamp8(int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

struct PictureParams {
    int type = 0; // 1 I, 2 P, 3 B
    int temporalReference = 0;
    bool fullPelForward = false, fullPelBackward = false;
    int fCode[2][2] = {{1, 1}, {1, 1}}; // [forward/backward][horizontal/vertical]
    int intraDcPrecision = 0;
    int pictureStructure = 3;
    bool framePredFrameDct = true;
    bool concealmentVectors = false;
    bool qScaleType = false;
    bool intraVlcFormat = false;
    bool alternateScan = false;
};

} // namespace

// ---------------------------------------------------------------------------------------------
// Slice and macroblock decoding
// ---------------------------------------------------------------------------------------------

struct MpegVideoDecoder::State {
    const MpegVideoDecoder& dec;
    const PictureParams& pp;
    Picture& cur;
    const Picture* fwdRef;
    const Picture* bwdRef;
    bool mpeg2;
    int mbWidth, mbHeight;
    std::string error;

    int qscaleCode = 1;
    int dcPred[3] = {0, 0, 0};
    int pmv[2][2] = {{0, 0}, {0, 0}}; // [forward/backward][x/y], in the units the stream codes
    // The previous macroblock, for skipped macroblocks in B pictures.
    int prevFlags = 0;
    int prevMv[2][2] = {{0, 0}, {0, 0}}; // half-pel vectors used for prediction

    bool failed(std::string why)
    {
        if (error.empty()) error = std::move(why);
        return false;
    }

    int quantScale() const
    {
        if (!mpeg2) return qscaleCode;
        return pp.qScaleType ? kNonLinearScale[static_cast<std::size_t>(qscaleCode)] : qscaleCode * 2;
    }

    void resetDc()
    {
        const int v = 1 << (7 + pp.intraDcPrecision);
        dcPred[0] = dcPred[1] = dcPred[2] = v;
    }
    void resetMv() { std::memset(pmv, 0, sizeof pmv); }

    // One motion vector component (7.6.3.1 / 2.4.4.2).
    bool motionComponent(BitReader& br, int s, int t, int& pred)
    {
        std::int32_t code = 0;
        if (!motionCode().decode(br, code)) return failed("bad motion_code");
        const int rSize = (mpeg2 ? pp.fCode[s][t] : pp.fCode[s][0]) - 1;
        const int f = 1 << rSize;
        int residual = 0;
        if (f != 1 && code != 0) residual = static_cast<int>(br.read(rSize));
        int delta = 0;
        if (code != 0) {
            delta = ((std::abs(code) - 1) * f) + residual + 1;
            if (code < 0) delta = -delta;
        }
        const int low = -16 * f, high = 16 * f - 1, range = 32 * f;
        int v = pred + delta;
        if (v < low) v += range;
        if (v > high) v -= range;
        pred = v;
        return true;
    }
    bool motionVector(BitReader& br, int s)
    {
        if (!motionComponent(br, s, 0, pmv[s][0])) return false;
        if (!motionComponent(br, s, 1, pmv[s][1])) return false;
        return true;
    }
    // Half-pel vector for prediction from the predictor.
    void halfPel(int s, int out[2]) const
    {
        const bool full = !mpeg2 && (s == 0 ? pp.fullPelForward : pp.fullPelBackward);
        out[0] = full ? pmv[s][0] * 2 : pmv[s][0];
        out[1] = full ? pmv[s][1] * 2 : pmv[s][1];
    }

    static void predictBlock(const std::vector<std::uint8_t>& ref, int stride, int planeH, int x, int y, int w,
                             int h, int mvx, int mvy, std::uint8_t* dst, int dstStride, bool average)
    {
        const int ix = x + (mvx >> 1), iy = y + (mvy >> 1);
        const bool hx = (mvx & 1) != 0, hy = (mvy & 1) != 0;
        if (ix >= 0 && iy >= 0 && ix + w + 1 <= stride && iy + h + 1 <= planeH) { // inside the plane
            const std::uint8_t* s = &ref[static_cast<std::size_t>(iy) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(ix)];
            for (int j = 0; j < h; ++j, s += stride) {
                std::uint8_t* d = dst + j * dstStride;
                for (int i = 0; i < w; ++i) {
                    int v;
                    if (!hx && !hy) v = s[i];
                    else if (hx && !hy) v = (s[i] + s[i + 1] + 1) >> 1;
                    else if (!hx && hy) v = (s[i] + s[i + stride] + 1) >> 1;
                    else v = (s[i] + s[i + 1] + s[i + stride] + s[i + stride + 1] + 2) >> 2;
                    d[i] = average ? static_cast<std::uint8_t>((d[i] + v + 1) >> 1) : static_cast<std::uint8_t>(v);
                }
            }
            return;
        }
        auto at = [&](int px, int py) -> int {
            px = std::clamp(px, 0, stride - 1);
            py = std::clamp(py, 0, planeH - 1);
            return ref[static_cast<std::size_t>(py) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(px)];
        };
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) {
                const int px = ix + i, py = iy + j;
                int v;
                if (!hx && !hy) v = at(px, py);
                else if (hx && !hy) v = (at(px, py) + at(px + 1, py) + 1) >> 1;
                else if (!hx && hy) v = (at(px, py) + at(px, py + 1) + 1) >> 1;
                else v = (at(px, py) + at(px + 1, py) + at(px, py + 1) + at(px + 1, py + 1) + 2) >> 2;
                std::uint8_t& d = dst[j * dstStride + i];
                d = average ? static_cast<std::uint8_t>((d + v + 1) >> 1) : static_cast<std::uint8_t>(v);
            }
    }

    // Motion-compensated prediction of the macroblock at (mbx, mby) into the current picture.
    void predict(int mbx, int mby, int flags, const int mvF[2], const int mvB[2])
    {
        const int w = cur.width, h = cur.height, cw = w / 2, ch = h / 2;
        std::uint8_t* y = &cur.y[static_cast<std::size_t>(mby * 16 * w + mbx * 16)];
        std::uint8_t* cb = &cur.cb[static_cast<std::size_t>(mby * 8 * cw + mbx * 8)];
        std::uint8_t* cr = &cur.cr[static_cast<std::size_t>(mby * 8 * cw + mbx * 8)];
        bool any = false;
        auto one = [&](const Picture* ref, const int mv[2]) {
            if (!ref) return;
            predictBlock(ref->y, w, h, mbx * 16, mby * 16, 16, 16, mv[0], mv[1], y, w, any);
            const int cx = mv[0] / 2, cy = mv[1] / 2; // truncation toward zero
            predictBlock(ref->cb, cw, ch, mbx * 8, mby * 8, 8, 8, cx, cy, cb, cw, any);
            predictBlock(ref->cr, cw, ch, mbx * 8, mby * 8, 8, 8, cx, cy, cr, cw, any);
            any = true;
        };
        if (flags & kForward) one(fwdRef, mvF);
        if (flags & kBackward) one(bwdRef, mvB);
        if (!any) { // P picture "No MC": zero vector from the forward reference
            static const int zero[2] = {0, 0};
            one(fwdRef, zero);
        }
    }

    static bool dcOnly(const int coef[64])
    {
        for (int k = 1; k < 64; ++k)
            if (coef[k] != 0) return false;
        return true;
    }

    bool block(BitReader& br, int index, bool intra, int coef[64])
    {
        std::fill(coef, coef + 64, 0);
        const int qs = quantScale();
        int i = 0;
        int sum = 0;
        if (intra) {
            const int cc = index < 4 ? 0 : (index == 4 ? 1 : 2);
            std::int32_t size = 0;
            if (!(cc == 0 ? dcSizeLuma() : dcSizeChroma()).decode(br, size)) return failed("bad dc size");
            int diff = 0;
            if (size > 0) {
                diff = static_cast<int>(br.read(static_cast<int>(size)));
                if ((diff & (1 << (size - 1))) == 0) diff = diff - (1 << size) + 1;
            }
            dcPred[cc] += diff;
            const int mult = mpeg2 ? (8 >> pp.intraDcPrecision) : 8;
            coef[0] = dcPred[cc] * mult;
            sum = coef[0];
            i = 1;
        }
        const Vlc& table = (intra && pp.intraVlcFormat) ? dctTableOne() : dctTableZero();
        const std::array<std::uint8_t, 64>& w = intra ? dec.intraQ_ : dec.nonIntraQ_;
        for (;;) {
            int run = 0, level = 0;
            if (!intra && i == 0 && br.peek(1) == 1) {
                br.skip(1);
                level = br.read(1) ? -1 : 1;
            } else {
                std::int32_t v = 0;
                if (!table.decode(br, v)) return failed("bad dct coefficient code");
                if (v == kEob) break;
                if (v == kDctEscape) {
                    run = static_cast<int>(br.read(6));
                    if (mpeg2) {
                        level = static_cast<int>(br.read(12));
                        if (level & 0x800) level -= 0x1000;
                        if (level == 0 || level == -2048) return failed("forbidden escape level");
                    } else {
                        level = static_cast<int>(br.read(8));
                        if (level == 0) level = static_cast<int>(br.read(8));
                        else if (level == 128) level = static_cast<int>(br.read(8)) - 256;
                        else if (level > 128) level -= 256;
                    }
                } else {
                    run = v >> 8;
                    level = v & 0xFF;
                    if (br.read(1)) level = -level;
                }
            }
            i += run;
            if (i > 63) return failed("coefficient index past 63");
            const int k = kZigzag[static_cast<std::size_t>(i)];
            int val;
            if (mpeg2) {
                val = intra ? (2 * level * w[static_cast<std::size_t>(k)] * qs) / 32
                            : ((2 * level + (level > 0 ? 1 : -1)) * w[static_cast<std::size_t>(k)] * qs) / 32;
            } else {
                val = intra ? (2 * level * qs * w[static_cast<std::size_t>(k)]) / 16
                            : ((2 * level + (level > 0 ? 1 : -1)) * qs * w[static_cast<std::size_t>(k)]) / 16;
                if ((val & 1) == 0 && val != 0) val -= (val > 0 ? 1 : -1); // oddification
            }
            val = std::clamp(val, -2048, 2047);
            coef[k] = val;
            sum += val;
            ++i;
        }
        if (mpeg2 && (sum & 1) == 0) coef[63] ^= 1; // mismatch control
        return true;
    }

    void put(int mbx, int mby, int index, const int pixels[64], bool add)
    {
        std::uint8_t* dst;
        int stride;
        if (index < 4) {
            stride = cur.width;
            dst = &cur.y[static_cast<std::size_t>((mby * 16 + (index >> 1) * 8) * stride + mbx * 16 + (index & 1) * 8)];
        } else {
            stride = cur.width / 2;
            auto& plane = index == 4 ? cur.cb : cur.cr;
            dst = &plane[static_cast<std::size_t>(mby * 8 * stride + mbx * 8)];
        }
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i) {
                std::uint8_t& d = dst[j * stride + i];
                d = clamp8((add ? d : 0) + pixels[j * 8 + i]);
            }
    }

    bool macroblock(BitReader& br, int address)
    {
        const int mbx = address % mbWidth, mby = address / mbWidth;
        if (mby >= mbHeight) return failed("macroblock address past the picture");
        std::int32_t flags = 0;
        const Vlc& types = pp.type == 1 ? typeI() : (pp.type == 2 ? typeP() : typeB());
        if (!types.decode(br, flags)) return failed("bad macroblock_type");
        if (mpeg2 && !pp.framePredFrameDct) return failed("frame_pred_frame_dct = 0 is not supported");
        if (flags & kQuant) qscaleCode = static_cast<int>(br.read(5));
        const bool intra = (flags & kIntra) != 0;
        if (intra) {
            if (mpeg2 && pp.concealmentVectors) {
                if (!motionVector(br, 0)) return false;
                br.skip(1); // marker
            } else {
                resetMv();
            }
        } else {
            resetDc();
            if (flags & kForward) {
                if (!motionVector(br, 0)) return false;
            } else if (pp.type == 2) {
                resetMv();
            }
            if (flags & kBackward) {
                if (!motionVector(br, 1)) return false;
            }
        }
        int cbp = intra ? 63 : 0;
        if (flags & kPattern) {
            std::int32_t v = 0;
            if (!codedBlockPattern().decode(br, v)) return failed("bad coded_block_pattern");
            cbp = v;
        }
        int mvF[2] = {0, 0}, mvB[2] = {0, 0};
        if (!intra) {
            halfPel(0, mvF);
            halfPel(1, mvB);
            predict(mbx, mby, flags, mvF, mvB);
        }
        prevFlags = flags;
        std::memcpy(prevMv[0], mvF, sizeof mvF);
        std::memcpy(prevMv[1], mvB, sizeof mvB);
        int coef[64], pixels[64];
        for (int b = 0; b < 6; ++b) {
            if (!(cbp & (32 >> b))) continue;
            if (!block(br, b, intra, coef)) return false;
            if (dcOnly(coef)) // the transform of a lone DC term is flat: (F[0][0] / 8), rounded
                std::fill(pixels, pixels + 64, static_cast<int>(std::floor(coef[0] / 8.0 + 0.5)));
            else
                idct().run(coef, pixels);
            put(mbx, mby, b, pixels, !intra);
        }
        if (br.overrun()) return failed("macroblock runs past the slice");
        return true;
    }

    void skipped(int address)
    {
        const int mbx = address % mbWidth, mby = address / mbWidth;
        if (mby >= mbHeight) return;
        resetDc();
        if (pp.type == 2) {
            resetMv();
            const int zero[2] = {0, 0};
            predict(mbx, mby, kForward, zero, zero);
        } else if (pp.type == 3) {
            predict(mbx, mby, prevFlags & (kForward | kBackward), prevMv[0], prevMv[1]);
        }
    }

    // Returns false on a decoding error; `aligned` reports whether the slice ended on its end.
    bool slice(BitReader& br, int verticalPosition, bool& clean)
    {
        qscaleCode = static_cast<int>(br.read(5));
        while (br.read(1)) br.skip(8); // MPEG-2 intra_slice fields and extra_information_slice
        resetDc();
        resetMv();
        prevFlags = 0;
        int address = (verticalPosition - 1) * mbWidth - 1;
        bool first = true;
        for (;;) {
            if (br.peek(23) == 0) break; // bits past the end read as zero
            int increment = 0;
            for (;;) {
                std::int32_t v = 0;
                if (!addressIncrement().decode(br, v)) return failed("bad macroblock_address_increment");
                if (v == kStuffing) continue;
                if (v == kEscape) {
                    increment += 33;
                    continue;
                }
                increment += v;
                break;
            }
            if (!first)
                for (int k = 1; k < increment; ++k) skipped(address + k);
            address += increment;
            first = false;
            if (!macroblock(br, address)) return false;
        }
        // The rest up to the next start code must be zero stuffing.
        clean = true;
        while (br.bitsLeft() > 0) {
            const int n = static_cast<int>(std::min<std::size_t>(br.bitsLeft(), 32));
            if (br.read(n) != 0) {
                clean = false;
                break;
            }
        }
        return true;
    }
};

// ---------------------------------------------------------------------------------------------
// Stream structure
// ---------------------------------------------------------------------------------------------

MpegVideoDecoder::MpegVideoDecoder()
{
    intraQ_ = kDefaultIntra;
    nonIntraQ_.fill(16);
    (void)addressIncrement();
}

bool MpegVideoDecoder::fail(std::string why)
{
    if (error_.empty()) error_ = std::move(why);
    return false;
}

void MpegVideoDecoder::feed(std::span<const std::uint8_t> bytes)
{
    buf_.insert(buf_.end(), bytes.begin(), bytes.end());
    process(false);
}

void MpegVideoDecoder::finish()
{
    process(true);
    if (error_.empty() && backward_) {
        out_.push_back(*backward_);
        backward_.reset();
    }
}

std::optional<Picture> MpegVideoDecoder::takePicture()
{
    if (out_.empty()) return std::nullopt;
    Picture p = std::move(out_.front());
    out_.pop_front();
    return p;
}

namespace {

// Next start code at or after `from`; returns the offset of its 00 00 01 or npos.
std::size_t findStart(const std::vector<std::uint8_t>& b, std::size_t from)
{
    for (std::size_t i = from; i + 3 < b.size(); ++i)
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) return i;
    return std::string::npos;
}

bool endsPicture(std::uint8_t code) { return code == 0x00 || code == 0xB3 || code == 0xB7 || code == 0xB8; }

} // namespace

void MpegVideoDecoder::process(bool final)
{
    std::size_t pos = findStart(buf_, 0);
    if (pos == std::string::npos) {
        if (final) buf_.clear();
        return;
    }
    while (error_.empty()) {
        const std::uint8_t code = buf_[pos + 3];
        // Where this unit ends: a picture runs to the next picture/GOP/sequence start code.
        std::size_t end = findStart(buf_, pos + 4);
        if (code == 0x00)
            while (end != std::string::npos && !endsPicture(buf_[end + 3])) end = findStart(buf_, end + 4);
        if (end == std::string::npos) {
            if (!final) break;
            end = buf_.size();
        }
        decodeUnit(std::span<const std::uint8_t>(buf_.data() + pos, end - pos), code);
        pos = end;
        if (pos >= buf_.size()) break;
    }
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(std::min(pos, buf_.size())));
}

void MpegVideoDecoder::decodeUnit(std::span<const std::uint8_t> unit, std::uint8_t code)
{
    BitReader br{unit.data(), unit.size(), 32};
    if (code == 0xB3) { // sequence header
        SequenceInfo s;
        s.width = static_cast<int>(br.read(12));
        s.height = static_cast<int>(br.read(12));
        br.skip(4); // aspect ratio
        s.frameRateCode = static_cast<int>(br.read(4));
        br.skip(18 + 1 + 10 + 1);
        intraQ_ = kDefaultIntra;
        nonIntraQ_.fill(16);
        if (br.read(1))
            for (int i = 0; i < 64; ++i) intraQ_[kZigzag[static_cast<std::size_t>(i)]] = static_cast<std::uint8_t>(br.read(8));
        if (br.read(1))
            for (int i = 0; i < 64; ++i)
                nonIntraQ_[kZigzag[static_cast<std::size_t>(i)]] = static_cast<std::uint8_t>(br.read(8));
        static const int num[9] = {0, 24000, 24, 25, 30000, 30, 50, 60000, 60};
        static const int den[9] = {1, 1001, 1, 1, 1001, 1, 1, 1001, 1};
        if (s.frameRateCode < 1 || s.frameRateCode > 8) {
            fail("sequence header: bad frame_rate_code");
            return;
        }
        s.fpsNumerator = num[s.frameRateCode];
        s.fpsDenominator = den[s.frameRateCode];
        if (s.width <= 0 || s.height <= 0 || s.width > 4096 || s.height > 4096) {
            fail("sequence header: bad picture size");
            return;
        }
        if (seq_) s.mpeg2 = seq_->mpeg2;
        seq_ = s;
        return;
    }
    if (code == 0xB5) { // extension outside a picture
        const int id = static_cast<int>(br.read(4));
        if (id == 1) { // sequence extension
            if (!seq_) return;
            seq_->mpeg2 = true;
            br.skip(8); // profile and level
            progressiveSequence_ = br.read(1) != 0;
            const int chroma = static_cast<int>(br.read(2));
            if (chroma != 1) fail("sequence extension: only 4:2:0 is supported");
            const int hExt = static_cast<int>(br.read(2)), vExt = static_cast<int>(br.read(2));
            seq_->width |= hExt << 12;
            seq_->height |= vExt << 12;
        } else if (id == 3) { // quant matrix extension
            if (br.read(1))
                for (int i = 0; i < 64; ++i)
                    intraQ_[kZigzag[static_cast<std::size_t>(i)]] = static_cast<std::uint8_t>(br.read(8));
            if (br.read(1))
                for (int i = 0; i < 64; ++i)
                    nonIntraQ_[kZigzag[static_cast<std::size_t>(i)]] = static_cast<std::uint8_t>(br.read(8));
        }
        return; // display and other extensions do not affect decoding
    }
    if (code == 0x00) {
        decodePicture(unit);
        return;
    }
    // GOP (0xB8), user data (0xB2), sequence end (0xB7) and stray slices need nothing.
}

void MpegVideoDecoder::decodePicture(std::span<const std::uint8_t> unit)
{
    if (!seq_) return; // pictures before the first sequence header cannot be decoded
    BitReader br{unit.data(), unit.size(), 32};
    PictureParams pp;
    pp.temporalReference = static_cast<int>(br.read(10));
    pp.type = static_cast<int>(br.read(3));
    br.skip(16); // vbv_delay
    if (pp.type == 2 || pp.type == 3) {
        pp.fullPelForward = br.read(1) != 0;
        pp.fCode[0][0] = pp.fCode[0][1] = static_cast<int>(br.read(3));
    }
    if (pp.type == 3) {
        pp.fullPelBackward = br.read(1) != 0;
        pp.fCode[1][0] = pp.fCode[1][1] = static_cast<int>(br.read(3));
    }
    if (pp.type == 4) return; // D pictures (MPEG-1 only, DC only): not used by the game; skipped
    if (pp.type < 1 || pp.type > 3) {
        fail("picture header: bad picture_coding_type");
        return;
    }
    const bool mpeg2 = seq_->mpeg2;

    // Extensions and slices inside the picture.
    std::vector<std::pair<std::size_t, std::uint8_t>> starts;
    {
        std::size_t i = 4;
        while (i + 3 < unit.size()) {
            if (unit[i] == 0 && unit[i + 1] == 0 && unit[i + 2] == 1) {
                starts.emplace_back(i, unit[i + 3]);
                i += 4;
            } else {
                ++i;
            }
        }
    }
    for (auto [off, c] : starts) {
        if (c != 0xB5) continue;
        BitReader eb{unit.data() + off, unit.size() - off, 32};
        if (eb.read(4) != 8) continue;
        pp.fCode[0][0] = static_cast<int>(eb.read(4));
        pp.fCode[0][1] = static_cast<int>(eb.read(4));
        pp.fCode[1][0] = static_cast<int>(eb.read(4));
        pp.fCode[1][1] = static_cast<int>(eb.read(4));
        pp.intraDcPrecision = static_cast<int>(eb.read(2));
        pp.pictureStructure = static_cast<int>(eb.read(2));
        eb.skip(1); // top_field_first
        pp.framePredFrameDct = eb.read(1) != 0;
        pp.concealmentVectors = eb.read(1) != 0;
        pp.qScaleType = eb.read(1) != 0;
        pp.intraVlcFormat = eb.read(1) != 0;
        pp.alternateScan = eb.read(1) != 0;
    }
    if (mpeg2) {
        if (pp.pictureStructure != 3) {
            fail("field pictures are not supported");
            return;
        }
        if (pp.alternateScan) {
            fail("alternate_scan is not supported");
            return;
        }
        if (!pp.framePredFrameDct) {
            fail("frame_pred_frame_dct = 0 is not supported");
            return;
        }
    }

    Picture cur;
    cur.width = (seq_->width + 15) & ~15;
    cur.height = (seq_->height + 15) & ~15;
    cur.displayWidth = seq_->width;
    cur.displayHeight = seq_->height;
    cur.type = pp.type == 1 ? 'I' : (pp.type == 2 ? 'P' : 'B');
    cur.temporalReference = pp.temporalReference;
    cur.decodeIndex = decoded_;
    cur.y.assign(static_cast<std::size_t>(cur.width * cur.height), 16);
    cur.cb.assign(static_cast<std::size_t>(cur.width * cur.height / 4), 128);
    cur.cr.assign(static_cast<std::size_t>(cur.width * cur.height / 4), 128);

    // P pictures predict from the newest reference; B pictures from both.
    const Picture* fwd = nullptr;
    const Picture* bwd = nullptr;
    if (pp.type == 2) fwd = backward_ ? &*backward_ : nullptr;
    if (pp.type == 3) {
        fwd = forward_ ? &*forward_ : nullptr;
        bwd = backward_ ? &*backward_ : nullptr;
        if (!fwd || !bwd) return; // B pictures before two references (open GOP start): dropped
    }
    if (pp.type == 2 && !fwd) return;

    State st{*this, pp, cur, fwd, bwd, mpeg2, cur.width / 16, cur.height / 16, {}};
    for (std::size_t s = 0; s < starts.size(); ++s) {
        const auto [off, c] = starts[s];
        if (c < 0x01 || c > 0xAF) continue;
        const std::size_t end = s + 1 < starts.size() ? starts[s + 1].first : unit.size();
        BitReader sb{unit.data() + off, end - off, 32};
        bool clean = true;
        if (!st.slice(sb, c, clean)) {
            fail("picture " + std::to_string(decoded_) + " (" + cur.type + "), slice " + std::to_string(c) + ": " +
                 st.error);
            return;
        }
        if (!clean) ++sliceMismatches_;
    }
    ++decoded_;

    if (pp.type == 3) {
        out_.push_back(std::move(cur));
    } else {
        if (backward_) out_.push_back(*backward_);
        forward_ = std::move(backward_);
        backward_ = std::move(cur);
    }
}

void MpegVideoDecoder::toRgba(const Picture& p, std::span<std::uint8_t> rgba, std::uint8_t alpha)
{
    const int w = p.displayWidth, h = p.displayHeight;
    if (rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return;
    for (int j = 0; j < h; ++j)
        for (int i = 0; i < w; ++i) {
            const int y = p.y[static_cast<std::size_t>(j * p.width + i)] - 16;
            const int cb = p.cb[static_cast<std::size_t>((j / 2) * (p.width / 2) + i / 2)] - 128;
            const int cr = p.cr[static_cast<std::size_t>((j / 2) * (p.width / 2) + i / 2)] - 128;
            // Fixed point (x1024) of R = 1.164Y + 1.596Cr, G = 1.164Y - 0.392Cb - 0.813Cr, B = 1.164Y + 2.017Cb.
            const int yy = 1192 * y;
            std::uint8_t* o = &rgba[(static_cast<std::size_t>(j) * static_cast<std::size_t>(w) + static_cast<std::size_t>(i)) * 4];
            o[0] = clamp8((yy + 1634 * cr + 512) >> 10);
            o[1] = clamp8((yy - 401 * cb - 832 * cr + 512) >> 10);
            o[2] = clamp8((yy + 2066 * cb + 512) >> 10);
            o[3] = alpha;
        }
}

} // namespace p3fes::video
