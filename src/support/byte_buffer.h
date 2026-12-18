#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nife {

class ByteBuffer {
public:
    void u8(std::uint8_t v) { data_.push_back(v); }

    void u16(std::uint16_t v) {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8));
    }

    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
    }

    void u64(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
    }

    void append(const std::vector<std::uint8_t>& bytes) {
        data_.insert(data_.end(), bytes.begin(), bytes.end());
    }

    void zeroes(std::size_t count) { data_.insert(data_.end(), count, 0); }

    void patch_u16(std::size_t offset, std::uint16_t v) {
        data_[offset] = static_cast<std::uint8_t>(v);
        data_[offset + 1] = static_cast<std::uint8_t>(v >> 8);
    }

    void patch_u32(std::size_t offset, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) data_[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
    }

    std::size_t size() const { return data_.size(); }
    std::vector<std::uint8_t>& data() { return data_; }
    const std::vector<std::uint8_t>& data() const { return data_; }

private:
    std::vector<std::uint8_t> data_;
};

}
