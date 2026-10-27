#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace cellforge::loader {

class Aes
{
public:
    explicit Aes(std::span<const std::uint8_t> key);

    void encrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const;
    void decrypt_block(const std::uint8_t in[16], std::uint8_t out[16]) const;

    int rounds() const { return rounds_; }

private:
    int rounds_ = 0;
    std::array<std::uint8_t, 240> round_key_{};
};

void aes_cbc_decrypt(const Aes& aes, const std::uint8_t iv[16],
                     const std::uint8_t* in, std::uint8_t* out, std::size_t size);
void aes_cbc_encrypt(const Aes& aes, const std::uint8_t iv[16],
                     const std::uint8_t* in, std::uint8_t* out, std::size_t size);
void aes_ctr_crypt(const Aes& aes, const std::uint8_t iv[16],
                   const std::uint8_t* in, std::uint8_t* out, std::size_t size);

} // namespace cellforge::loader
