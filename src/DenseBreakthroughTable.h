#ifndef DENSE_BREAKTHROUGH_TABLE_H
#define DENSE_BREAKTHROUGH_TABLE_H

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

class DenseBreakthroughTable
{
  using u8 = uint8_t;
  using u32 = uint32_t;
  using u64 = uint64_t;

  struct Forest
  {
    int width;
    int height;
    int cells;
    int pieces_initial;
    std::vector<u8> var;
    std::vector<u32> lo;
    std::vector<u32> hi;
    std::vector<u64> count_lo;
    std::map<std::array<int, 3>, u32> roots;
    std::map<std::array<int, 3>, u64> counts;
    std::unordered_map<u64, u32> memo;
    std::unordered_map<u64, u32> unique;

    Forest(int, int);
    int advancement(int, int) const;
    void build();
    u32 build_recursive(int, int, int, int, int);
    u64 rank(u32, u64, u64) const;
  };

  int width;
  int height;
  int cells;
  std::string directory;
  Forest forest;

public:
  DenseBreakthroughTable(int, int, std::string);
  int query(const std::vector<int>&, int) const;
};

#endif
