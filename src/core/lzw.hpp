#pragma once

#include "codec.hpp"

namespace lucid::codec {

// The format is `extra`: literal bits, max width, flags ( 1 clear code, 2 end code, 4 early change, 8 reset when full,
// 16 msb first, 32 padded ), pad byte, then the alphabet or nothing for bytes.
// They throw std::runtime_error for bad data.
std::string lzw_encode(const Job &job);
std::string lzw_decode(const Job &job);

}  // namespace lucid::codec
