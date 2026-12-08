#include "g726.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

// Adapted from the G.726 decoder in Magstic/MLD_Player (MIT License);
// see LICENSES/MFi-G726.txt.
namespace mld {
namespace {

struct Float11 {
    int sign = 0;
    int exponent = 0;
    int mantissa = 32;
};

struct Decoder {
    std::array<Float11, 2> sr{};
    std::array<Float11, 6> dq{};
    std::array<int, 2> a{};
    std::array<int, 6> b{};
    std::array<int, 2> pk{{1, 1}};
    int ap = 0;
    int yu = 544;
    int yl = 34816;
    int dms = 0;
    int dml = 0;
    int td = 0;
    int se = 0;
    int sez = 0;
    int y = 544;

    static int clip(int value, int low, int high) {
        return std::max(low, std::min(high, value));
    }

    static int signum(int value) {
        return value < 0 ? -1 : 1;
    }

    static int floorLog2(int value) {
        int result = 0;
        while (value > 1) {
            value >>= 1;
            ++result;
        }
        return result;
    }

    static Float11 toFloat(int value) {
        Float11 out;
        out.sign = value < 0 ? 1 : 0;
        if (out.sign) value = -value;
        out.exponent = value == 0 ? 0 : floorLog2(value) + 1;
        out.mantissa = value == 0 ? 32 : (value << 6) >> out.exponent;
        return out;
    }

    static int multiply(const Float11& left, const Float11& right) {
        const int exponent = left.exponent + right.exponent;
        int result = ((left.mantissa * right.mantissa) + 0x30) >> 4;
        result = exponent > 19 ? result << (exponent - 19) : result >> (19 - exponent);
        return (left.sign ^ right.sign) ? -result : result;
    }

    static int inverseQuantize(int code, int scale) {
        static constexpr int inverse[16] = {
            -32768, 4, 135, 213, 273, 323, 373, 425,
            425, 373, 323, 273, 213, 135, 4, -32768
        };
        const int dql = inverse[code] + (scale >> 2);
        const int exponent = (dql >> 7) & 15;
        const int mantissa = 128 + (dql & 127);
        return dql < 0 ? 0 : ((mantissa << exponent) >> 7);
    }

    std::int16_t decode(int code) {
        static constexpr int adaptation[16] = {
            -12, 18, 41, 64, 112, 198, 355, 1122,
            1122, 355, 198, 112, 64, 41, 18, -12
        };
        static constexpr int speed[16] = {
            0, 0, 0, 1, 1, 1, 3, 7, 7, 3, 1, 1, 1, 0, 0, 0
        };
        code &= 15;
        int dqValue = inverseQuantize(code, y);
        const int ylInteger = yl >> 15;
        const int ylFraction = (yl >> 10) & 31;
        const int threshold = ylInteger > 9 ? (31 << 10) : ((32 + ylFraction) << ylInteger);
        const int transition = td == 1 && dqValue > ((3 * threshold) >> 2) ? 1 : 0;
        const int sign = code >> 3;
        if (sign) dqValue = -dqValue;

        const int reconstructed = se + dqValue;
        const int pk0 = (sez + dqValue) != 0 ? signum(sez + dqValue) : 0;
        const int dq0 = dqValue != 0 ? signum(dqValue) : 0;
        if (transition) {
            a.fill(0);
            b.fill(0);
        } else {
            const int fa1 = clip((-a[0] * pk[0] * pk0) >> 5, -256, 255);
            a[1] += 128 * pk0 * pk[1] + fa1 - (a[1] >> 7);
            a[1] = clip(a[1], -12288, 12288);
            a[0] += 192 * pk0 * pk[0] - (a[0] >> 8);
            a[0] = clip(a[0], -(15360 - a[1]), 15360 - a[1]);
            for (std::size_t i = 0; i < b.size(); ++i) {
                b[i] += 128 * dq0 * signum(-dq[i].sign) - (b[i] >> 8);
            }
        }

        pk[1] = pk[0];
        pk[0] = pk0 != 0 ? pk0 : 1;
        sr[1] = sr[0];
        sr[0] = toFloat(reconstructed);
        for (std::size_t i = dq.size() - 1; i > 0; --i) dq[i] = dq[i - 1];
        dq[0] = toFloat(dqValue);
        dq[0].sign = sign;

        td = a[1] < -11776 ? 1 : 0;
        dms += (speed[code] << 4) + ((-dms) >> 5);
        dml += (speed[code] << 4) + ((-dml) >> 7);
        if (transition) {
            ap = 256;
        } else {
            ap += (-ap) >> 4;
            if (y <= 1535 || td != 0 || std::abs((dms << 2) - dml) >= (dml >> 3)) {
                ap += 0x20;
            }
        }
        yu = clip(y + adaptation[code] + ((-y) >> 5), 544, 5120);
        yl += yu + ((-yl) >> 6);
        const int al = ap >= 256 ? 64 : ap >> 2;
        const int slow = yl >> 6;
        y = slow + ((yu - slow) * al) / 64;

        se = 0;
        for (std::size_t i = 0; i < b.size(); ++i) {
            se += multiply(toFloat(b[i] >> 2), dq[i]);
        }
        sez = se >> 1;
        for (std::size_t i = 0; i < a.size(); ++i) {
            se += multiply(toFloat(a[i] >> 2), sr[i]);
        }
        se >>= 1;
        return static_cast<std::int16_t>(clip(reconstructed, -8192, 8191) * 4);
    }
};

} // namespace

std::vector<std::int16_t> decodeG7264(const std::vector<std::uint8_t>& encoded) {
    std::vector<std::int16_t> decoded;
    decoded.reserve(encoded.size() * 2);
    Decoder decoder;
    for (const auto byte : encoded) {
        decoded.push_back(decoder.decode(byte & 0x0f));
        decoded.push_back(decoder.decode(byte >> 4));
    }
    return decoded;
}

} // namespace mld
