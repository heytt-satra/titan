#include "core.hpp"
#include <algorithm>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <stdexcept>

namespace titan {
std::string hex(std::string_view s) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(2 * s.size());
  for (unsigned char c : s) {
    out += digits[c >> 4];
    out += digits[c & 15];
  }
  return out;
}
Bytes sha(std::string_view s) {
  unsigned char d[32];
  if (!SHA256(reinterpret_cast<const unsigned char *>(s.data()), s.size(), d))
    throw std::runtime_error("SHA256");
  return {reinterpret_cast<char *>(d), sizeof d};
}
std::string digest(std::string_view s) { return hex(sha(s)); }
std::string id() {
  Bytes b(16, 0);
  if (RAND_bytes(reinterpret_cast<unsigned char *>(b.data()), 16) != 1)
    throw std::runtime_error("entropy");
  return hex(b);
}
static uint64_t token(std::string_view key) {
  auto h = sha(key);
  uint64_t t = 0;
  for (int i = 0; i < 8; i++)
    t = (t << 8) | static_cast<unsigned char>(h[i]);
  return t;
}
Ring::Ring(const std::vector<std::string> &nodes) {
  for (const auto &n : nodes)
    for (int i = 0; i < 128; i++)
      tokens.emplace(token(n + "#" + std::to_string(i)), n);
}
std::vector<std::string> Ring::place(std::string_view key, size_t count) const {
  std::vector<std::string> result;
  auto i = tokens.lower_bound(token(key));
  for (size_t left = tokens.size(); left && result.size() < count; left--) {
    if (i == tokens.end())
      i = tokens.begin();
    if (std::find(result.begin(), result.end(), i->second) == result.end())
      result.push_back(i->second);
    ++i;
  }
  return result;
}
// Systematic [I; P; Q] code over GF(256), primitive polynomial
// x^8+x^4+x^3+x^2+1.
using Byte = unsigned char;
struct Field {
  Byte product[256][256]{};
  Field() {
    for (int i = 0; i < 256; i++)
      for (int j = 0; j < 256; j++) {
        int x = i;
        for (int y = j; y; y >>= 1) {
          if (y & 1)
            product[i][j] ^= x;
          x = (x << 1) ^ ((x & 128) ? 0x11d : 0);
        }
      }
  }
  Byte inv(Byte a) const {
    for (int i = 1; i < 256; i++)
      if (product[a][i] == 1)
        return i;
    throw std::invalid_argument("singular matrix");
  }
};
static const Field gf;
static constexpr Byte rows[6][4] = {{1},          {0, 1},       {0, 0, 1},
                                    {0, 0, 0, 1}, {1, 1, 1, 1}, {1, 2, 4, 8}};
static void axpy(Bytes &dst, const Bytes &src, Byte c) {
  if (!c)
    return;
  const auto &lut = gf.product[c];
  for (size_t i = 0; i < dst.size(); i++)
    dst[i] ^= lut[static_cast<Byte>(src[i])];
}
Parts encode(std::string_view s) {
  size_t width = (s.size() + 3) / 4;
  Parts p;
  for (auto &b : p)
    b.resize(width);
  for (int i = 0; i < 4; i++) {
    if (i * width < s.size())
      s.copy(p[i].data(), width, i * width);
    for (int j = 4; j < 6; j++)
      axpy(p[j], p[i], rows[j][i]);
  }
  return p;
}
Bytes decode(const std::map<int, Bytes> &shards, size_t length) {
  if (shards.size() < 4)
    throw std::invalid_argument("need four shards");
  Byte m[4][8]{};
  const Bytes *input[4];
  int n = 0;
  size_t width = (length + 3) / 4;
  for (auto &[i, b] : shards) {
    if (i < 0 || i > 5 || b.size() != width)
      throw std::invalid_argument("bad shard");
    std::copy_n(rows[i], 4, m[n]);
    m[n][4 + n] = 1;
    input[n++] = &b;
    if (n == 4)
      break;
  }
  // Invert only the coefficient matrix. Apply its rows to whole buffers.
  for (int i = 0; i < 4; i++) {
    int pivot = i;
    while (pivot < 4 && !m[pivot][i])
      ++pivot;
    if (pivot == 4)
      throw std::invalid_argument("rank");
    std::swap(m[i], m[pivot]);
    Byte scale = gf.inv(m[i][i]);
    for (auto &b : m[i])
      b = gf.product[b][scale];
    for (int j = 0; j < 4; j++)
      if (i != j) {
        Byte c = m[j][i];
        for (int k = 0; k < 8; k++)
          m[j][k] ^= gf.product[c][m[i][k]];
      }
  }
  Bytes out;
  out.reserve(width * 4);
  for (auto &row : m) {
    Bytes b(width, 0);
    for (int j = 0; j < 4; j++)
      axpy(b, *input[j], row[j + 4]);
    out += b;
  }
  out.resize(length);
  return out;
}
} // namespace titan
