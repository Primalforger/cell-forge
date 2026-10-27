#include "aes.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> bytes(std::string_view hex)
{
    std::vector<std::uint8_t> result;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
    {
        unsigned value = 0;
        for (int j = 0; j < 2; j++)
        {
            const char c = hex[i + j];
            value <<= 4;
            if (c >= '0' && c <= '9')
            {
                value |= static_cast<unsigned>(c - '0');
            }
            else if (c >= 'a' && c <= 'f')
            {
                value |= static_cast<unsigned>(c - 'a' + 10);
            }
            else
            {
                value |= static_cast<unsigned>(c - 'A' + 10);
            }
        }
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

std::array<std::uint8_t, 16> block(std::string_view hex)
{
    const std::vector<std::uint8_t> parsed = bytes(hex);
    std::array<std::uint8_t, 16> result{};
    for (std::size_t i = 0; i < result.size() && i < parsed.size(); i++)
    {
        result[i] = parsed[i];
    }
    return result;
}

} // namespace

TEST(Aes, EncryptsNist128Block)
{
    const auto key = bytes("000102030405060708090a0b0c0d0e0f");
    const auto plain = block("00112233445566778899aabbccddeeff");
    const auto expected = block("69c4e0d86a7b0430d8cdb78070b4c55a");
    cellforge::loader::Aes aes(key);
    std::array<std::uint8_t, 16> encrypted{};
    aes.encrypt_block(plain.data(), encrypted.data());
    EXPECT_EQ(encrypted, expected);
}

TEST(Aes, DecryptsNist128Block)
{
    const auto key = bytes("000102030405060708090a0b0c0d0e0f");
    const auto encrypted = block("69c4e0d86a7b0430d8cdb78070b4c55a");
    const auto expected = block("00112233445566778899aabbccddeeff");
    cellforge::loader::Aes aes(key);
    std::array<std::uint8_t, 16> decrypted{};
    aes.decrypt_block(encrypted.data(), decrypted.data());
    EXPECT_EQ(decrypted, expected);
}

TEST(Aes, EncryptsNist256Block)
{
    const auto key = bytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const auto plain = block("00112233445566778899aabbccddeeff");
    const auto expected = block("8ea2b7ca516745bfeafc49904b496089");
    cellforge::loader::Aes aes(key);
    std::array<std::uint8_t, 16> encrypted{};
    aes.encrypt_block(plain.data(), encrypted.data());
    EXPECT_EQ(encrypted, expected);
}

TEST(Aes, DecryptsNist256Block)
{
    const auto key = bytes("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const auto encrypted = block("8ea2b7ca516745bfeafc49904b496089");
    const auto expected = block("00112233445566778899aabbccddeeff");
    cellforge::loader::Aes aes(key);
    std::array<std::uint8_t, 16> decrypted{};
    aes.decrypt_block(encrypted.data(), decrypted.data());
    EXPECT_EQ(decrypted, expected);
}

TEST(Aes, DecryptsNistCbcVector)
{
    const auto key = bytes("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = block("000102030405060708090a0b0c0d0e0f");
    const auto encrypted = bytes(
        "7649abac8119b246cee98e9b12e9197d"
        "5086cb9b507219ee95db113a917678b2"
        "73bed6b8e3c1743b7116e69e22229516"
        "3ff1caa1681fac09120eca307586e1a7");
    const auto expected = bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    cellforge::loader::Aes aes(key);
    std::vector<std::uint8_t> decrypted(encrypted.size());
    cellforge::loader::aes_cbc_decrypt(aes, iv.data(), encrypted.data(), decrypted.data(),
                                       encrypted.size());
    EXPECT_EQ(decrypted, expected);
}

TEST(Aes, EncryptsCbcRoundTrip)
{
    const auto key = bytes("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = block("000102030405060708090a0b0c0d0e0f");
    const auto plain = bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51");
    cellforge::loader::Aes aes(key);
    std::vector<std::uint8_t> encrypted(plain.size());
    std::vector<std::uint8_t> decrypted(plain.size());
    cellforge::loader::aes_cbc_encrypt(aes, iv.data(), plain.data(), encrypted.data(),
                                       encrypted.size());
    cellforge::loader::aes_cbc_decrypt(aes, iv.data(), encrypted.data(), decrypted.data(),
                                       decrypted.size());
    EXPECT_EQ(decrypted, plain);
}

TEST(Aes, EncryptsNistCtrVector)
{
    const auto key = bytes("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = block("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const auto plain = bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const auto expected = bytes(
        "874d6191b620e3261bef6864990db6ce"
        "9806f66b7970fdff8617187bb9fffdff"
        "5ae4df3edbd5d35e5b4f09020db03eab"
        "1e031dda2fbe03d1792170a0f3009cee");
    cellforge::loader::Aes aes(key);
    std::vector<std::uint8_t> encrypted(plain.size());
    cellforge::loader::aes_ctr_crypt(aes, iv.data(), plain.data(), encrypted.data(),
                                     encrypted.size());
    EXPECT_EQ(encrypted, expected);
}

TEST(Aes, CtrRoundTripsPartialBlock)
{
    const auto key = bytes("2b7e151628aed2a6abf7158809cf4f3c");
    const auto iv = block("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const std::vector<std::uint8_t> plain{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
                                          16, 17, 18, 19, 20, 21};
    cellforge::loader::Aes aes(key);
    std::vector<std::uint8_t> encrypted(plain.size());
    std::vector<std::uint8_t> decrypted(plain.size());
    cellforge::loader::aes_ctr_crypt(aes, iv.data(), plain.data(), encrypted.data(),
                                     encrypted.size());
    cellforge::loader::aes_ctr_crypt(aes, iv.data(), encrypted.data(), decrypted.data(),
                                     decrypted.size());
    EXPECT_EQ(decrypted, plain);
    EXPECT_NE(encrypted, plain);
}
