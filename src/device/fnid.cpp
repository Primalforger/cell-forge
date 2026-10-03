#include "fnid.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cellforge::device {
namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// SHA-1 (FIPS 180-1). Implemented here rather than pulled from vcpkg because
// RPCS3 reaches for the same primitive through its own `Crypto/sha1.h` and the
// registry needs it at registration time only.
inline constexpr u32 kSha1K[4] = {0x5a827999u, 0x6ed9eba1u, 0x8f1bbcdcu, 0xca62c1d6u};

inline u32 rotl(u32 v, u32 n) noexcept
{
    return (v << n) | (v >> (32u - n));
}

void sha1(const u8* data, std::size_t size, u8 out[20])
{
    u32 h[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};

    const u64 bit_len = static_cast<u64>(size) * 8u;

    // Pad to 56 mod 64, then append the bit count big-endian. The trailing
    // `+ 1` keeps a message that is already 56 mod 64 from landing on the same
    // block it padded into.
    std::vector<u8> msg(data, data + size);
    msg.push_back(0x80u);
    while (msg.size() % 64u != 56u)
    {
        msg.push_back(0x00u);
    }
    for (int i = 7; i >= 0; --i)
    {
        msg.push_back(static_cast<u8>((bit_len >> (i * 8)) & 0xffu));
    }

    for (std::size_t off = 0; off < msg.size(); off += 64u)
    {
        u32 w[80];
        for (u32 i = 0; i < 16u; ++i)
        {
            w[i] = (static_cast<u32>(msg[off + i * 4u + 0u]) << 24) |
                   (static_cast<u32>(msg[off + i * 4u + 1u]) << 16) |
                   (static_cast<u32>(msg[off + i * 4u + 2u]) << 8) |
                   (static_cast<u32>(msg[off + i * 4u + 3u]));
        }
        for (u32 i = 16u; i < 80u; ++i)
        {
            w[i] = rotl(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
        }

        u32 a = h[0];
        u32 b = h[1];
        u32 c = h[2];
        u32 d = h[3];
        u32 e = h[4];

        for (u32 i = 0; i < 80u; ++i)
        {
            u32 f;
            u32 k;
            if (i < 20u)
            {
                f = (b & c) | (~b & d);
                k = kSha1K[0];
            }
            else if (i < 40u)
            {
                f = b ^ c ^ d;
                k = kSha1K[1];
            }
            else if (i < 60u)
            {
                f = (b & c) | (b & d) | (c & d);
                k = kSha1K[2];
            }
            else
            {
                f = b ^ c ^ d;
                k = kSha1K[3];
            }

            const u32 tmp = rotl(a, 5u) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30u);
            b = a;
            a = tmp;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }

    for (u32 i = 0; i < 5u; ++i)
    {
        out[i * 4u + 0u] = static_cast<u8>((h[i] >> 24) & 0xffu);
        out[i * 4u + 1u] = static_cast<u8>((h[i] >> 16) & 0xffu);
        out[i * 4u + 2u] = static_cast<u8>((h[i] >> 8) & 0xffu);
        out[i * 4u + 3u] = static_cast<u8>(h[i] & 0xffu);
    }
}

} // namespace

std::uint32_t generate_fnid(std::string_view name)
{
    // The suffix RPCS3 appends before hashing ("Symbol name suffix",
    // PPUModule.cpp:62). It is part of the id, not a delimiter: dropping it or
    // hashing it as a string changes every id.
    constexpr std::array<u8, 16> kSymbolNameSuffix = {
        0x67u, 0x59u, 0x65u, 0x99u, 0x04u, 0x25u, 0x04u, 0x90u,
        0x56u, 0x64u, 0x27u, 0x49u, 0x94u, 0x89u, 0x74u, 0x1au,
    };

    std::vector<u8> buf(name.begin(), name.end());
    buf.insert(buf.end(), kSymbolNameSuffix.begin(), kSymbolNameSuffix.end());

    u8 digest[20];
    sha1(buf.data(), buf.size(), digest);

    // `le_t<u32> result; memcpy(&result, output, sizeof(result))` -- the first
    // four digest bytes read little-endian (PPUModule.cpp:74).
    u32 fnid = 0;
    for (u32 i = 0; i < 4u; ++i)
    {
        fnid |= static_cast<u32>(digest[i]) << (i * 8u);
    }
    return fnid;
}

} // namespace cellforge::device