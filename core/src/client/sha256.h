#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pf::client {

class Sha256 {
public:
    Sha256();
    void reset();
    void update(const void *data, size_t len);
    void finish(uint8_t out[32]);
    std::string finish_hex();

private:
    void transform(const uint8_t block[64]);

    uint32_t state_[8]{};
    uint64_t bit_len_ = 0;
    uint8_t buffer_[64]{};
    size_t buffer_len_ = 0;
};

} // namespace pf::client
