#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>
namespace titan {
using Bytes = std::string;
using Parts = std::array<Bytes, 6>;
std::string hex(std::string_view);
Bytes sha(std::string_view);
std::string digest(std::string_view);
std::string id();
class Ring {
  std::map<uint64_t, std::string> tokens;

public:
  explicit Ring(const std::vector<std::string> &nodes);
  std::vector<std::string> place(std::string_view key, size_t count) const;
};
Parts encode(std::string_view);
Bytes decode(const std::map<int, Bytes> &shards, size_t length);
} // namespace titan
