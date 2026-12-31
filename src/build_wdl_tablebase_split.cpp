// build_wdl_tablebase_split.cpp
//
// WDL tablebase of a solved game with the winning positions of each
// side in several DFAs instead of one (format compressed-dfa-wdl-v2).
//
// build_wdl_tablebase makes one winning DFA per side: the union of the
// exact-ply winning sets. For Breakthrough 4x13 that DFA would have
// layers of more than 2^32 states, which a dfa_state_t cannot number.
// Here the winning positions are partitioned by the top row of the
// board: which of its squares hold a side-0 piece. A part's DFA is
// the union over the plies of (winning set of the ply) intersected
// with the part's mask, so nothing larger than a part is ever built.
// Restricting a set by a prefix of the board keeps every layer of its
// minimal DFA within the layer of the whole set's DFA, and the parts
// share few states with each other, so together they are not much
// larger than the one DFA would have been.
//
// usage: build_wdl_tablebase_split GAME_NAME FIRST_EMPTY_PLY BACKWARD_PLY_MAX COMMAND [ARGS]
//
//   split SIDE        the pieces: for every ply of SIDE and every part,
//                     the ply's winning set intersected with the part's
//                     mask, saved under a name. Pieces that are already
//                     saved are skipped, so the command can be run again
//                     after an interruption. A winning set that is not
//                     on the run's own disk (moved to cold storage) is
//                     read through once before it is used.
//   union SIDE PART   the part's winning DFA: the union of its pieces,
//                     saved under a name. PART is a part's name.
//   manifest          the reachable DFAs and the v2 manifest. Needs all
//                     parts of both sides.
//   check             for testing on boards that also have a v1
//                     tablebase: the union of each side's parts must be
//                     the v1 winning DFA.
//   parts             prints the parts and their top rows.
//
// Parts: by default the number of side-0 pieces in the top row: x0
// (none), x1 (one), x2plus (two or more). DFA_GAMES_TB_PARTS replaces
// them: "name=pattern,pattern;name=pattern;name=rest", patterns of
// board-width characters, 'x' for a side-0 piece and '-' for anything
// else; "rest" takes every pattern not named. Every pattern must be in
// exactly one part.

#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "DFAUtil.h"
#include "Game.h"
#include "WDLTablebase.h"
#include "test_utils.h"

namespace
{

struct Part
{
  std::string name;
  // bit i set: square i of the top row holds a side-0 piece
  std::vector<int> patterns;
  shared_dfa_ptr mask;
};

std::string pattern_string(int pattern, int width)
{
  std::string output;
  for(int i = 0; i < width; ++i)
    {
      output += ((pattern >> i) & 1) ? 'x' : '-';
    }
  return output;
}

std::string top_rows_string(const Part& part, int width)
{
  std::string output;
  for(int pattern : part.patterns)
    {
      if(!output.empty())
        {
          output += ",";
        }
      output += pattern_string(pattern, width);
    }
  return output;
}

int board_width(const std::string& game_name)
{
  // breakthrough_WxH
  size_t underscore = game_name.find('_');
  size_t cross = game_name.find('x', underscore);
  if((underscore == std::string::npos) || (cross == std::string::npos) ||
     !game_name.starts_with("breakthrough_"))
    {
      throw std::runtime_error("only breakthrough_WxH games have a top-row split");
    }
  return std::stoi(game_name.substr(underscore + 1, cross - underscore - 1));
}

std::vector<Part> make_parts(const Game& game, int width)
{
  const dfa_shape_t& shape = game.get_shape();
  const int pattern_count = 1 << width;

  std::vector<Part> parts;
  const char *env = std::getenv("DFA_GAMES_TB_PARTS");
  if(!env)
    {
      parts.resize(3);
      parts[0].name = "x0";
      parts[1].name = "x1";
      parts[2].name = "x2plus";
      for(int pattern = 0; pattern < pattern_count; ++pattern)
        {
          int count = __builtin_popcount(pattern);
          parts[std::min(count, 2)].patterns.push_back(pattern);
        }
    }
  else
    {
      std::vector<bool> taken(pattern_count, false);
      int rest_part = -1;
      std::stringstream all(env);
      std::string spec;
      while(std::getline(all, spec, ';'))
        {
          size_t equals = spec.find('=');
          if((equals == std::string::npos) || (equals == 0))
            {
              throw std::runtime_error("DFA_GAMES_TB_PARTS: expected name=patterns in \"" + spec + "\"");
            }
          Part part;
          part.name = spec.substr(0, equals);
          for(char c : part.name)
            {
              if(!std::isalnum(static_cast<unsigned char>(c)))
                {
                  throw std::runtime_error("DFA_GAMES_TB_PARTS: part names are letters and digits");
                }
            }
          std::stringstream patterns(spec.substr(equals + 1));
          std::string text;
          while(std::getline(patterns, text, ','))
            {
              if(text == "rest")
                {
                  if(rest_part >= 0)
                    {
                      throw std::runtime_error("DFA_GAMES_TB_PARTS: more than one rest");
                    }
                  rest_part = int(parts.size());
                  continue;
                }
              if(int(text.size()) != width)
                {
                  throw std::runtime_error("DFA_GAMES_TB_PARTS: pattern \"" + text + "\" does not have the board's width");
                }
              int pattern = 0;
              for(int i = 0; i < width; ++i)
                {
                  if(text[i] == 'x')
                    {
                      pattern |= 1 << i;
                    }
                  else if(text[i] != '-')
                    {
                      throw std::runtime_error("DFA_GAMES_TB_PARTS: patterns are made of x and -");
                    }
                }
              if(taken[pattern])
                {
                  throw std::runtime_error("DFA_GAMES_TB_PARTS: pattern \"" + text + "\" is in two parts");
                }
              taken[pattern] = true;
              part.patterns.push_back(pattern);
            }
          parts.push_back(part);
        }
      for(int pattern = 0; pattern < pattern_count; ++pattern)
        {
          if(!taken[pattern])
            {
              if(rest_part < 0)
                {
                  throw std::runtime_error("DFA_GAMES_TB_PARTS: pattern \"" + pattern_string(pattern, width) + "\" is in no part");
                }
              parts[rest_part].patterns.push_back(pattern);
            }
        }
    }

  std::set<std::string> names;
  for(Part& part : parts)
    {
      if(part.patterns.empty())
        {
          throw std::runtime_error("part " + part.name + " has no top rows");
        }
      if(!names.insert(part.name).second)
        {
          throw std::runtime_error("two parts are named " + part.name);
        }

      std::vector<shared_dfa_ptr> rows;
      for(int pattern : part.patterns)
        {
          std::vector<shared_dfa_ptr> squares;
          for(int i = 0; i < width; ++i)
            {
              // not get_count_character(shape, 1, 1, 1, i, i) for a
              // piece on the square: with a count of one or more and
              // a first layer after layer 0, CountCharacterDFA has
              // states that nothing leads to, get_linear_bound()
              // counts them in, and get_intersection() then takes
              // the DFA for a superset of sets that it is not (the
              // check below caught that). BreakthroughGame only
              // uses the count of zero, which has no such states.
              if((pattern >> i) & 1)
                {
                  squares.push_back(DFAUtil::get_fixed(shape, i, 1));
                }
              else
                {
                  squares.push_back(DFAUtil::get_count_character(shape, 1, 0, 0, i, i));
                }
            }
          rows.push_back(DFAUtil::get_intersection_vector(shape, squares));
        }
      part.mask = DFAUtil::get_union_vector(shape, rows);
    }

  // the masks must be a partition of all boards. every top row is
  // tried against every mask (3^width of them, the rest of the board
  // empty: the masks do not look at it).
  for(const Part& part : parts)
    {
      // the unions above leave their results unmapped
      part.mask->mmap();
    }
  int rows = 1;
  for(int i = 0; i < width; ++i)
    {
      rows *= 3;
    }
  for(int row = 0; row < rows; ++row)
    {
      std::vector<int> characters(shape.size(), 0);
      int pattern = 0;
      for(int i = 0, rest = row; i < width; ++i, rest /= 3)
        {
          characters[i] = rest % 3;
          if(characters[i] == 1)
            {
              pattern |= 1 << i;
            }
        }
      DFAString position(shape, characters);
      for(const Part& part : parts)
        {
          bool expected = false;
          for(int p : part.patterns)
            {
              expected = expected || (p == pattern);
            }
          if(part.mask->contains(position) != expected)
            {
              std::string row_text;
              for(int i = 0; i < width; ++i)
                {
                  row_text += ".xo"[characters[i]];
                }
              throw std::logic_error("mask of part " + part.name + " is wrong for the top row " + row_text +
                                     (expected ? " (should have it)" : " (should not have it)"));
            }
        }
    }

  return parts;
}

std::string forward_name(int ply)
{
  return std::format("forward,ply={:03d}", ply);
}

std::string solved_name(int forward_ply_max,
                        int backward_ply_max,
                        int ply,
                        const std::string& result)
{
  return std::format(
    "forward_backward,forward_ply_max={:03d},backward_ply_max={:03d},ply={:03d},{:s}",
    forward_ply_max, backward_ply_max, ply, result);
}

std::string piece_name(const std::string& prefix, int side, const std::string& part, int ply)
{
  return std::format("{:s},side={:d},part={:s},ply={:03d},winning", prefix, side, part, ply);
}

std::string part_name(const std::string& prefix, int side, const std::string& part)
{
  return std::format("{:s},side={:d},part={:s},winning", prefix, side, part);
}

shared_dfa_ptr load_required(const Game& game, const std::string& name)
{
  shared_dfa_ptr output = game.load_by_name(name);
  if(!output)
    {
      throw std::runtime_error("missing required DFA: " + game.get_name() + "/" + name);
    }
  return output;
}

// reads the files of a saved DFA from start to end if they are not on
// the run's own disk, so that they are in the page cache when the DFA
// is worked on: its layers are then read in an order that a spinning
// disk is slow at.
void read_through_if_remote(const std::string& game_name, const std::string& name)
{
  namespace fs = std::filesystem;
  std::error_code error;
  fs::path directory = fs::canonical(fs::path("scratch") / game_name / name, error);
  if(error)
    {
      return;
    }
  fs::path scratch = fs::canonical("scratch", error);
  if(error)
    {
      return;
    }
  fs::path relative = directory.lexically_relative(scratch);
  if(!relative.empty() && (*relative.begin() != ".."))
    {
      return;
    }

  auto start = std::chrono::steady_clock::now();
  size_t total = 0;
  std::vector<char> buffer(size_t(16) << 20);
  for(const fs::directory_entry& entry : fs::directory_iterator(directory))
    {
      if(!entry.is_regular_file())
        {
          continue;
        }
      int fd = ::open(entry.path().c_str(), O_RDONLY);
      if(fd < 0)
        {
          continue;
        }
      ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
      while(true)
        {
          ssize_t got = ::read(fd, buffer.data(), buffer.size());
          if(got <= 0)
            {
              break;
            }
          total += size_t(got);
        }
      ::close(fd);
    }
  double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::cout << std::format("read through {:s}: {:.1f} GiB in {:.0f} s", directory.string(), double(total) / double(size_t(1) << 30), seconds) << std::endl;
}

} // namespace

int main(int argc, char **argv)
{
  try
    {
      if(argc < 5)
        {
          std::cerr << "usage: " << argv[0]
                    << " GAME_NAME FIRST_EMPTY_PLY BACKWARD_PLY_MAX split SIDE | union SIDE PART | manifest | check | parts\n";
          return 1;
        }

      std::string game_name(argv[1]);
      int first_empty_ply = std::stoi(argv[2]);
      int backward_ply_max = std::stoi(argv[3]);
      std::string command(argv[4]);
      if(first_empty_ply <= 0 || backward_ply_max < 0)
        {
          throw std::runtime_error("invalid ply argument");
        }
      int forward_ply_max = first_empty_ply - 1;

      const std::unique_ptr<Game> game(get_game(game_name));
      const dfa_shape_t& shape = game->get_shape();
      const int width = board_width(game_name);
      std::vector<Part> parts = make_parts(*game, width);
      std::string prefix = wdl_tablebase_v2_prefix(first_empty_ply, backward_ply_max);

      auto side_argument = [&](int index)
      {
        if(argc <= index)
          {
            throw std::runtime_error("missing SIDE");
          }
        int side = std::stoi(argv[index]);
        if((side != 0) && (side != 1))
          {
            throw std::runtime_error("SIDE must be 0 or 1");
          }
        return side;
      };

      if(command == "parts")
        {
          for(const Part& part : parts)
            {
              std::cout << part.name << " " << top_rows_string(part, width) << std::endl;
            }
          return 0;
        }

      if(command == "split")
        {
          int side = side_argument(5);
          // a part that is already built needs no pieces (they are
          // deleted once the part is there)
          std::vector<Part> parts_todo;
          for(const Part& part : parts)
            {
              if(game->load_by_name(part_name(prefix, side, part.name)))
                {
                  std::cout << "SPLIT side " << side << ": part " << part.name << " is already built" << std::endl;
                }
              else
                {
                  parts_todo.push_back(part);
                }
            }
          for(int ply = side; ply <= forward_ply_max; ply += 2)
            {
              bool all_saved = true;
              for(const Part& part : parts_todo)
                {
                  if(!game->load_by_name(piece_name(prefix, side, part.name, ply)))
                    {
                      all_saved = false;
                    }
                }
              if(all_saved)
                {
                  continue;
                }

              std::string winning_name = solved_name(forward_ply_max, backward_ply_max, ply, "winning");
              shared_dfa_ptr unknown = load_required(*game, solved_name(forward_ply_max, backward_ply_max, ply, "unknown"));
              if(!unknown->is_constant(false))
                {
                  throw std::runtime_error("solution is incomplete: unknown positions remain at ply " + std::to_string(ply));
                }
              shared_dfa_ptr winning = load_required(*game, winning_name);
              if(!winning->is_constant(false) && !winning->is_constant(true))
                {
                  // mapped before it is read, so that a process that
                  // drops page cache of DFAs nobody has mapped
                  // (memguard.py) leaves it alone
                  winning->mmap();
                  read_through_if_remote(game_name, winning_name);
                }

              std::ostringstream summary;
              summary << "SPLIT ply " << ply << ": " << winning->states() << " states";
              size_t pieces_states = 0;
              for(const Part& part : parts_todo)
                {
                  shared_dfa_ptr piece = DFAUtil::load_or_build(shape,
                                                                game_name + "/" + piece_name(prefix, side, part.name, ply),
                                                                [&]()
                                                                {
                                                                  return DFAUtil::get_intersection(winning, part.mask);
                                                                });
                  summary << " " << part.name << " " << piece->states();
                  pieces_states += piece->states();
                  piece->munmap();
                }
              std::cout << summary.str() << " sum " << pieces_states << std::endl;
              winning->munmap();
            }
          std::cout << "SPLIT DONE side " << side << std::endl;
          return 0;
        }

      if(command == "union")
        {
          int side = side_argument(5);
          if(argc <= 6)
            {
              throw std::runtime_error("missing PART");
            }
          std::string wanted(argv[6]);
          const Part *part = nullptr;
          for(const Part& candidate : parts)
            {
              if(candidate.name == wanted)
                {
                  part = &candidate;
                }
            }
          if(!part)
            {
              throw std::runtime_error("no part named " + wanted);
            }

          shared_dfa_ptr output = DFAUtil::load_or_build(shape,
                                                         game_name + "/" + part_name(prefix, side, part->name),
                                                         [&]()
                                                         {
                                                           std::vector<shared_dfa_ptr> pieces;
                                                           for(int ply = side; ply <= forward_ply_max; ply += 2)
                                                             {
                                                               pieces.push_back(load_required(*game, piece_name(prefix, side, part->name, ply)));
                                                             }
                                                           return DFAUtil::get_union_vector(shape, pieces);
                                                         });
          std::cout << "PART side " << side << " " << part->name << ": " << DFAUtil::quick_stats(output)
                    << " hash " << output->get_hash() << std::endl;
          return 0;
        }

      if(command == "manifest")
        {
          WDLTablebaseManifest manifest;
          manifest.format = "compressed-dfa-wdl-v2";
          manifest.game = game_name;
          manifest.first_empty_ply = first_empty_ply;
          manifest.backward_ply_max = backward_ply_max;
          manifest.domain = "reachable-from-standard-initial-position";

          shared_dfa_ptr first_empty = load_required(*game, forward_name(first_empty_ply));
          if(!first_empty->is_constant(false))
            {
              throw std::runtime_error("FIRST_EMPTY_PLY is not an empty reachable set");
            }

          for(int side = 0; side < 2; ++side)
            {
              // every part must be there before anything is built
              std::vector<shared_dfa_ptr> winning;
              for(const Part& part : parts)
                {
                  winning.push_back(load_required(*game, part_name(prefix, side, part.name)));
                }

              std::cout << "building reachable union for side " << side << std::endl;
              std::string reachable_source = std::format("reachable,first_empty_ply={:03d},side_to_move={:d}", first_empty_ply, side);
              shared_dfa_ptr reachable = game->load_by_name(reachable_source);
              if(!reachable)
                {
                  std::vector<shared_dfa_ptr> reachable_plies;
                  for(int ply = side; ply <= forward_ply_max; ply += 2)
                    {
                      reachable_plies.push_back(load_required(*game, forward_name(ply)));
                    }
                  reachable = DFAUtil::get_union_vector(shape, reachable_plies);
                }
              reachable->save(game_name + "/" + std::format("{:s},side={:d},reachable", prefix, side));
              manifest.reachable_hash[side] = reachable->get_hash();
              std::cout << "side " << side << " reachable: " << DFAUtil::quick_stats(reachable) << std::endl;

              for(size_t i = 0; i < parts.size(); ++i)
                {
                  manifest.winning_hashes[side].push_back(winning[i]->get_hash());
                  manifest.winning_part_names[side].push_back(parts[i].name);
                  manifest.winning_part_top_rows[side].push_back(top_rows_string(parts[i], width));
                  std::cout << "side " << side << " winning " << parts[i].name << ": " << winning[i]->states() << " states" << std::endl;
                }
            }

          std::string manifest_path = wdl_tablebase_v2_manifest_path(game_name, first_empty_ply, backward_ply_max);
          manifest.save(manifest_path);
          std::cout << "saved tablebase manifest: " << manifest_path << std::endl;
          return 0;
        }

      if(command == "check")
        {
          WDLTablebaseManifest v1 = WDLTablebaseManifest::load(wdl_tablebase_manifest_path(game_name, first_empty_ply, backward_ply_max));
          bool all_match = true;
          for(int side = 0; side < 2; ++side)
            {
              std::vector<shared_dfa_ptr> winning;
              size_t states = 0;
              for(const Part& part : parts)
                {
                  winning.push_back(load_required(*game, part_name(prefix, side, part.name)));
                  states += winning.back()->states();
                }
              for(size_t i = 0; i < winning.size(); ++i)
                {
                  for(size_t j = i + 1; j < winning.size(); ++j)
                    {
                      if(!DFAUtil::get_intersection(winning[i], winning[j])->is_constant(false))
                        {
                          std::cout << "side " << side << ": parts " << parts[i].name << " and " << parts[j].name << " OVERLAP" << std::endl;
                          all_match = false;
                        }
                    }
                }
              shared_dfa_ptr whole = DFAUtil::get_union_vector(shape, winning);
              shared_dfa_ptr expected = load_required(*game, std::format("{:s},side={:d},winning", wdl_tablebase_prefix(first_empty_ply, backward_ply_max), side));
              bool match = (whole->get_hash() == v1.winning_hash[side]) && (whole->get_hash() == expected->get_hash());
              std::cout << "side " << side << ": union of parts " << whole->get_hash() << " (" << whole->states() << " states, parts "
                        << states << " states), v1 winning " << v1.winning_hash[side] << " (" << expected->states() << " states): "
                        << (match ? "MATCH" : "MISMATCH") << std::endl;
              all_match = all_match && match;
            }
          std::cout << (all_match ? "CHECK PASSED" : "CHECK FAILED") << std::endl;
          return all_match ? 0 : 1;
        }

      throw std::runtime_error("unknown command: " + command);
    }
  catch(const std::exception& error)
    {
      std::cerr << "build_wdl_tablebase_split: " << error.what() << std::endl;
      return 1;
    }
}
