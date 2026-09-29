#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "DFA.h"
#include "DenseBreakthroughTable.h"
#include "Game.h"
#include "WDLTablebase.h"
#include "test_utils.h"

namespace
{

struct Position
{
  std::vector<int> board;
  int side_to_move;
};

std::pair<int, int> parse_dimensions(const std::string& game_name)
{
  int width = 0;
  int height = 0;
  if(std::sscanf(game_name.c_str(), "breakthrough_%dx%d", &width, &height) != 2 ||
     game_name != std::format("breakthrough_{:d}x{:d}", width, height))
    {
      throw std::runtime_error("dense validation requires breakthrough_WxH");
    }
  return {width, height};
}

std::vector<int> initial_board(int width, int height)
{
  std::vector<int> board(size_t(width * height), 0);
  for(int row = 0; row < 2; ++row)
    {
      for(int column = 0; column < width; ++column)
        {
          board[size_t(row * width + column)] = 1;
        }
    }
  for(int row = height - 2; row < height; ++row)
    {
      for(int column = 0; column < width; ++column)
        {
          board[size_t(row * width + column)] = 2;
        }
    }
  return board;
}

bool terminal(const std::vector<int>& board, int width, int height)
{
  bool found_0 = false;
  bool found_1 = false;
  for(int cell = 0; cell < width * height; ++cell)
    {
      int row = cell / width;
      if(board[size_t(cell)] == 1)
        {
          found_0 = true;
          if(row == height - 1)
            {
              return true;
            }
        }
      else if(board[size_t(cell)] == 2)
        {
          found_1 = true;
          if(row == 0)
            {
              return true;
            }
        }
    }
  return !found_0 || !found_1;
}

std::vector<std::vector<int>> moves(const Position& position,
                                    int width,
                                    int height)
{
  std::vector<std::vector<int>> output;
  int friendly = 1 + position.side_to_move;
  int hostile = 2 - position.side_to_move;
  int row_delta = position.side_to_move == 0 ? 1 : -1;

  for(int from = 0; from < width * height; ++from)
    {
      if(position.board[size_t(from)] != friendly)
        {
          continue;
        }
      int row_from = from / width;
      int column_from = from % width;
      int row_to = row_from + row_delta;
      if(row_to < 0 || row_to >= height)
        {
          continue;
        }

      for(int column_delta = -1; column_delta <= 1; ++column_delta)
        {
          int column_to = column_from + column_delta;
          if(column_to < 0 || column_to >= width)
            {
              continue;
            }
          int to = row_to * width + column_to;
          int target = position.board[size_t(to)];
          if(target == friendly || (column_delta == 0 && target == hostile))
            {
              continue;
            }

          std::vector<int> board = position.board;
          board[size_t(from)] = 0;
          board[size_t(to)] = friendly;
          output.push_back(std::move(board));
        }
    }
  return output;
}

std::string board_string(const std::vector<int>& board, int width)
{
  std::string output;
  for(size_t i = 0; i < board.size(); ++i)
    {
      output.push_back(board[i] == 0 ? '.' : (board[i] == 1 ? 'x' : 'o'));
      if((i + 1) % size_t(width) == 0 && i + 1 < board.size())
        {
          output.push_back('/');
        }
    }
  return output;
}

Position random_reachable_position(int width,
                                   int height,
                                   std::mt19937_64& random)
{
  Position current{initial_board(width, height), 0};
  std::vector<Position> path;
  while(!terminal(current.board, width, height))
    {
      path.push_back(current);
      std::vector<std::vector<int>> next_boards = moves(current, width, height);
      if(next_boards.empty())
        {
          break;
        }
      size_t choice = size_t(random() % next_boards.size());
      current.board = std::move(next_boards[choice]);
      current.side_to_move = 1 - current.side_to_move;
    }

  if(path.empty())
    {
      throw std::runtime_error("random playout had no nonterminal positions");
    }
  return path[size_t(random() % path.size())];
}

} // namespace

int main(int argc, char **argv)
{
  try
    {
      if(argc < 5 || argc > 6)
        {
          std::cerr << "usage: " << argv[0]
                    << " GAME_NAME MANIFEST DENSE_DIR SAMPLES [SEED]\n";
          return 1;
        }

      std::string game_name(argv[1]);
      std::string manifest_path(argv[2]);
      std::string dense_directory(argv[3]);
      uint64_t samples = std::stoull(argv[4]);
      uint64_t seed = argc == 6 ? std::stoull(argv[5]) : 1;
      if(samples == 0)
        {
          throw std::runtime_error("SAMPLES must be positive");
        }

      auto [width, height] = parse_dimensions(game_name);
      const std::unique_ptr<Game> game(get_game(game_name));
      WDLTablebase tablebase(*game, manifest_path);
      DenseBreakthroughTable dense(width, height, dense_directory);
      std::mt19937_64 random(seed);

      uint64_t wins = 0;
      uint64_t losses = 0;
      for(uint64_t sample = 0; sample < samples; ++sample)
        {
          Position position = sample == 0
            ? Position{initial_board(width, height), 0}
            : random_reachable_position(width, height, random);
          DFAString dfa_position(game->get_shape(), position.board);
          WDLValue compressed = tablebase.query(dfa_position, position.side_to_move);
          if(compressed == WDLValue::unreachable)
            {
              throw std::runtime_error(
                "compressed table rejected reachable position " +
                board_string(position.board, width));
            }
          int dense_value = dense.query(position.board, position.side_to_move);
          int compressed_value = compressed == WDLValue::win ? 1 : 0;
          if(dense_value != compressed_value)
            {
              throw std::runtime_error(
                std::format("WDL mismatch at sample {:d}, side {:d}: compressed={:s}, "
                            "dense={:s}, board={:s}",
                            sample, position.side_to_move,
                            wdl_value_string(compressed),
                            dense_value ? "WIN" : "LOSS",
                            board_string(position.board, width)));
            }

          wins += dense_value != 0 ? 1U : 0U;
          losses += dense_value == 0 ? 1U : 0U;
          if((sample + 1) % 10000 == 0)
            {
              std::cout << "checked " << sample + 1 << " positions" << std::endl;
            }
        }

      std::cout << "dense cross-validation passed: " << samples
                << " reachable nonterminal positions, " << wins << " wins, "
                << losses << " losses, seed " << seed << std::endl;
      return 0;
    }
  catch(const std::exception& error)
    {
      std::cerr << "validate_wdl_tablebase_dense: " << error.what() << std::endl;
      return 1;
    }
}
