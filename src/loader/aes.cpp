#include "aes.h"

#include <algorithm>
#include <cstring>

namespace cellforge::loader {

namespace {

std::uint8_t xtime(std::uint8_t value)
{
    return static_cast<std::uint8_t>((value << 1) ^ ((value >> 7) * 0x1b));
}

std::uint8_t multiply(std::uint8_t a, std::uint8_t b)
{
    std::uint8_t result = 0;
    for (int i = 0; i < 8; i++)
    {
        if (b & 1)
        {
            result ^= a;
        }
        const bool high = (a & 0x80) != 0;
        a = static_cast<std::uint8_t>(a << 1);
        if (high)
        {
            a ^= 0x1b;
        }
        b = static_cast<std::uint8_t>(b >> 1);
    }
    return result;
}

std::uint8_t inverse(std::uint8_t value)
{
    if (value == 0)
    {
        return 0;
    }
    for (int candidate = 1; candidate < 256; candidate++)
    {
        if (multiply(value, static_cast<std::uint8_t>(candidate)) == 1)
        {
            return static_cast<std::uint8_t>(candidate);
        }
    }
    return 0;
}

std::uint8_t rotate_left(std::uint8_t value, int bits)
{
    return static_cast<std::uint8_t>((value << bits) | (value >> (8 - bits)));
}

struct Tables
{
    std::array<std::uint8_t, 256> sbox{};
    std::array<std::uint8_t, 256> inv_sbox{};

    Tables()
    {
        for (int i = 0; i < 256; i++)
        {
            const std::uint8_t inv = inverse(static_cast<std::uint8_t>(i));
            std::uint8_t value = inv;
            value ^= rotate_left(inv, 1);
            value ^= rotate_left(inv, 2);
            value ^= rotate_left(inv, 3);
            value ^= rotate_left(inv, 4);
            value ^= 0x63;
            sbox[static_cast<std::size_t>(i)] = value;
            inv_sbox[value] = static_cast<std::uint8_t>(i);
        }
    }
};

const Tables& tables()
{
    static const Tables table;
    return table;
}

std::uint8_t rcon(int index)
{
    std::uint8_t value = 1;
    for (int i = 1; i < index; i++)
    {
        value = xtime(value);
    }
    return value;
}

void add_round_key(std::uint8_t state[16], const std::array<std::uint8_t, 240>& round_key, int round)
{
    for (int i = 0; i < 16; i++)
    {
        state[i] ^= round_key[static_cast<std::size_t>(round * 16 + i)];
    }
}

void sub_bytes(std::uint8_t state[16])
{
    const Tables& table = tables();
    for (int i = 0; i < 16; i++)
    {
        state[i] = table.sbox[state[i]];
    }
}

void inverse_sub_bytes(std::uint8_t state[16])
{
    const Tables& table = tables();
    for (int i = 0; i < 16; i++)
    {
        state[i] = table.inv_sbox[state[i]];
    }
}

void shift_rows(std::uint8_t state[16])
{
    std::uint8_t copy[16];
    std::memcpy(copy, state, sizeof(copy));
    for (int row = 0; row < 4; row++)
    {
        for (int column = 0; column < 4; column++)
        {
            state[column * 4 + row] = copy[((column + row) & 3) * 4 + row];
        }
    }
}

void inverse_shift_rows(std::uint8_t state[16])
{
    std::uint8_t copy[16];
    std::memcpy(copy, state, sizeof(copy));
    for (int row = 0; row < 4; row++)
    {
        for (int column = 0; column < 4; column++)
        {
            state[column * 4 + row] = copy[((column - row + 4) & 3) * 4 + row];
        }
    }
}

void mix_columns(std::uint8_t state[16])
{
    for (int column = 0; column < 4; column++)
    {
        std::uint8_t* block = state + column * 4;
        const std::uint8_t a0 = block[0];
        const std::uint8_t a1 = block[1];
        const std::uint8_t a2 = block[2];
        const std::uint8_t a3 = block[3];
        block[0] = static_cast<std::uint8_t>(multiply(a0, 2) ^ multiply(a1, 3) ^ a2 ^ a3);
        block[1] = static_cast<std::uint8_t>(a0 ^ multiply(a1, 2) ^ multiply(a2, 3) ^ a3);
        block[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ multiply(a2, 2) ^ multiply(a3, 3));
        block[3] = static_cast<std::uint8_t>(multiply(a0, 3) ^ a1 ^ a2 ^ multiply(a3, 2));
    }
}

void inverse_mix_columns(std::uint8_t state[16])
{
    for (int column = 0; column < 4; column++)
    {
        std::uint8_t* block = state + column * 4;
        const std::uint8_t a0 = block[0];
        const std::uint8_t a1 = block[1];
        const std::uint8_t a2 = block[2];
        const std::uint8_t a3 = block[3];
        block[0] = static_cast<std::uint8_t>(multiply(a0, 14) ^ multiply(a1, 11) ^ multiply(a2, 13) ^ multiply(a3, 9));
        block[1] = static_cast<std::uint8_t>(multiply(a0, 9) ^ multiply(a1, 14) ^ multiply(a2, 11) ^ multiply(a3, 13));
        block[2] = static_cast<std::uint8_t>(multiply(a0, 13) ^ multiply(a1, 9) ^ multiply(a2, 14) ^ multiply(a3, 11));
        block[3] = static_cast<std::uint8_t>(multiply(a0, 11) ^ multiply(a1, 13) ^ multiply(a2, 9) ^ multiply(a3, 14));
    }
}

void increment_counter(std::uint8_t counter[16])
{
    for (int i = 15; i >= 0; i--)
    {
        if (++counter[i] != 0)
        {
            break;
        }
    }
}

} // namespace

Aes::Aes(std::span<const std::uint8_t> key)
{
    if (key.size() != 16 && key.size() != 24 && key.size() != 32)
    {
        return;
    }

    const int words = static_cast<int>(key.size() / 4);
    rounds_ = words + 6;
    const int total_words = 4 * (rounds_ + 1);
    std::array<std::uint8_t, 240> expanded{};
    std::memcpy(expanded.data(), key.data(), key.size());

    for (int i = words; i < total_words; i++)
    {
        std::uint8_t temp[4];
        std::memcpy(temp, expanded.data() + (i - 1) * 4, 4);
        if (i % words == 0)
        {
            const std::uint8_t first = temp[0];
            temp[0] = temp[1];
            temp[1] = temp[2];
            temp[2] = temp[3];
            temp[3] = first;
            const Tables& table = tables();
            for (int j = 0; j < 4; j++)
            {
                temp[j] = table.sbox[temp[j]];
            }
            temp[0] ^= rcon(i / words);
        }
        else if (words > 6 && i % words == 4)
        {
            const Tables& table = tables();
            for (int j = 0; j < 4; j++)
            {
                temp[j] = table.sbox[temp[j]];
            }
        }
        for (int j = 0; j < 4; j++)
        {
            expanded[static_cast<std::size_t>(i * 4 + j)] =
                static_cast<std::uint8_t>(expanded[static_cast<std::size_t>((i - words) * 4 + j)] ^ temp[j]);
        }
    }

    std::copy(expanded.begin(), expanded.begin() + (rounds_ + 1) * 16, round_key_.begin());
}

void Aes::encrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const
{
    if (rounds_ == 0)
    {
        return;
    }

    std::uint8_t state[16];
    std::memcpy(state, in, sizeof(state));
    add_round_key(state, round_key_, 0);
    for (int round = 1; round < rounds_; round++)
    {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, round_key_, round);
    }
    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, round_key_, rounds_);
    std::memcpy(out, state, sizeof(state));
}

void Aes::decrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const
{
    if (rounds_ == 0)
    {
        return;
    }

    std::uint8_t state[16];
    std::memcpy(state, in, sizeof(state));
    add_round_key(state, round_key_, rounds_);
    for (int round = rounds_ - 1; round > 0; round--)
    {
        inverse_shift_rows(state);
        inverse_sub_bytes(state);
        add_round_key(state, round_key_, round);
        inverse_mix_columns(state);
    }
    inverse_shift_rows(state);
    inverse_sub_bytes(state);
    add_round_key(state, round_key_, 0);
    std::memcpy(out, state, sizeof(state));
}

void aes_cbc_decrypt(const Aes& aes, const std::uint8_t iv[16],
                     const std::uint8_t* in, std::uint8_t* out, std::size_t size)
{
    if (size % 16 != 0)
    {
        return;
    }

    std::uint8_t previous[16];
    std::memcpy(previous, iv, sizeof(previous));
    for (std::size_t offset = 0; offset < size; offset += 16)
    {
        std::uint8_t cipher[16];
        std::uint8_t plain[16];
        std::memcpy(cipher, in + offset, sizeof(cipher));
        aes.decrypt_block(cipher, plain);
        for (int i = 0; i < 16; i++)
        {
            plain[i] ^= previous[i];
        }
        std::memcpy(out + offset, plain, sizeof(plain));
        std::memcpy(previous, cipher, sizeof(previous));
    }
}

void aes_cbc_encrypt(const Aes& aes, const std::uint8_t iv[16],
                     const std::uint8_t* in, std::uint8_t* out, std::size_t size)
{
    if (size % 16 != 0)
    {
        return;
    }

    std::uint8_t previous[16];
    std::memcpy(previous, iv, sizeof(previous));
    for (std::size_t offset = 0; offset < size; offset += 16)
    {
        std::uint8_t block[16];
        for (int i = 0; i < 16; i++)
        {
            block[i] = static_cast<std::uint8_t>(in[offset + i] ^ previous[i]);
        }
        aes.encrypt_block(block, out + offset);
        std::memcpy(previous, out + offset, sizeof(previous));
    }
}

void aes_ctr_crypt(const Aes& aes, const std::uint8_t iv[16],
                   const std::uint8_t* in, std::uint8_t* out, std::size_t size)
{
    std::uint8_t counter[16];
    std::memcpy(counter, iv, sizeof(counter));
    std::uint8_t stream[16];
    for (std::size_t offset = 0; offset < size; offset += 16)
    {
        aes.encrypt_block(counter, stream);
        const std::size_t block_size = std::min<std::size_t>(16, size - offset);
        for (std::size_t i = 0; i < block_size; i++)
        {
            out[offset + i] = static_cast<std::uint8_t>(in[offset + i] ^ stream[i]);
        }
        increment_counter(counter);
    }
}

} // namespace cellforge::loader
