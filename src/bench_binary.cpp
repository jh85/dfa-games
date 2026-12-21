// bench_binary.cpp : time one binary DFA operation on two DFAs loaded by hash.
//
// usage: bench_binary NDIM OP LEFT_HASH RIGHT_HASH
//   OP is union | intersection | difference
// run from a directory with scratch/dfas_by_hash/<hash> entries.

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "DFAUtil.h"
#include "DifferenceDFA.h"
#include "IntersectionDFA.h"
#include "UnionDFA.h"

static double seconds_since(std::chrono::time_point<std::chrono::steady_clock> start)
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

int main(int argc, char **argv)
{
  if(argc != 5)
    {
      std::cerr << "usage: bench_binary NDIM OP LEFT_HASH RIGHT_HASH" << std::endl;
      return 1;
    }

  int ndim = std::atoi(argv[1]);
  std::string op(argv[2]);
  dfa_shape_t shape(size_t(ndim), 3);

  // an operand is a hash, or fixed:LAYER:CHARACTER for the DFA
  // accepting strings with that character in that layer.
  auto load_operand = [&](std::string spec) -> shared_dfa_ptr
  {
    if(spec.rfind("fixed:", 0) == 0)
      {
        size_t second_colon = spec.find(':', 6);
        int layer = std::stoi(spec.substr(6, second_colon - 6));
        int character = std::stoi(spec.substr(second_colon + 1));
        return DFAUtil::get_fixed(shape, layer, character);
      }
    return DFAUtil::load_by_hash(shape, spec);
  };

  shared_dfa_ptr left = load_operand(argv[3]);
  shared_dfa_ptr right = load_operand(argv[4]);
  if(!left || !right)
    {
      std::cerr << "failed to load inputs" << std::endl;
      return 1;
    }
  std::cout << "left states = " << left->states() << ", right states = " << right->states() << std::endl;

  auto start = std::chrono::steady_clock::now();

  std::unique_ptr<DFA> output;
  if(op == "union")
    {
      output.reset(new UnionDFA(*left, *right));
    }
  else if(op == "intersection")
    {
      output.reset(new IntersectionDFA(*left, *right));
    }
  else if(op == "difference")
    {
      output.reset(new DifferenceDFA(*left, *right));
    }
  else
    {
      std::cerr << "unknown op " << op << std::endl;
      return 1;
    }

  double build_seconds = seconds_since(start);
  std::cout << "BENCH op=" << op << " states=" << output->states()
            << " build_seconds=" << build_seconds << std::endl;

  auto hash_start = std::chrono::steady_clock::now();
  std::string hash = output->calculate_hash();
  std::cout << "BENCH hash=" << hash << " hash_seconds=" << seconds_since(hash_start) << std::endl;

  return 0;
}
