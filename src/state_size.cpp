// state_size.cpp
//
// Count distinct states reachable from a game's initial position. The cached
// forward DFAs contain boards reached after exactly N ply. Since side-to-move
// is implied by ply parity, the exact state-space size is:
//
//   |union(even forward plies)| + |union(odd forward plies)|
//
// A board occurring at multiple plies of the same parity is counted once. A
// board occurring with both sides to move is correctly counted twice.

#include <cmath>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "DFAUtil.h"
#include "Game.h"
#include "test_utils.h"

namespace
{

constexpr uint64_t max_exact_double_integer = uint64_t(1) << 53;

uint64_t add_checked(uint64_t left, uint64_t right)
{
  if(right > std::numeric_limits<uint64_t>::max() - left)
    {
      throw std::overflow_error("reachable-position count exceeds uint64_t");
    }
  return left + right;
}

uint64_t count_exact(double count)
{
  if(!std::isfinite(count) || count < 0.0 || count > double(max_exact_double_integer) ||
     std::floor(count) != count)
    {
      throw std::runtime_error("DFA cardinality is not an exactly representable integer");
    }
  return static_cast<uint64_t>(count);
}

uint64_t get_board_universe_size(const dfa_shape_t& shape)
{
  uint64_t size = 1;
  for(int alphabet_size : shape)
    {
      if(alphabet_size <= 0 ||
         size > std::numeric_limits<uint64_t>::max() / uint64_t(alphabet_size))
        {
          throw std::overflow_error("board universe exceeds uint64_t");
        }
      size *= uint64_t(alphabet_size);
    }
  return size;
}

void save_reachable_union(const std::string& game_name,
                          int first_empty_ply,
                          int side_to_move,
                          shared_dfa_ptr positions)
{
  std::string name = std::format(
    "{:s}/reachable,first_empty_ply={:03d},side_to_move={:d}",
    game_name,
    first_empty_ply,
    side_to_move);
  positions->save(name);
  std::cout << "saved " << name << " => " << positions->get_hash() << std::endl;
}

void print_usage(const char *program)
{
  std::cerr << "usage: " << program
            << " GAME_NAME [--include-board-union]" << std::endl;
}

} // namespace

int main(int argc, char **argv)
{
  if(argc < 2 || argc > 3)
    {
      print_usage(argv[0]);
      return 1;
    }

  bool include_board_union = false;
  if(argc == 3)
    {
      if(std::string(argv[2]) != "--include-board-union")
        {
          print_usage(argv[0]);
          return 1;
        }
      include_board_union = true;
    }

  std::string game_name(argv[1]);
  const std::unique_ptr<Game> game(get_game(game_name));
  const dfa_shape_t& shape = game->get_shape();

  uint64_t board_universe_size = get_board_universe_size(shape);
  if(board_universe_size > max_exact_double_integer ||
     board_universe_size > max_exact_double_integer / 2)
    {
      std::cerr << "board universe is too large for an exact board-plus-side "
                << "count using DFA::size(): " << board_universe_size << std::endl;
      return 1;
    }

  std::vector<shared_dfa_ptr> forward_by_side[2];
  uint64_t sum_per_ply = 0;
  int first_empty_ply = -1;

  for(int ply = 0; ; ++ply)
    {
      std::string dfa_name = std::format("forward,ply={:03d}", ply);
      shared_dfa_ptr positions = game->load_by_name(dfa_name);
      if(!positions)
        {
          std::cerr << "missing " << game_name << "/" << dfa_name << std::endl;
          std::cerr << "the forward enumeration is not proven complete; run "
                    << "build_forward through the first empty ply" << std::endl;
          return 1;
        }

      uint64_t ply_count = count_exact(positions->size());
      std::cout << dfa_name << " => " << positions->states() << " DFA states, "
                << ply_count << " positions" << std::endl;

      if(ply_count == 0)
        {
          if(!positions->is_constant(false))
            {
              throw std::runtime_error("zero-sized forward DFA is not rejecting");
            }
          first_empty_ply = ply;
          break;
        }

      sum_per_ply = add_checked(sum_per_ply, ply_count);
      forward_by_side[ply % 2].push_back(positions);
    }

  if(first_empty_ply <= 0 || forward_by_side[0].empty())
    {
      throw std::runtime_error("invalid forward enumeration");
    }

  std::cout << "first empty ply = " << first_empty_ply << std::endl;
  std::cout << "unioning " << forward_by_side[0].size()
            << " even-ply DFAs..." << std::endl;
  shared_dfa_ptr reachable_side_0 =
    DFAUtil::get_union_vector(shape, forward_by_side[0]);

  std::cout << "unioning " << forward_by_side[1].size()
            << " odd-ply DFAs..." << std::endl;
  shared_dfa_ptr reachable_side_1 =
    DFAUtil::get_union_vector(shape, forward_by_side[1]);

  uint64_t side_0_count = count_exact(reachable_side_0->size());
  uint64_t side_1_count = count_exact(reachable_side_1->size());
  uint64_t state_count = add_checked(side_0_count, side_1_count);

  save_reachable_union(game_name, first_empty_ply, 0, reachable_side_0);
  save_reachable_union(game_name, first_empty_ply, 1, reachable_side_1);

  std::cout << std::endl;
  std::cout << "game                                      = " << game_name << std::endl;
  std::cout << "last nonempty ply                         = "
            << first_empty_ply - 1 << std::endl;
  std::cout << "sum of per-ply positions (upper bound)    = "
            << sum_per_ply << std::endl;
  std::cout << "distinct states, player 0 to move         = "
            << side_0_count << std::endl;
  std::cout << "distinct states, player 1 to move         = "
            << side_1_count << std::endl;
  std::cout << "exact reachable states (board + side)     = "
            << state_count << std::endl;

  if(include_board_union)
    {
      std::cout << "unioning both side-to-move sets..." << std::endl;
      shared_dfa_ptr reachable_boards =
        DFAUtil::get_union(reachable_side_0, reachable_side_1);
      uint64_t board_count = count_exact(reachable_boards->size());
      std::cout << "distinct reachable boards (ignoring side) = "
                << board_count << std::endl;
    }

  return 0;
}
