#include "DenseBreakthroughTable.h"

#include <bit>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>
#include <sys/types.h>
#include <unistd.h>

DenseBreakthroughTable::Forest::Forest(int width_in, int height_in)
  : width(width_in),
    height(height_in),
    cells(width_in * height_in),
    pieces_initial(2 * width_in)
{
}

int DenseBreakthroughTable::Forest::advancement(int side, int cell) const
{
  int rank = cell / width;
  return side == 0 ? rank : height - 1 - rank;
}

DenseBreakthroughTable::u32
DenseBreakthroughTable::Forest::build_recursive(int item,
                                                int remaining_0,
                                                int remaining_1,
                                                int remaining_advancement,
                                                int occupied)
{
  if(item == cells * 2)
    {
      return (remaining_0 == 0 && remaining_1 == 0 &&
              remaining_advancement == 0) ? 1U : 0U;
    }

  int cell = item / 2;
  int side = item % 2;
  int cells_left = cells - cell;
  if(remaining_0 + remaining_1 > cells_left || remaining_advancement < 0 ||
     remaining_advancement > (remaining_0 + remaining_1) * (height - 1))
    {
      return 0;
    }

  u64 key = (u64(item) << 24) | (u64(remaining_0) << 19) |
            (u64(remaining_1) << 14) | (u64(remaining_advancement) << 1) |
            u64(occupied);
  auto memo_iter = memo.find(key);
  if(memo_iter != memo.end())
    {
      return memo_iter->second;
    }

  u32 low = build_recursive(item + 1, remaining_0, remaining_1,
                            remaining_advancement, side == 0 ? occupied : 0);
  u32 high = 0;
  bool allowed = !(side == 1 && occupied);
  int rank = cell / width;
  if(side == 0 && rank == height - 1)
    {
      allowed = false;
    }
  if(side == 1 && rank == 0)
    {
      allowed = false;
    }

  if(allowed)
    {
      int next_0 = remaining_0 - (side == 0 ? 1 : 0);
      int next_1 = remaining_1 - (side == 1 ? 1 : 0);
      int next_advancement = remaining_advancement - advancement(side, cell);
      if(next_0 >= 0 && next_1 >= 0 && next_advancement >= 0)
        {
          high = build_recursive(item + 1, next_0, next_1,
                                 next_advancement, side == 0 ? 1 : 0);
        }
    }

  u32 output = low;
  if(high != 0)
    {
      if(low >= (u32(1) << 28) || high >= (u32(1) << 28))
        {
          throw std::overflow_error("dense-table ZDD node identifier exceeds 28 bits");
        }
      u64 unique_key = (u64(item) << 56) | (u64(low) << 28) | u64(high);
      auto unique_iter = unique.find(unique_key);
      if(unique_iter != unique.end())
        {
          output = unique_iter->second;
        }
      else
        {
          if(var.size() > std::numeric_limits<u32>::max())
            {
              throw std::overflow_error("dense-table ZDD has too many nodes");
            }
          output = static_cast<u32>(var.size());
          var.push_back(static_cast<u8>(item));
          lo.push_back(low);
          hi.push_back(high);
          unique.emplace(unique_key, output);
        }
    }

  memo.emplace(key, output);
  return output;
}

void DenseBreakthroughTable::Forest::build()
{
  var.assign(2, static_cast<u8>(cells * 2));
  lo.assign(2, 0);
  hi.assign(2, 0);

  for(int count_0 = 1; count_0 <= pieces_initial; ++count_0)
    {
      for(int count_1 = 1; count_1 <= pieces_initial; ++count_1)
        {
          int advancement_max = (count_0 + count_1) * (height - 2);
          for(int advancement_sum = 0;
              advancement_sum <= advancement_max;
              ++advancement_sum)
            {
              u32 root = build_recursive(0, count_0, count_1,
                                         advancement_sum, 0);
              if(root != 0)
                {
                  roots[{count_0, count_1, advancement_sum}] = root;
                }
            }
        }
    }

  memo.clear();
  unique.clear();

  std::vector<u64> counts_by_node(var.size());
  counts_by_node[0] = 0;
  counts_by_node[1] = 1;
  for(size_t i = 2; i < var.size(); ++i)
    {
      counts_by_node[i] = counts_by_node[lo[i]] + counts_by_node[hi[i]];
    }

  count_lo.assign(var.size(), 0);
  for(size_t i = 2; i < var.size(); ++i)
    {
      count_lo[i] = counts_by_node[lo[i]];
    }
  for(const auto& [key, root] : roots)
    {
      counts[key] = counts_by_node[root];
    }
}

DenseBreakthroughTable::u64
DenseBreakthroughTable::Forest::rank(u32 root, u64 pieces_0, u64 pieces_1) const
{
  u32 node = root;
  u64 output = 0;
  while(node > 1)
    {
      int cell = var[node] / 2;
      int side = var[node] % 2;
      u64 pieces = side == 0 ? pieces_0 : pieces_1;
      bool set = ((pieces >> cell) & 1U) != 0;
      if(set)
        {
          output += count_lo[node];
          node = hi[node];
        }
      else
        {
          node = lo[node];
        }
    }
  return node == 1 ? output : std::numeric_limits<u64>::max();
}

DenseBreakthroughTable::DenseBreakthroughTable(int width_in,
                                               int height_in,
                                               std::string directory_in)
  : width(width_in),
    height(height_in),
    cells(width_in * height_in),
    directory(std::move(directory_in)),
    forest(width_in, height_in)
{
  if(width <= 0 || height < 4 || cells > 64)
    {
      throw std::invalid_argument("unsupported dense Breakthrough board dimensions");
    }
  forest.build();
}

int DenseBreakthroughTable::query(const std::vector<int>& position,
                                  int side_to_move) const
{
  if(position.size() != size_t(cells) || side_to_move < 0 || side_to_move > 1)
    {
      throw std::invalid_argument("invalid dense-table query");
    }

  u64 pieces_0 = 0;
  u64 pieces_1 = 0;
  int advancement_sum = 0;
  for(int cell = 0; cell < cells; ++cell)
    {
      u64 bit = u64(1) << cell;
      if(position[cell] == 1)
        {
          pieces_0 |= bit;
          advancement_sum += forest.advancement(0, cell);
        }
      else if(position[cell] == 2)
        {
          pieces_1 |= bit;
          advancement_sum += forest.advancement(1, cell);
        }
      else if(position[cell] != 0)
        {
          throw std::invalid_argument("invalid dense-table square value");
        }
    }

  int count_0 = std::popcount(pieces_0);
  int count_1 = std::popcount(pieces_1);
  std::array<int, 3> key = {count_0, count_1, advancement_sum};
  auto root_iter = forest.roots.find(key);
  auto count_iter = forest.counts.find(key);
  if(root_iter == forest.roots.end() || count_iter == forest.counts.end())
    {
      throw std::runtime_error("position is outside the dense table domain");
    }

  u64 configuration_rank = forest.rank(root_iter->second, pieces_0, pieces_1);
  if(configuration_rank == std::numeric_limits<u64>::max())
    {
      throw std::runtime_error("could not rank position in dense table");
    }
  u64 state_rank = configuration_rank * 2 + u64(side_to_move);
  u64 states = count_iter->second * 2;

  std::string path = std::format(
    "{:s}/bt{:d}x{:d}_s{:02d}_{:02d}_{:03d}.bin",
    directory, width, height, count_0, count_1, advancement_sum);
  int descriptor = ::open(path.c_str(), O_RDONLY);
  if(descriptor < 0)
    {
      throw std::runtime_error("could not open dense slab " + path + ": " +
                               std::strerror(errno));
    }

  u64 header[4];
  ssize_t header_read = ::pread(descriptor, header, sizeof header, 0);
  if(header_read != ssize_t(sizeof header) ||
     header[0] != 0x4254534c41420001ULL ||
     header[1] != ((u64(width) << 8) | u64(height)) ||
     header[2] != ((u64(count_0) << 32) | (u64(count_1) << 16) |
                   u64(advancement_sum)) ||
     header[3] != states)
    {
      ::close(descriptor);
      throw std::runtime_error("invalid dense slab header: " + path);
    }

  u8 byte = 0;
  off_t offset = static_cast<off_t>(sizeof header + (state_rank >> 3));
  ssize_t byte_read = ::pread(descriptor, &byte, 1, offset);
  int close_result = ::close(descriptor);
  if(byte_read != 1 || close_result != 0)
    {
      throw std::runtime_error("could not read dense slab bit: " + path);
    }
  return (byte >> (state_rank & 7)) & 1U;
}
