// prefix_split_stats DFA_DIRECTORY NLAYERS SPLIT_LAYER OUT_PREFIX
//
// How would a DFA split if its language were partitioned by the first
// SPLIT_LAYER characters? Class c = state c of layer SPLIT_LAYER (the
// state reached after the prefix); needs at most 64 such states.
// For every later layer, computes for each state the set of classes
// that reach it and writes the histogram of those sets to
// OUT_PREFIX.layer=K (lines "mask count"), so that the size of the
// part for any group of classes can be worked out afterwards:
// states of the part = sum of count over masks that meet the group.
//
// build: g++ -O2 -fopenmp -o prefix_split_stats prefix_split_stats.cpp
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>
#include <omp.h>

int main(int argc, char **argv)
{
  if(argc != 5) { fprintf(stderr, "usage: prefix_split_stats DFA_DIRECTORY NLAYERS SPLIT_LAYER OUT_PREFIX\n"); return 1; }
  std::string dir = argv[1]; int n = atoi(argv[2]); int split = atoi(argv[3]); std::string out = argv[4];
  std::vector<const uint32_t *> data(n); std::vector<size_t> states(n);
  for(int l = 0; l < n; ++l)
    {
      std::string path = dir + "/layer=" + std::to_string(l);
      int fd = open(path.c_str(), O_RDONLY); if(fd < 0) { perror(path.c_str()); return 1; }
      struct stat st; fstat(fd, &st); states[l] = st.st_size / 12;
      data[l] = (const uint32_t *) mmap(0, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
      if(data[l] == MAP_FAILED) { perror("mmap"); return 1; }
      madvise((void *) data[l], st.st_size, MADV_SEQUENTIAL);
      close(fd);
    }
  if(states[split] > 64) { fprintf(stderr, "layer %d has %zu states: more than 64 classes\n", split, states[split]); return 1; }
  std::vector<std::atomic<uint64_t>> *cur = new std::vector<std::atomic<uint64_t>>(states[split]);
  for(size_t s = 0; s < states[split]; ++s) (*cur)[s] = (s >= 2) ? (uint64_t(1) << s) : 0;
  for(int l = split; l < n; ++l)
    {
      // histogram of this layer's masks
      int threads = omp_get_max_threads();
      std::vector<std::unordered_map<uint64_t, uint64_t>> hist(threads);
      size_t ns = states[l];
      #pragma omp parallel
      {
        std::unordered_map<uint64_t, uint64_t> &h = hist[omp_get_thread_num()];
        #pragma omp for schedule(static)
        for(size_t s = 2; s < ns; ++s) h[(*cur)[s].load(std::memory_order_relaxed)] += 1;
      }
      std::unordered_map<uint64_t, uint64_t> total;
      for(auto &h : hist) for(auto &kv : h) total[kv.first] += kv.second;
      FILE *f = fopen((out + ".layer=" + std::to_string(l)).c_str(), "w");
      for(auto &kv : total) fprintf(f, "%llu %llu\n", (unsigned long long) kv.first, (unsigned long long) kv.second);
      fclose(f);
      fprintf(stderr, "layer %d: %zu states, %zu distinct class sets\n", l, ns, total.size());
      if(l + 1 == n) break;
      size_t nn = states[l + 1];
      std::vector<std::atomic<uint64_t>> *next = new std::vector<std::atomic<uint64_t>>(nn);
      #pragma omp parallel for schedule(static)
      for(size_t s = 0; s < nn; ++s) (*next)[s].store(0, std::memory_order_relaxed);
      const uint32_t *t = data[l];
      #pragma omp parallel for schedule(dynamic, 1 << 20)
      for(size_t s = 2; s < ns; ++s)
        {
          uint64_t m = (*cur)[s].load(std::memory_order_relaxed);
          if(!m) continue;
          for(int c = 0; c < 3; ++c)
            {
              uint32_t to = t[s * 3 + c];
              if(to >= 2 && ((*next)[to].load(std::memory_order_relaxed) & m) != m) (*next)[to].fetch_or(m, std::memory_order_relaxed);
            }
        }
      delete cur; cur = next;
    }
  return 0;
}
