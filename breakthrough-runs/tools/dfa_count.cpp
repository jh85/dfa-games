// dfa_count DFA_DIRECTORY...
//
// exact number of strings each DFA accepts (positions in a set).
//
// a DFA directory holds layer=0..N-1 (uint32, 3 transitions per state,
// states 0 and 1 are reject and accept) and initial_state. counts are
// 128-bit integers, so there is no rounding for any board size in reach.
//
// build: g++ -O2 -fopenmp -o dfa_count dfa_count.cpp

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

typedef unsigned __int128 count_t;

static std::string to_string(count_t value)
{
  if(value == 0) return "0";
  std::string digits;
  while(value > 0)
    {
      digits.insert(digits.begin(), char('0' + int(value % 10)));
      value /= 10;
    }
  return digits;
}

int main(int argc, char **argv)
{
  for(int arg = 1; arg < argc; ++arg)
    {
      std::string directory(argv[arg]);

      int ndim = 0;
      struct stat stat_buffer;
      while(stat((directory + "/layer=" + std::to_string(ndim)).c_str(), &stat_buffer) == 0)
	{
	  ++ndim;
	}
      if(ndim == 0)
	{
	  fprintf(stderr, "no layer files in %s\n", directory.c_str());
	  return 1;
	}

      std::vector<count_t> next_counts = {0, 1};
      for(int layer = ndim - 1; layer >= 0; --layer)
	{
	  std::string file_name = directory + "/layer=" + std::to_string(layer);
	  int fildes = open(file_name.c_str(), O_RDONLY);
	  if((fildes < 0) || fstat(fildes, &stat_buffer))
	    {
	      perror(file_name.c_str());
	      return 1;
	    }
	  size_t states = size_t(stat_buffer.st_size) / 12;
	  const uint32_t *transitions = static_cast<const uint32_t *>(mmap(0, stat_buffer.st_size, PROT_READ, MAP_SHARED, fildes, 0));
	  if(transitions == MAP_FAILED)
	    {
	      perror("mmap");
	      return 1;
	    }

	  std::vector<count_t> counts(states);
	  bool bad = false;
#pragma omp parallel for schedule(static)
	  for(size_t state = 0; state < states; ++state)
	    {
	      count_t total = 0;
	      for(int c = 0; c < 3; ++c)
		{
		  uint32_t next = transitions[state * 3 + c];
		  if(next >= next_counts.size())
		    {
		      bad = true;
		      continue;
		    }
		  total += next_counts[next];
		}
	      counts[state] = total;
	    }
	  munmap(const_cast<uint32_t *>(transitions), stat_buffer.st_size);
	  close(fildes);
	  if(bad)
	    {
	      fprintf(stderr, "%s: transition out of range\n", file_name.c_str());
	      return 1;
	    }
	  next_counts.swap(counts);
	}

      uint32_t initial_state = 0;
      FILE *initial_file = fopen((directory + "/initial_state").c_str(), "rb");
      if(!initial_file || (fread(&initial_state, sizeof(initial_state), 1, initial_file) != 1) || (initial_state >= next_counts.size()))
	{
	  fprintf(stderr, "%s: bad initial_state\n", directory.c_str());
	  return 1;
	}
      fclose(initial_file);

      size_t slash = directory.find_last_of('/');
      printf("%s %s\n", directory.substr(slash == std::string::npos ? 0 : slash + 1).c_str(), to_string(next_counts[initial_state]).c_str());
    }
  return 0;
}
