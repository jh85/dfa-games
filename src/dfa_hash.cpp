// dfa_hash.cpp
//
// Prints the SHA-256 content hash of DFAs stored under
// scratch/dfas_by_hash, whatever their directories are called.
//
// A solve run with DFA_GAMES_HASH=layered names its DFAs with the
// hash that is quick to compute. This gives the plain SHA-256 of the
// same DFAs, which is the name they would have had otherwise, so that
// results can be compared with those of other runs.
//
// usage: dfa_hash NDIM NAME...
//
// run from a directory with scratch/dfas_by_hash/<NAME> entries. NDIM
// is the number of layers (the number of squares of the board), and
// every layer is taken to have three characters.

#include <cstdlib>
#include <iostream>
#include <string>

#include "DFAUtil.h"

int main(int argc, char **argv)
{
  if(argc < 3)
    {
      std::cerr << "usage: dfa_hash NDIM NAME..." << std::endl;
      return 1;
    }

  // whatever the solve used, this is about the plain hash
  ::unsetenv("DFA_GAMES_HASH");

  try
    {
      int ndim = std::atoi(argv[1]);
      dfa_shape_t shape(static_cast<size_t>(ndim), 3);

      for(int i = 2; i < argc; ++i)
        {
          std::string name(argv[i]);
          shared_dfa_ptr dfa = DFAUtil::load_by_hash(shape, name);
          if(!dfa)
            {
              std::cerr << "dfa_hash: no DFA named " << name << std::endl;
              return 1;
            }
          // work it out before printing anything, since the work may
          // log lines of its own
          const std::string hash = dfa->calculate_hash();
          const size_t states = dfa->states();
          std::cout << name << " " << hash << " " << states << std::endl;
        }
    }
  catch(const std::exception& e)
    {
      std::cerr << "dfa_hash: " << e.what() << std::endl;
      return 2;
    }

  return 0;
}
