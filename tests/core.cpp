#include "core.hpp"
#include <iostream>
#include <random>
#include <stdexcept>
using namespace titan;
void check(bool ok) {
  if (!ok)
    throw std::runtime_error("invariant violated");
}
int main() {
  check(digest("abc") ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  std::mt19937 rng(42);
  for (int size : {0, 1, 2, 3, 4, 5, 17, 255, 1024, 65539}) {
    Bytes s(size, 0);
    for (char &c : s)
      c = static_cast<char>(rng());
    auto shards = encode(s);
    for (int a = 0; a < 6; a++)
      for (int b = a + 1; b < 6; b++) {
        std::map<int, Bytes> good;
        for (int i = 0; i < 6; i++)
          if (i != a && i != b)
            good[i] = shards[i];
        check(decode(good, size) == s);
      }
  }
  try {
    decode({}, 1);
    return 1;
  } catch (const std::invalid_argument &) {
  }
  Ring old({"a", "b", "c"}), same({"c", "b", "a"}),
      expanded({"a", "b", "c", "d"});
  int moved = 0;
  for (int i = 0; i < 10000; i++) {
    auto k = std::to_string(i);
    auto a = old.place(k, 3);
    check(a.size() == 3 && a == same.place(k, 3));
    auto b = expanded.place(k, 1);
    if (a.front() != b.front()) {
      check(b.front() == "d");
      moved++;
    }
  }
  check(moved > 1500 && moved < 3500);
  std::cout << "moved " << moved << "/10000 primaries\n";
}
