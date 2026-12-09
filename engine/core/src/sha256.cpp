#include "okaki/sha256.h"

#include <cstring>

namespace okaki::core {
namespace {

constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

inline constexpr std::uint32_t rotate_right(std::uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32u - amount));
}

}  // namespace

Sha256Context::Sha256Context() noexcept
    : state_{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
             0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u},
      buffer_{},
      length_(0),
      buffered_(0) {}

void Sha256Context::transform(const std::uint8_t *block) noexcept {
    std::uint32_t schedule[64];
    for (std::size_t i = 0; i < 16; ++i) {
        schedule[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                      (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                      (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                      static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t x = schedule[i - 15];
        const std::uint32_t y = schedule[i - 2];
        const std::uint32_t s0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        const std::uint32_t s1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        // Unsigned addition wraps by definition; that wraparound is the algorithm.
        schedule[i] = schedule[i - 16] + s0 + schedule[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t big_s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + big_s1 + ch + kRoundConstants[i] + schedule[i];
        const std::uint32_t big_s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = big_s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256Context::update(std::string_view data) noexcept {
    length_ += static_cast<std::uint64_t>(data.size());
    std::size_t offset = 0;

    if (buffered_ != 0) {
        const std::size_t free_space = 64 - buffered_;
        if (data.size() < free_space) {
            std::memcpy(buffer_ + buffered_, data.data(), data.size());
            buffered_ += data.size();
            return;
        }
        std::memcpy(buffer_ + buffered_, data.data(), free_space);
        transform(buffer_);
        buffered_ = 0;
        offset = free_space;
    }

    const std::size_t remaining = data.size() - offset;
    const std::size_t whole_blocks = (remaining / 64) * 64;
    if (whole_blocks != 0) {
        const std::uint8_t *blocks =
            reinterpret_cast<const std::uint8_t *>(data.data() + offset);
        for (std::size_t i = 0; i < whole_blocks; i += 64) {
            transform(blocks + i);
        }
    }
    if (whole_blocks != remaining) {
        const std::size_t tail = remaining - whole_blocks;
        std::memcpy(buffer_, data.data() + offset + whole_blocks, tail);
        buffered_ = tail;
    }
}

Sha256Digest Sha256Context::finalize() noexcept {
    const std::uint64_t bit_length = length_ * 8u;

    // 0x80, then zeros until the length block starts at offset 56.
    std::uint8_t padding[72];
    padding[0] = 0x80u;
    std::size_t padding_length = 1;
    while ((buffered_ + padding_length) % 64 != 56) {
        padding[padding_length] = 0x00u;
        ++padding_length;
    }
    update(std::string_view(reinterpret_cast<const char *>(padding), padding_length));

    for (std::size_t i = 0; i < 8; ++i) {
        buffer_[buffered_ + i] = static_cast<std::uint8_t>(bit_length >> (56 - 8 * i));
    }
    buffered_ += 8;
    transform(buffer_);
    buffered_ = 0;

    Sha256Digest digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<std::uint8_t>(state_[i] >> 24);
        digest[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
        digest[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    return digest;
}

Sha256Digest sha256(std::string_view data) noexcept {
    Sha256Context context;
    context.update(data);
    return context.finalize();
}

std::string sha256_hex(std::string_view data) {
    constexpr char kHexDigits[] = "0123456789abcdef";
    const Sha256Digest digest = sha256(data);
    std::string hex;
    hex.reserve(kSha256DigestSize * 2);
    for (const std::uint8_t byte : digest) {
        hex.push_back(kHexDigits[byte >> 4]);
        hex.push_back(kHexDigits[byte & 0x0fu]);
    }
    return hex;
}

}  // namespace okaki::core