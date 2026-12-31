#include <cstdlib>
#include <format>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "DFAUtil.h"
#include "Game.h"
#include "WDLTablebase.h"
#include "test_utils.h"

namespace
{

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

shared_dfa_ptr load_required(const Game& game, const std::string& name)
{
  shared_dfa_ptr output = game.load_by_name(name);
  if(!output)
    {
      throw std::runtime_error("missing required DFA: " + game.get_name() + "/" + name);
    }
  return output;
}

} // namespace

int main(int argc, char **argv)
{
  try
    {
      if(argc != 4)
        {
          std::cerr << "usage: " << argv[0]
                    << " GAME_NAME FIRST_EMPTY_PLY BACKWARD_PLY_MAX\n";
          return 1;
        }

      std::string game_name(argv[1]);
      int first_empty_ply = std::stoi(argv[2]);
      int backward_ply_max = std::stoi(argv[3]);
      if(first_empty_ply <= 0 || backward_ply_max < 0)
        {
          throw std::runtime_error("invalid ply argument");
        }
      int forward_ply_max = first_empty_ply - 1;

      const std::unique_ptr<Game> game(get_game(game_name));
      shared_dfa_ptr first_empty = load_required(*game, forward_name(first_empty_ply));
      if(!first_empty->is_constant(false))
        {
          throw std::runtime_error("FIRST_EMPTY_PLY is not an empty reachable set");
        }

      std::vector<shared_dfa_ptr> reachable_by_side[2];
      std::vector<shared_dfa_ptr> winning_by_side[2];

      for(int ply = 0; ply <= forward_ply_max; ++ply)
        {
          int side = ply % 2;
          shared_dfa_ptr positions = load_required(*game, forward_name(ply));
          shared_dfa_ptr winning = load_required(
            *game, solved_name(forward_ply_max, backward_ply_max, ply, "winning"));
          load_required(
            *game, solved_name(forward_ply_max, backward_ply_max, ply, "losing"));
          shared_dfa_ptr unknown = load_required(
            *game, solved_name(forward_ply_max, backward_ply_max, ply, "unknown"));

          if(!unknown->is_constant(false))
            {
              throw std::runtime_error(
                "solution is incomplete: unknown positions remain at ply " +
                std::to_string(ply));
            }

          reachable_by_side[side].push_back(positions);
          winning_by_side[side].push_back(winning);
        }

      WDLTablebaseManifest manifest;
      manifest.format = "compressed-dfa-wdl-v1";
      manifest.game = game_name;
      manifest.first_empty_ply = first_empty_ply;
      manifest.backward_ply_max = backward_ply_max;
      manifest.domain = "reachable-from-standard-initial-position";

      std::string prefix = wdl_tablebase_prefix(first_empty_ply, backward_ply_max);
      for(int side = 0; side < 2; ++side)
        {
          std::cout << "building reachable union for side " << side << std::endl;
          std::string reachable_source = std::format(
            "reachable,first_empty_ply={:03d},side_to_move={:d}",
            first_empty_ply, side);
          shared_dfa_ptr reachable = game->load_by_name(reachable_source);
          if(!reachable)
            {
              reachable = DFAUtil::get_union_vector(game->get_shape(),
                                                    reachable_by_side[side]);
            }

          std::cout << "building winning union for side " << side << std::endl;
          shared_dfa_ptr winning = DFAUtil::get_union_vector(game->get_shape(),
                                                             winning_by_side[side]);

          std::string reachable_name = std::format("{:s},side={:d},reachable",
                                                   prefix, side);
          std::string winning_name = std::format("{:s},side={:d},winning",
                                                 prefix, side);
          reachable->save(game_name + "/" + reachable_name);
          winning->save(game_name + "/" + winning_name);

          manifest.reachable_hash[side] = reachable->get_hash();
          manifest.winning_hash[side] = winning->get_hash();
          manifest.winning_hashes[side].push_back(winning->get_hash());

          std::cout << "side " << side << " reachable: "
                    << DFAUtil::quick_stats(reachable) << std::endl;
          std::cout << "side " << side << " winning:   "
                    << DFAUtil::quick_stats(winning) << std::endl;
        }

      std::string manifest_path = wdl_tablebase_manifest_path(
        game_name, first_empty_ply, backward_ply_max);
      manifest.save(manifest_path);
      std::cout << "saved tablebase manifest: " << manifest_path << std::endl;
      return 0;
    }
  catch(const std::exception& error)
    {
      std::cerr << "build_wdl_tablebase: " << error.what() << std::endl;
      return 1;
    }
}
