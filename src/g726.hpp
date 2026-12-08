#pragma once

#include <cstdint>
#include <vector>

namespace mld {

std::vector<std::int16_t> decodeG7264(const std::vector<std::uint8_t>& encoded);

} // namespace mld
