#ifndef WDL_TABLEBASE_H
#define WDL_TABLEBASE_H

#include <map>
#include <string>
#include <vector>

#include "DFA.h"

class Game;

enum class WDLValue
{
  unreachable,
  loss,
  win
};

struct WDLTablebaseManifest
{
  std::string format;
  std::string game;
  int first_empty_ply = -1;
  int backward_ply_max = -1;
  std::string domain;
  std::string reachable_hash[2];
  // compressed-dfa-wdl-v1: one winning DFA per side
  std::string winning_hash[2];
  // every format: the winning DFAs of each side. v1 has one per side.
  // compressed-dfa-wdl-v2 has several: the winning positions are
  // partitioned by the top row of the board (which of its squares
  // hold a side-0 piece), and a position is winning when any part
  // contains it. winning_part_names and winning_part_top_rows
  // describe the parts (v2 only; patterns use 'x' for a side-0 piece
  // and '-' for anything else, separated by commas).
  std::vector<std::string> winning_hashes[2];
  std::vector<std::string> winning_part_names[2];
  std::vector<std::string> winning_part_top_rows[2];

  static WDLTablebaseManifest load(const std::string&);
  void save(const std::string&) const;
};

class WDLTablebase
{
  WDLTablebaseManifest manifest;
  shared_dfa_ptr reachable[2];
  std::vector<shared_dfa_ptr> winning[2];

public:
  WDLTablebase(const Game&, const std::string&);

  const WDLTablebaseManifest& get_manifest() const;
  WDLValue query(const DFAString&, int) const;
};

std::string wdl_tablebase_prefix(int first_empty_ply, int backward_ply_max);
std::string wdl_tablebase_manifest_path(const std::string& game,
                                        int first_empty_ply,
                                        int backward_ply_max);
// the same for compressed-dfa-wdl-v2 (winning DFAs in parts)
std::string wdl_tablebase_v2_prefix(int first_empty_ply, int backward_ply_max);
std::string wdl_tablebase_v2_manifest_path(const std::string& game,
                                           int first_empty_ply,
                                           int backward_ply_max);
std::string wdl_value_string(WDLValue);

#endif
