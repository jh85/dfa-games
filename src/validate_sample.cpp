// validate_sample.cpp
//
// Checks the results of build_forward_backward against the rules of
// the game on positions picked at random.
//
// For every ply it draws positions uniformly from the positions
// reachable at that ply, generates their moves with the game's plain
// move generator (Game::validate_moves, which does not involve any
// DFA), and checks that
//
// - the position is in exactly one of the winning and losing sets,
// - every position it can move to is reachable at the next ply and in
//   exactly one of that ply's winning and losing sets,
// - the position is winning exactly when some move leads to a losing
//   position, which with the previous point also means it is losing
//   exactly when every move leads to a winning position (or there is
//   no move).
//
// With --tablebase it checks the four DFAs of a WDL tablebase bundle
// (see build_wdl_tablebase) the same way: positions are drawn from the
// reachable positions of each side to move, every move has to lead to
// a reachable position of the other side, and a position has to be in
// the winning set exactly when some move leads to a position that is
// not in the other side's winning set.
//
// The existing validate_forward_backward makes the same kind of check
// on the first positions of each set in lexicographic order. Drawing
// them at random spreads the check over the whole set: an error that
// affects a fraction f of the positions of some ply goes unnoticed by
// n samples with probability (1 - f)^n.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "DFAUtil.h"
#include "Game.h"
#include "WDLTablebase.h"
#include "test_utils.h"

namespace
{

// number of accepted strings below each state, to pick strings
// uniformly. exact as long as the counts stay below 2^53.
class Sampler
{
  const DFA& dfa;
  int ndim;
  std::vector<std::vector<double>> counts;

public:

  explicit Sampler(const DFA& dfa_in)
    : dfa(dfa_in),
      ndim(dfa_in.get_shape_size()),
      counts(static_cast<size_t>(dfa_in.get_shape_size()) + 1)
  {
    counts[size_t(ndim)] = {0.0, 1.0};
    for(int layer = ndim - 1; layer >= 0; --layer)
      {
        const size_t layer_size = dfa.get_layer_size(layer);
        const dfa_state_t *rows = dfa.get_layer_data(layer);
        const std::vector<double>& next = counts[size_t(layer) + 1];
        std::vector<double>& curr = counts[size_t(layer)];
        curr.resize(layer_size);
        for(size_t state = 0; state < layer_size; ++state)
          {
            curr[state] = next[rows[state * 3]] + next[rows[state * 3 + 1]] + next[rows[state * 3 + 2]];
          }
      }
  }

  double total() const
  {
    dfa_state_t initial = dfa.get_initial_state();
    return (ndim == 0) ? double(initial) : counts[0][initial];
  }

  template<class Generator>
  std::vector<int> sample(Generator& generator) const
  {
    std::vector<int> characters;
    characters.reserve(size_t(ndim));

    dfa_state_t state = dfa.get_initial_state();
    for(int layer = 0; layer < ndim; ++layer)
      {
        const dfa_state_t *row = dfa.get_layer_data(layer) + size_t(state) * 3;
        const std::vector<double>& next = counts[size_t(layer) + 1];

        double remaining = std::uniform_real_distribution<double>(0.0, counts[size_t(layer)][state])(generator);
        int character = -1;
        for(int c = 0; c < 3; ++c)
          {
            double weight = next[row[c]];
            if(weight <= 0.0)
              {
                continue;
              }
            character = c;
            if(remaining < weight)
              {
                break;
              }
            remaining -= weight;
          }
        if(character < 0)
          {
            throw std::logic_error("sampled a state without accepted strings");
          }

        characters.push_back(character);
        state = row[character];
      }

    return characters;
  }
};

int validate_tablebase(int argc, char **argv)
{
  // validate_sample --tablebase GAME_NAME MANIFEST SAMPLES_PER_SIDE [SEED] [THREADS]

  std::string game_name(argv[2]);
  std::string manifest_path(argv[3]);
  size_t samples_per_side = std::strtoull(argv[4], nullptr, 10);
  uint64_t seed = (argc >= 6) ? std::strtoull(argv[5], nullptr, 10) : 1;
  int threads = (argc >= 7) ? std::atoi(argv[6]) : int(std::thread::hardware_concurrency());
  threads = std::max(threads, 1);

  Game *game = get_game(game_name);
  dfa_shape_t shape = game->get_shape();

  WDLTablebaseManifest manifest = WDLTablebaseManifest::load(manifest_path);
  if(manifest.game != game_name)
    {
      throw std::runtime_error("manifest is for " + manifest.game);
    }

  shared_dfa_ptr reachable[2];
  // a v2 tablebase has the winning positions of a side in several
  // disjoint parts; v1 has one
  std::vector<shared_dfa_ptr> winning[2];
  for(int side = 0; side < 2; ++side)
    {
      reachable[side] = DFAUtil::load_by_hash(shape, manifest.reachable_hash[side]);
      if(!reachable[side])
        {
          throw std::runtime_error("a DFA named in the manifest is missing from scratch/dfas_by_hash");
        }
      std::cout << "side " << side << " reachable DFA has " << reachable[side]->states() << " states, winning DFA has";
      for(const std::string& hash : manifest.winning_hashes[side])
        {
          shared_dfa_ptr part = DFAUtil::load_by_hash(shape, hash);
          if(!part)
            {
              throw std::runtime_error("a DFA named in the manifest is missing from scratch/dfas_by_hash");
            }
          winning[side].push_back(part);
          std::cout << ((winning[side].size() > 1) ? " + " : " ") << part->states();
        }
      std::cout << " states" << std::endl;
    }

  auto is_winning = [&](int side, const DFAString& position)
  {
    for(const shared_dfa_ptr& part : winning[side])
      {
        if(part->contains(position))
          {
            return true;
          }
      }
    return false;
  };

  size_t total_errors = 0;
  for(int side = 0; side < 2; ++side)
    {
      const int other = 1 - side;

      Sampler sampler(*reachable[side]);

      {
        DFAString first = *(reachable[side]->cbegin());
        (void) is_winning(side, first);
        (void) reachable[other]->contains(first);
        (void) is_winning(other, first);
      }

      std::atomic<size_t> next_sample(0);
      std::atomic<size_t> side_moves(0);
      std::atomic<size_t> side_winning(0);
      std::atomic<size_t> side_errors(0);
      std::mutex report_mutex;

      auto report = [&](const std::string& what, const DFAString& position)
      {
        if(side_errors.fetch_add(1) < 5)
          {
            std::lock_guard<std::mutex> lock(report_mutex);
            std::cout << "ERROR with side " << side << " to move: " << what << "\n" << game->position_to_string(position) << std::endl;
          }
      };

      auto work = [&](int thread)
      {
        std::mt19937_64 generator(seed * 1000003 + uint64_t(side) * 1009 + uint64_t(thread));
        const size_t batch = 256;
        while(true)
          {
            size_t begin = next_sample.fetch_add(batch);
            if(begin >= samples_per_side)
              {
                break;
              }
            size_t end = std::min(begin + batch, samples_per_side);

            size_t local_moves = 0;
            size_t local_winning = 0;
            for(size_t i = begin; i < end; ++i)
              {
                DFAString position(shape, sampler.sample(generator));

                bool in_winning = is_winning(side, position);

                bool has_losing_move = false;
                std::vector<DFAString> moves = game->validate_moves(side, position);
                for(const DFAString& move : moves)
                  {
                    ++local_moves;
                    if(!reachable[other]->contains(move))
                      {
                        report("a move leads to a position that is not reachable", position);
                      }
                    if(!is_winning(other, move))
                      {
                        has_losing_move = true;
                      }
                  }

                if(in_winning != has_losing_move)
                  {
                    report(in_winning ? "winning position has no move to a losing position" : "losing position has a move to a losing position", position);
                  }
                if(in_winning)
                  {
                    ++local_winning;
                  }
              }

            side_moves.fetch_add(local_moves);
            side_winning.fetch_add(local_winning);
          }
      };

      std::vector<std::thread> workers;
      for(int thread = 1; thread < threads; ++thread)
        {
          workers.emplace_back(work, thread);
        }
      work(0);
      for(std::thread& worker : workers)
        {
          worker.join();
        }

      std::cout << "SIDE " << side
                << " positions " << sampler.total()
                << " samples " << samples_per_side
                << " winning " << side_winning.load()
                << " moves " << side_moves.load()
                << " errors " << side_errors.load()
                << std::endl;

      total_errors += side_errors.load();
    }

  std::cout << ((total_errors == 0) ? "VALIDATION PASSED" : "VALIDATION FAILED") << std::endl;
  return (total_errors == 0) ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
  const bool tablebase_mode = (argc >= 2) && (std::string(argv[1]) == "--tablebase");
  if((argc < 4) || (tablebase_mode && (argc < 5)))
    {
      std::cerr << "usage: validate_sample GAME_NAME FORWARD_PLY_MAX SAMPLES_PER_PLY [BACKWARD_PLY_MAX] [SEED] [THREADS] [PLY_FIRST] [PLY_LAST]\n"
                << "       validate_sample --tablebase GAME_NAME MANIFEST SAMPLES_PER_SIDE [SEED] [THREADS]\n";
      return 1;
    }

  try
    {
      if(tablebase_mode)
        {
          return validate_tablebase(argc, argv);
        }

      std::string game_name(argv[1]);
      int forward_ply_max = std::atoi(argv[2]);
      size_t samples_per_ply = std::strtoull(argv[3], nullptr, 10);
      int backward_ply_max = (argc >= 5) ? std::atoi(argv[4]) : 0;
      uint64_t seed = (argc >= 6) ? std::strtoull(argv[5], nullptr, 10) : 1;
      int threads = (argc >= 7) ? std::atoi(argv[6]) : int(std::thread::hardware_concurrency());
      threads = std::max(threads, 1);
      // check only these plies, e.g. the ones a running solve has
      // finished. a ply draws the same positions whatever the range.
      const int ply_first = (argc >= 8) ? std::atoi(argv[7]) : 0;
      const int ply_last = (argc >= 9) ? std::atoi(argv[8]) : forward_ply_max;
      if((ply_first < 0) || (ply_last > forward_ply_max) || (ply_first > ply_last))
        {
          std::cerr << "validate_sample: PLY_FIRST and PLY_LAST must satisfy 0 <= PLY_FIRST <= PLY_LAST <= FORWARD_PLY_MAX" << std::endl;
          return 1;
        }

      Game *game = get_game(game_name);
      dfa_shape_t shape = game->get_shape();

      for(int layer = 0; layer < int(shape.size()); ++layer)
        {
          if(shape[size_t(layer)] != 3)
            {
              std::cerr << "validate_sample only handles games with three characters per layer" << std::endl;
              return 1;
            }
        }

      auto load = [&](std::string name)
      {
        shared_dfa_ptr output = game->load_by_name(name);
        if(!output)
          {
            throw std::runtime_error("missing " + name);
          }
        return output;
      };
      auto load_result = [&](int ply, const char *kind)
      {
        return load(std::format("forward_backward,forward_ply_max={:03d},backward_ply_max={:03d},ply={:03d},{:s}",
                                forward_ply_max, backward_ply_max, ply, kind));
      };

      size_t total_samples = 0;
      size_t total_moves = 0;
      size_t total_errors = 0;

      for(int ply = ply_last; ply >= ply_first; --ply)
        {
          const int side_to_move = ply % 2;

          shared_dfa_ptr positions = load(std::format("forward,ply={:03d}", ply));
          shared_dfa_ptr winning = load_result(ply, "winning");
          shared_dfa_ptr losing = load_result(ply, "losing");

          const bool has_next = (ply < forward_ply_max);
          shared_dfa_ptr next_positions = has_next ? load(std::format("forward,ply={:03d}", ply + 1)) : DFAUtil::get_reject(shape);
          shared_dfa_ptr next_winning = has_next ? load_result(ply + 1, "winning") : DFAUtil::get_reject(shape);
          shared_dfa_ptr next_losing = has_next ? load_result(ply + 1, "losing") : DFAUtil::get_reject(shape);

          if(positions->is_constant(0))
            {
              std::cout << "PLY " << ply << " has no positions" << std::endl;
              continue;
            }

          Sampler sampler(*positions);

          // touch every DFA once here so the threads only read them
          {
            DFAString first = *(positions->cbegin());
            (void) winning->contains(first);
            (void) losing->contains(first);
            (void) next_positions->contains(first);
            (void) next_winning->contains(first);
            (void) next_losing->contains(first);
          }

          std::atomic<size_t> next_sample(0);
          std::atomic<size_t> ply_moves(0);
          std::atomic<size_t> ply_winning(0);
          std::atomic<size_t> ply_errors(0);
          std::mutex report_mutex;

          auto report = [&](const std::string& what, const DFAString& position)
          {
            if(ply_errors.fetch_add(1) < 5)
              {
                std::lock_guard<std::mutex> lock(report_mutex);
                std::cout << "ERROR at ply " << ply << ": " << what << "\n" << game->position_to_string(position) << std::endl;
              }
          };

          auto work = [&](int thread)
          {
            std::mt19937_64 generator(seed * 1000003 + uint64_t(ply) * 1009 + uint64_t(thread));
            const size_t batch = 256;
            while(true)
              {
                size_t begin = next_sample.fetch_add(batch);
                if(begin >= samples_per_ply)
                  {
                    break;
                  }
                size_t end = std::min(begin + batch, samples_per_ply);

                size_t local_moves = 0;
                size_t local_winning = 0;
                for(size_t i = begin; i < end; ++i)
                  {
                    DFAString position(shape, sampler.sample(generator));

                    bool in_winning = winning->contains(position);
                    bool in_losing = losing->contains(position);
                    if(in_winning == in_losing)
                      {
                        report(in_winning ? "position is both winning and losing" : "position is neither winning nor losing", position);
                        continue;
                      }

                    bool has_losing_move = false;
                    std::vector<DFAString> moves = game->validate_moves(side_to_move, position);
                    for(const DFAString& move : moves)
                      {
                        ++local_moves;
                        if(!next_positions->contains(move))
                          {
                            report("a move leads to a position that is not reachable at the next ply", position);
                          }
                        bool move_winning = next_winning->contains(move);
                        bool move_losing = next_losing->contains(move);
                        if(move_winning == move_losing)
                          {
                            report("a move leads to a position that is not in exactly one of the next winning and losing sets", position);
                          }
                        if(move_losing)
                          {
                            has_losing_move = true;
                          }
                      }

                    if(in_winning != has_losing_move)
                      {
                        report(in_winning ? "winning position has no move to a losing position" : "losing position has a move to a losing position", position);
                      }
                    if(in_winning)
                      {
                        ++local_winning;
                      }
                  }

                ply_moves.fetch_add(local_moves);
                ply_winning.fetch_add(local_winning);
              }
          };

          std::vector<std::thread> workers;
          for(int thread = 1; thread < threads; ++thread)
            {
              workers.emplace_back(work, thread);
            }
          work(0);
          for(std::thread& worker : workers)
            {
              worker.join();
            }

          std::cout << "PLY " << ply << " side " << side_to_move
                    << " positions " << sampler.total()
                    << " samples " << samples_per_ply
                    << " winning " << ply_winning.load()
                    << " moves " << ply_moves.load()
                    << " errors " << ply_errors.load()
                    << std::endl;

          total_samples += samples_per_ply;
          total_moves += ply_moves.load();
          total_errors += ply_errors.load();
        }

      std::cout << "TOTAL samples " << total_samples << " moves " << total_moves << " errors " << total_errors << std::endl;
      std::cout << ((total_errors == 0) ? "VALIDATION PASSED" : "VALIDATION FAILED") << std::endl;

      return (total_errors == 0) ? 0 : 1;
    }
  catch(const std::exception& e)
    {
      std::cerr << "validate_sample: " << e.what() << std::endl;
      return 2;
    }
}
