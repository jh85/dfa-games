// backward_step.cpp
//
// One step of the exact backward induction, started from a finished
// win/loss tablebase instead of from the results of the later plies.
//
// usage: backward_step GAME PLY NEXT_WINNING_HASH
//
// NEXT_WINNING_HASH names the tablebase's set of winning positions for
// the side to move at ply PLY + 1, stored under scratch/dfas_by_hash.
// The positions reachable at plies PLY and PLY + 1 are taken from the
// forward pass (forward,ply=N), which is run first if it has to be.
//
// Whether a position is won does not depend on the ply it comes up at,
// so the positions lost at ply PLY + 1 are the ones reachable there
// that are not in the tablebase's winning set. From them this builds
// the positions won at ply PLY the same way build_forward_backward
// does, and reports the result with its content hash. That makes it
// possible to repeat the hardest step of a long solve by itself, to
// time it or to check an engine against the hashes of the first run.
//
// usage: backward_step GAME --tablebase SIDE REACHABLE_HASH OTHER_REACHABLE_HASH OTHER_WINNING_HASH
//
// The same step on whole tablebase sets instead of the sets of one
// ply: from the positions reachable with SIDE to move, those reachable
// with the other side to move and the ones of them that the other
// side wins, it builds the positions that SIDE wins. A tablebase is
// closed under this step, so the result has to be the tablebase's
// winning set of SIDE, whose content hash is known. The DFAs involved
// are several times bigger than the ones of any single ply, which
// makes this a test of the engine at the size of the next bigger
// board.

#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

#include "DFAUtil.h"
#include "test_utils.h"

static bool name_for_tablebase = false;

static std::string get_name(int ply, std::string result)
{
  std::ostringstream output;
  output << (name_for_tablebase ? "tablebase_step" : "backward_step");
  output << ",ply=" << std::setfill('0') << std::setw(3) << ply;
  output << "," << result;

  return output.str();
}

static double seconds_since(std::chrono::steady_clock::time_point start)
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

int main(int argc, char **argv)
{
  const bool tablebase_mode = (argc == 7) && (std::string(argv[2]) == "--tablebase");
  if((argc != 4) && !tablebase_mode)
    {
      std::cerr << "usage: backward_step GAME PLY NEXT_WINNING_HASH\n"
                << "       backward_step GAME --tablebase SIDE REACHABLE_HASH OTHER_REACHABLE_HASH OTHER_WINNING_HASH" << std::endl;
      return 1;
    }

  try
    {
      std::string game_name(argv[1]);
      Game *game = get_game(game_name);

      // in tablebase mode the "ply" only stands for the side to move
      // and labels the output
      const int ply = tablebase_mode ? std::atoi(argv[3]) : std::atoi(argv[2]);
      const std::string next_winning_hash(tablebase_mode ? argv[6] : argv[3]);
      if(tablebase_mode && (ply != 0) && (ply != 1))
        {
          std::cerr << "backward_step: SIDE must be 0 or 1" << std::endl;
          return 1;
        }

      const int side_to_move = ply % 2;
      name_for_tablebase = tablebase_mode;

      shared_dfa_ptr positions = tablebase_mode ? game->load_by_hash(argv[4]) : game->get_positions_forward(ply);
      shared_dfa_ptr next_positions = tablebase_mode ? game->load_by_hash(argv[5]) : game->get_positions_forward(ply + 1);
      if(!positions || !next_positions)
        {
          std::cerr << "backward_step: no DFA named " << argv[4] << " or " << argv[5] << std::endl;
          return 1;
        }
      if(positions->is_constant(false) || next_positions->is_constant(false))
        {
          std::cerr << "backward_step: no positions at ply " << ply << " or at the ply after it" << std::endl;
          return 1;
        }
      // sizes are worked out before a line is started, since working
      // them out may log lines of its own
      auto report = [](int report_ply, const char *what, shared_dfa_ptr dfa, double seconds)
      {
        const double size = dfa->size();
        const size_t states = dfa->states();
        std::cout << "STEP PLY " << report_ply << " " << what << " " << size << " in " << states << " states";
        if(seconds >= 0)
          {
            std::cout << " seconds " << seconds;
          }
        std::cout << std::endl;
      };

      report(ply, "POSITIONS", positions, -1);

      shared_dfa_ptr next_winning_all = game->load_by_hash(next_winning_hash);
      if(!next_winning_all)
        {
          std::cerr << "backward_step: no DFA named " << next_winning_hash << std::endl;
          return 1;
        }

      auto next_start = std::chrono::steady_clock::now();
      shared_dfa_ptr next_losing = game->load_or_build(get_name(ply + 1, "losing"), [&]()
      {
        return DFAUtil::get_difference(next_positions, next_winning_all);
      });
      report(ply + 1, "LOSING", next_losing, seconds_since(next_start));

      // nothing below needs the whole tablebase any more
      next_winning_all = nullptr;

      auto step_start = std::chrono::steady_clock::now();
      shared_dfa_ptr winning = game->load_or_build(get_name(ply, "winning"), [&]()
      {
        // same as build_forward_backward for a ply that is not the last
        static const bool restrict_moves = (std::getenv("DFA_GAMES_RESTRICT_MOVES") != nullptr);

        shared_dfa_ptr will_win = game->get_moves_backward(side_to_move,
                                                           next_losing,
                                                           restrict_moves ? positions : shared_dfa_ptr());

        return DFAUtil::get_intersection(DFAUtil::get_union(game->get_positions_won(side_to_move), will_win),
                                         positions);
      });
      report(ply, "WINNING", winning, seconds_since(step_start));

      auto losing_start = std::chrono::steady_clock::now();
      shared_dfa_ptr losing = game->load_or_build(get_name(ply, "losing"), [&]()
      {
        return DFAUtil::get_difference(positions, winning);
      });
      report(ply, "LOSING", losing, seconds_since(losing_start));
    }
  catch(const std::exception& e)
    {
      std::cerr << "backward_step: " << e.what() << std::endl;
      return 2;
    }

  return 0;
}
