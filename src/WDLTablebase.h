#ifndef WDL_TABLEBASE_H
#define WDL_TABLEBASE_H

#include <map>
#include <string>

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
  std::string winning_hash[2];

  static WDLTablebaseManifest load(const std::string&);
  void save(const std::string&) const;
};

class WDLTablebase
{
  WDLTablebaseManifest manifest;
  shared_dfa_ptr reachable[2];
  shared_dfa_ptr winning[2];

public:
  WDLTablebase(const Game&, const std::string&);

  const WDLTablebaseManifest& get_manifest() const;
  WDLValue query(const DFAString&, int) const;
};

std::string wdl_tablebase_prefix(int first_empty_ply, int backward_ply_max);
std::string wdl_tablebase_manifest_path(const std::string& game,
                                        int first_empty_ply,
                                        int backward_ply_max);
std::string wdl_value_string(WDLValue);

#endif
