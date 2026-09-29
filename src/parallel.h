// parallel.h

#ifndef PARALLEL_H
#define PARALLEL_H

#if !defined(DFA_GAMES_SERIAL) && defined(__cpp_lib_parallel_algorithm)
#include <cstdlib>
#include <execution>
#include <iterator>
#include <tbb/global_control.h>

#ifndef DFA_GAMES_THREADS
#define DFA_GAMES_THREADS 4
#endif

// cap TBB workers used by std::execution::par_unseq; uncapped runs OOMed at ~743 GB
static const tbb::global_control dfa_games_thread_cap(tbb::global_control::max_allowed_parallelism, DFA_GAMES_THREADS);

#define TRY_PARALLEL_2(f, a, b) f(std::execution::par_unseq, a, b)
#define TRY_PARALLEL_3(f, a, b, c) f(std::execution::par_unseq, a, b, c)
#define TRY_PARALLEL_4(f, a, b, c, d) f(std::execution::par_unseq, a, b, c, d)
#define TRY_PARALLEL_5(f, a, b, c, d, e) f(std::execution::par_unseq, a, b, c, d, e)
#define TRY_PARALLEL_6(f, a, b, c, d, e, g) f(std::execution::par_unseq, a, b, c, d, e, g)

// PSTL parallel algorithms such as sort/unique/remove_if/scan allocate
// a temporary buffer the size of the input range, which is anonymous
// memory on top of the file-backed working set. Ranges larger than
// DFA_GAMES_PARALLEL_MAX_BYTES (default 32 GiB) fall back to serial
// execution to bound that temporary allocation; smaller ranges stay
// parallel.
inline bool dfa_parallel_bytes_ok(size_t bytes)
{
  static const size_t max_bytes = []()
  {
    const char *env = std::getenv("DFA_GAMES_PARALLEL_MAX_BYTES");
    return env ? size_t(std::atoll(env)) : (size_t(32) << 30);
  }();
  return bytes <= max_bytes;
}

template<class Iter>
bool dfa_parallel_range_ok(Iter range_begin, Iter range_end)
{
  return dfa_parallel_bytes_ok(size_t(range_end - range_begin) * sizeof(std::iter_value_t<Iter>));
}

#define TRY_PARALLEL_MEM_2(f, a, b) (dfa_parallel_range_ok((a), (b)) ? f(std::execution::par_unseq, a, b) : f(a, b))
#define TRY_PARALLEL_MEM_3(f, a, b, c) (dfa_parallel_range_ok((a), (b)) ? f(std::execution::par_unseq, a, b, c) : f(a, b, c))
#define TRY_PARALLEL_MEM_6(f, a, b, c, d, e, g) (dfa_parallel_range_ok((a), (b)) ? f(std::execution::par_unseq, a, b, c, d, e, g) : f(a, b, c, d, e, g))
#else
#define TRY_PARALLEL_2(f, a, b) f(a, b)
#define TRY_PARALLEL_3(f, a, b, c) f(a, b, c)
#define TRY_PARALLEL_4(f, a, b, c, d) f(a, b, c, d)
#define TRY_PARALLEL_5(f, a, b, c, d, e) f(a, b, c, d, e)
#define TRY_PARALLEL_6(f, a, b, c, d, e, g) f(a, b, c, d, e, g)
#define TRY_PARALLEL_MEM_2(f, a, b) f(a, b)
#define TRY_PARALLEL_MEM_3(f, a, b, c) f(a, b, c)
#define TRY_PARALLEL_MEM_6(f, a, b, c, d, e, g) f(a, b, c, d, e, g)
#endif

#endif
