// BinaryDFAMem.cpp
//
// In-memory implementation of the quadratic binary operation.
//
// The result is the same DFA that build_quadratic_forward() and
// build_quadratic_backward() produce: the minimal DFA of the combined
// language, with the states of every layer numbered 2, 3, ... in
// ascending lexicographic order of their transitions. That DFA is
// determined by the language alone, so both implementations agree
// bit for bit and their hashes match.
//
// The difference is how it gets there. The original keeps every
// working array in files under scratch/binarydfa and leans on sorting:
// one sort to deduplicate the pairs of a layer, binary searches to
// number them, a second sort to deduplicate states and a third to
// invert a permutation. This one keeps the working arrays in
// anonymous memory and does the following.
//
// forward pass : the pairs of each layer are deduplicated with a
// lock-free hash table that hands out the index of a pair on the
// spot. The index is recorded with the parent pair, so nothing has to
// be searched for again on the way back.
//
// backward pass : each recorded index is replaced with the state that
// pair turned into, and the resulting rows are sorted once with a
// parallel sample sort. The unique rows in sorted order are the
// output layer.

#include "BinaryDFA.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "Profile.h"
#include "parallel.h"

#if !defined(DFA_GAMES_SERIAL) && defined(__cpp_lib_parallel_algorithm)
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_sort.h>
#define BINARY_MEM_PARALLEL 1
#else
#define BINARY_MEM_PARALLEL 0
#endif

namespace
{

////////////////////////////////////////////////////////////
// helpers /////////////////////////////////////////////////
////////////////////////////////////////////////////////////

const size_t huge_page_bytes = size_t(1) << 21;

int max_threads()
{
  static const int output = []()
  {
#if BINARY_MEM_PARALLEL
    int threads = DFA_GAMES_THREADS;
    const char *env = std::getenv("DFA_GAMES_MEM_THREADS");
    if(env)
      {
        threads = std::atoi(env);
      }
    return std::max(threads, 1);
#else
    return 1;
#endif
  }();

  return output;
}

int pick_threads(size_t work_items, size_t items_per_thread)
{
  size_t threads = work_items / items_per_thread;
  threads = std::min(threads, size_t(max_threads()));
  return int(std::max(threads, size_t(1)));
}

// run body(0), ..., body(threads - 1), concurrently when possible.
// each index runs exactly once, but they are not tied to particular
// OS threads, so bodies must share work through atomics.
template<class F>
void run_threads(int threads, F&& body)
{
#if BINARY_MEM_PARALLEL
  if(threads > 1)
    {
      tbb::parallel_for(tbb::blocked_range<int>(0, threads, 1),
                        [&](const tbb::blocked_range<int>& range)
                        {
                          for(int thread = range.begin(); thread != range.end(); ++thread)
                            {
                              body(thread);
                            }
                        },
                        tbb::simple_partitioner());
      return;
    }
#endif

  for(int thread = 0; thread < threads; ++thread)
    {
      body(thread);
    }
}

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif

////////////////////////////////////////////////////////////
// memory for big arrays ///////////////////////////////////
////////////////////////////////////////////////////////////

// The mappings behind big arrays are kept for the next array instead
// of being handed back to the operating system.
//
// A solve builds thousands of DFAs, and every layer of every one of
// them used to map, fault in and unmap all of its working arrays.
// That is cheap on an idle machine and expensive in the middle of a
// solve, when the page cache has filled the memory with the layer
// files written so far: each fresh huge page then makes the kernel
// reclaim and compact memory first. A union of two 5x7 results that
// takes 6.3 s after a reboot took 9.2 s there, with a third of all
// CPU time spent in the kernel.
//
// A block that is taken again is cleared here, as far as it was ever
// written to, so arrays still start out zero filled.
//
// DFA_GAMES_MEM_POOL_GIB sets how much unused memory may be kept
// (default a quarter of the machine's memory, 0 for none). Whatever
// it says, arrays in use and kept blocks together stay below half of
// the machine's memory: the oldest kept blocks are unmapped first.

struct PoolBlock
{
  void *mapped = nullptr;
  size_t mapped_bytes = 0;
  // bytes from the first 2MB boundary on that may have been written.
  // everything past that still reads as zero.
  size_t touched_bytes = 0;
};

class BlockPool
{
  typedef std::multimap<size_t, std::pair<PoolBlock, uint64_t>> blocks_t;

  std::mutex _mutex;
  // by mapped_bytes
  blocks_t _free;
  // oldest first
  std::map<uint64_t, blocks_t::iterator> _free_order;
  uint64_t _order_last = 0;
  size_t _free_bytes = 0;

  size_t _limit_bytes = 0;
  size_t _total_limit_bytes = 0;
  std::atomic<size_t> _live_bytes{0};

  bool _verbose = false;
  std::atomic<size_t> _stat_fresh{0};
  std::atomic<size_t> _stat_fresh_bytes{0};
  std::atomic<size_t> _stat_reused{0};
  std::atomic<size_t> _stat_reused_bytes{0};
  std::atomic<size_t> _stat_cleared_bytes{0};
  std::atomic<size_t> _stat_cleared_ns{0};
  std::atomic<size_t> _stat_populated_ns{0};
  std::atomic<size_t> _stat_unmapped{0};

  size_t limit_now() const
  {
    size_t live = _live_bytes.load(std::memory_order_relaxed);
    size_t room = (live < _total_limit_bytes) ? (_total_limit_bytes - live) : size_t(0);
    return std::min(_limit_bytes, room);
  }

public:

  BlockPool()
  {
    const size_t memory_bytes = size_t(sysconf(_SC_PHYS_PAGES)) * size_t(sysconf(_SC_PAGE_SIZE));
    _limit_bytes = memory_bytes / 4;
    _total_limit_bytes = memory_bytes / 2;

    const char *env = std::getenv("DFA_GAMES_MEM_POOL_GIB");
    if(env)
      {
        char *env_end = nullptr;
        double value = std::strtod(env, &env_end);
        if((env_end == env) || (*env_end != 0) || !(value >= 0.0))
          {
            throw std::runtime_error("DFA_GAMES_MEM_POOL_GIB must be a number of GiB, zero or more");
          }
        _limit_bytes = size_t(value * double(size_t(1) << 30));
      }

    _verbose = (std::getenv("DFA_GAMES_MEM_VERBOSE") != nullptr);
  }

  ~BlockPool()
  {
    if(_verbose)
      {
        std::cout << "big array memory: mapped " << _stat_fresh.load() << " blocks (" << double(_stat_fresh_bytes.load()) / double(size_t(1) << 30)
                  << " GiB), reused " << _stat_reused.load() << " (" << double(_stat_reused_bytes.load()) / double(size_t(1) << 30)
                  << " GiB, cleared " << double(_stat_cleared_bytes.load()) / double(size_t(1) << 30)
                  << " GiB in " << double(_stat_cleared_ns.load()) * 1e-9
                  << " s), unmapped " << _stat_unmapped.load()
                  << ", populating took " << double(_stat_populated_ns.load()) * 1e-9 << " s" << std::endl;
      }
  }

  bool enabled() const
  {
    return _limit_bytes > 0;
  }

  // the memory a block really takes: what was never written to was
  // never faulted in. arrays that are filled from the front map far
  // more than they end up using.
  static size_t block_cost(const PoolBlock& block)
  {
    return std::min(block.mapped_bytes, block.touched_bytes + huge_page_bytes);
  }

  // arrays in use tell how much memory they take
  void add_live(size_t bytes)
  {
    _live_bytes.fetch_add(bytes, std::memory_order_relaxed);
  }

  void sub_live(size_t bytes)
  {
    _live_bytes.fetch_sub(bytes, std::memory_order_relaxed);
  }

  void note_cleared(size_t bytes, size_t nanoseconds)
  {
    _stat_cleared_bytes.fetch_add(bytes, std::memory_order_relaxed);
    _stat_cleared_ns.fetch_add(nanoseconds, std::memory_order_relaxed);
  }

  void note_populated(size_t nanoseconds)
  {
    _stat_populated_ns.fetch_add(nanoseconds, std::memory_order_relaxed);
  }

  // a block of at least mapped_bytes_min bytes, and less than twice
  // that so a small array does not sit on a big block.
  PoolBlock take(size_t mapped_bytes_min)
  {
    PoolBlock output;
    {
      std::lock_guard<std::mutex> lock(_mutex);
      blocks_t::iterator found = _free.lower_bound(mapped_bytes_min);
      if((found != _free.end()) && (found->first / 2 < mapped_bytes_min))
        {
          output = found->second.first;
          _free_order.erase(found->second.second);
          _free.erase(found);
          assert(_free_bytes >= block_cost(output));
          _free_bytes -= block_cost(output);
        }
    }

    if(output.mapped)
      {
        _stat_reused.fetch_add(1, std::memory_order_relaxed);
        _stat_reused_bytes.fetch_add(output.mapped_bytes, std::memory_order_relaxed);
      }
    else
      {
        output.mapped = ::mmap(nullptr, mapped_bytes_min, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if(output.mapped == MAP_FAILED)
          {
            perror("BigArray mmap");
            throw std::runtime_error("BigArray mmap failed");
          }
        ::madvise(output.mapped, mapped_bytes_min, MADV_HUGEPAGE);
        output.mapped_bytes = mapped_bytes_min;
        output.touched_bytes = 0;

        _stat_fresh.fetch_add(1, std::memory_order_relaxed);
        _stat_fresh_bytes.fetch_add(mapped_bytes_min, std::memory_order_relaxed);
      }

    return output;
  }

  void give(const PoolBlock& block)
  {
    assert(block.mapped);

    std::vector<PoolBlock> unmapped;
    {
      std::lock_guard<std::mutex> lock(_mutex);
      const size_t limit = limit_now();
      if(block_cost(block) > limit)
        {
          unmapped.push_back(block);
        }
      else
        {
          blocks_t::iterator added = _free.emplace(block.mapped_bytes, std::make_pair(block, ++_order_last));
          _free_order.emplace(_order_last, added);
          _free_bytes += block_cost(block);
        }

      while((_free_bytes > limit) && !_free_order.empty())
        {
          blocks_t::iterator oldest = _free_order.begin()->second;
          unmapped.push_back(oldest->second.first);
          assert(_free_bytes >= block_cost(oldest->second.first));
          _free_bytes -= block_cost(oldest->second.first);
          _free.erase(oldest);
          _free_order.erase(_free_order.begin());
        }
    }

    for(const PoolBlock& old : unmapped)
      {
        ::munmap(old.mapped, old.mapped_bytes);
        _stat_unmapped.fetch_add(1, std::memory_order_relaxed);
      }
  }
};

BlockPool& block_pool()
{
  static BlockPool pool;
  return pool;
}

// how an array's memory is set up
enum ArrayMode
  {
    // huge pages, all faulted in up front by threads working on
    // separate slices. for arrays that are used in full.
    //
    // faulting up front matters as much as the huge pages do. when
    // many threads touch a fresh huge page at the same moment, each
    // one allocates and zeroes its own 2MB copy and all but one are
    // thrown away. ordinary pages are no way out either, since that
    // many threads faulting them in fight over the page allocator.
    // both cases can cost far more than the real work.
    ARRAY_POPULATED,
    // huge pages faulted in by the caller as it goes, either because
    // only one thread uses the array or because the caller keeps the
    // pages ahead of its writes populated with populate_ahead().
    ARRAY_MANUAL
  };

// zero filled array that is not a std::vector: big ones are mapped
// directly, so the paging can be controlled and the memory can go
// back to the block pool above.
template<class T>
class BigArray
{
  T *_data = nullptr;
  size_t _size = 0;

  // zero when empty or heap allocated
  void *_mapped = nullptr;
  size_t _mapped_bytes = 0;
  // how far this array may have written into its block, and how far
  // the block's earlier users had: see PoolBlock::touched_bytes
  size_t _used_bytes = 0;
  size_t _touched_before = 0;

  // how far ahead of the writes populate_ahead() works
  static constexpr size_t lead_pages = 16;

  size_t usable_bytes() const
  {
    return _mapped_bytes - size_t(reinterpret_cast<const char *>(_data) - static_cast<const char *>(_mapped));
  }

public:

  BigArray() = default;

  explicit BigArray(size_t size_in, ArrayMode mode_in = ARRAY_POPULATED)
  {
    allocate(size_in, mode_in);
  }

  BigArray(const BigArray&) = delete;
  BigArray& operator=(const BigArray&) = delete;

  BigArray(BigArray&& other) noexcept
  {
    swap(other);
  }

  BigArray& operator=(BigArray&& other) noexcept
  {
    if(this != &other)
      {
        release();
        swap(other);
      }
    return *this;
  }

  ~BigArray()
  {
    release();
  }

  void allocate(size_t size_in, ArrayMode mode_in = ARRAY_POPULATED)
  {
    release();

    if(size_in == 0)
      {
        return;
      }

    size_t bytes = size_in * sizeof(T);
    assert(bytes / sizeof(T) == size_in);

    if(bytes < (size_t(1) << 20))
      {
        _data = static_cast<T *>(std::calloc(size_in, sizeof(T)));
        if(!_data)
          {
            throw std::bad_alloc();
          }
        _size = size_in;
        return;
      }

    // an extra huge page is mapped so the array can start on a 2MB
    // boundary
    const size_t used_bytes = (bytes + huge_page_bytes - 1) & ~(huge_page_bytes - 1);
    PoolBlock block = block_pool().take(used_bytes + huge_page_bytes);

    uintptr_t aligned = (reinterpret_cast<uintptr_t>(block.mapped) + huge_page_bytes - 1) & ~uintptr_t(huge_page_bytes - 1);

    _data = reinterpret_cast<T *>(aligned);
    _size = size_in;
    _mapped = block.mapped;
    _mapped_bytes = block.mapped_bytes;
    _used_bytes = used_bytes;
    _touched_before = block.touched_bytes;
    block_pool().add_live(std::max(_used_bytes, _touched_before));

    // what earlier users of the block left behind
    const size_t clear_bytes = std::min(used_bytes, _touched_before);
    if(clear_bytes > 0)
      {
        clear_pages(clear_bytes / huge_page_bytes);
      }

    if(mode_in == ARRAY_POPULATED)
      {
        populate_pages(clear_bytes / huge_page_bytes, used_bytes / huge_page_bytes);
      }
  }

  T *data()
  {
    return _data;
  }

  const T *data() const
  {
    return _data;
  }

  T& operator[](size_t i)
  {
    assert(i < _size);
    return _data[i];
  }

  const T& operator[](size_t i) const
  {
    assert(i < _size);
    return _data[i];
  }

  // zero fill the first page_count huge pages of the array, using
  // threads on separate slices.
  void clear_pages(size_t page_count)
  {
    assert(_mapped);
    assert(page_count * huge_page_bytes <= usable_bytes());

    const auto time_begin = std::chrono::steady_clock::now();

    char * const base = reinterpret_cast<char *>(_data);
    const int threads = pick_threads(page_count, 2);
    const size_t slice_pages = (page_count + size_t(threads) - 1) / size_t(threads);
    run_threads(threads, [&](int thread)
    {
      size_t slice_begin = std::min(size_t(thread) * slice_pages, page_count);
      size_t slice_end = std::min(slice_begin + slice_pages, page_count);
      if(slice_begin < slice_end)
        {
          std::memset(base + slice_begin * huge_page_bytes, 0, (slice_end - slice_begin) * huge_page_bytes);
        }
    });

    block_pool().note_cleared(page_count * huge_page_bytes,
                              size_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - time_begin).count()));
  }

  // fault in huge pages [page_begin, page_end) counted from the start
  // of the array, using threads on separate slices.
  void populate_pages(size_t page_begin, size_t page_end)
  {
    if(!_mapped)
      {
        return;
      }

    page_end = std::min(page_end, usable_bytes() / huge_page_bytes);
    if(page_begin >= page_end)
      {
        return;
      }

    const auto time_begin = std::chrono::steady_clock::now();

    char * const base = reinterpret_cast<char *>(_data);
    const size_t pages = page_end - page_begin;
    // zeroing a huge page takes a thread about 0.15 ms, which is
    // plenty next to the cost of handing out work: arrays of a few
    // megabytes are the common case in a mid-sized solve, and the
    // thread that allocates them was spending a seventh of its time
    // here when it took slices of 32 pages.
    const int threads = pick_threads(pages, 2);
    const size_t slice_pages = (pages + size_t(threads) - 1) / size_t(threads);
    run_threads(threads, [&](int thread)
    {
      size_t slice_begin = std::min(page_begin + size_t(thread) * slice_pages, page_end);
      size_t slice_end = std::min(slice_begin + slice_pages, page_end);
      if(slice_begin < slice_end)
        {
          // best effort. on failure the pages fault in later.
          (void) ::madvise(base + slice_begin * huge_page_bytes, (slice_end - slice_begin) * huge_page_bytes, MADV_POPULATE_WRITE);
        }
    });

    block_pool().note_populated(size_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - time_begin).count()));
  }

  // for an ARRAY_MANUAL array that threads fill from the front by
  // claiming consecutive ranges: call once before the threads start.
  void populate_start()
  {
    populate_pages(0, lead_pages + 1);
  }

  // ... and then from the thread that claimed elements [begin, end).
  // whichever claim crosses into a new huge page populates one further
  // along, so the pages being written were populated a while ago and
  // each page is populated by exactly one thread.
  void populate_ahead(size_t begin, size_t end)
  {
    if(!_mapped)
      {
        return;
      }

    size_t page_begin = begin * sizeof(T) / huge_page_bytes;
    size_t page_end = end * sizeof(T) / huge_page_bytes;
    if(page_begin == page_end)
      {
        return;
      }

    char * const base = reinterpret_cast<char *>(_data);
    const size_t page_limit = usable_bytes() / huge_page_bytes;
    for(size_t page = page_begin + 1 + lead_pages; (page <= page_end + lead_pages) && (page < page_limit); ++page)
      {
        (void) ::madvise(base + page * huge_page_bytes, huge_page_bytes, MADV_POPULATE_WRITE);
      }
  }

  void release()
  {
    if(_mapped)
      {
        PoolBlock block;
        block.mapped = _mapped;
        block.mapped_bytes = _mapped_bytes;
        block.touched_bytes = std::max(_used_bytes, _touched_before);
        block_pool().sub_live(block.touched_bytes);
        block_pool().give(block);
      }
    else if(_data)
      {
        std::free(static_cast<void *>(_data));
      }

    _data = nullptr;
    _size = 0;
    _mapped = nullptr;
    _mapped_bytes = 0;
    _used_bytes = 0;
    _touched_before = 0;
  }

  // keep the first size_in elements. for an array that was written
  // from the front, with nothing past those elements written yet.
  void shrink(size_t size_in)
  {
    assert(size_in <= _size);

    if(size_in == 0)
      {
        release();
        return;
      }

    if(_mapped)
      {
        const size_t keep_bytes = (size_in * sizeof(T) + huge_page_bytes - 1) & ~(huge_page_bytes - 1);
        assert(keep_bytes <= _used_bytes);
        block_pool().sub_live(std::max(_used_bytes, _touched_before) - std::max(keep_bytes, _touched_before));
        _used_bytes = keep_bytes;

        if(!block_pool().enabled())
          {
            // nobody will use the rest: give it back
            char *keep_end = reinterpret_cast<char *>(_data) + keep_bytes;
            char *mapped_end = static_cast<char *>(_mapped) + _mapped_bytes;
            if(keep_end < mapped_end)
              {
                ::munmap(static_cast<void *>(keep_end), size_t(mapped_end - keep_end));
                _mapped_bytes = size_t(keep_end - static_cast<char *>(_mapped));
              }
          }
      }

    _size = size_in;
  }

  size_t size() const
  {
    return _size;
  }

  void swap(BigArray& other) noexcept
  {
    std::swap(_data, other._data);
    std::swap(_size, other._size);
    std::swap(_mapped, other._mapped);
    std::swap(_mapped_bytes, other._mapped_bytes);
    std::swap(_used_bytes, other._used_bytes);
    std::swap(_touched_before, other._touched_before);
  }
};

inline void cpu_pause()
{
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}

inline uint64_t mix64(uint64_t x)
{
  // finalizer from MurmurHash3
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return x;
}

inline uint64_t pack_pair(dfa_state_t left, dfa_state_t right)
{
  return (uint64_t(left) << 32) | uint64_t(right);
}

inline size_t pow2_ceil(size_t x)
{
  size_t output = 1;
  while(output < x)
    {
      output <<= 1;
    }
  return output;
}

// keeps per-thread state on separate cache lines
template<class T>
struct alignas(64) Padded
{
  T value;
};

// memory for reading and writing files without the page cache
class AlignedBuffer
{
  void *_data = nullptr;
  size_t _bytes = 0;

public:

  static constexpr size_t align = 4096;

  AlignedBuffer() = default;
  AlignedBuffer(const AlignedBuffer&) = delete;
  AlignedBuffer& operator=(const AlignedBuffer&) = delete;

  ~AlignedBuffer()
  {
    std::free(_data);
  }

  // make room for this many bytes. the contents are not kept.
  void reserve(size_t bytes_in)
  {
    if(bytes_in <= _bytes)
      {
        return;
      }

    std::free(_data);
    _data = nullptr;
    _bytes = 0;

    size_t bytes = (bytes_in + align - 1) & ~(align - 1);
    void *data = nullptr;
    if(::posix_memalign(&data, align, bytes) != 0)
      {
        throw std::bad_alloc();
      }
    std::memset(data, 0, bytes);
    _data = data;
    _bytes = bytes;
  }

  char *data()
  {
    return static_cast<char *>(_data);
  }
};

// The children of one layer: an array in memory, or a file.
//
// The file is for operations whose children do not all fit in memory
// until the backward pass gets to them. Each layer's children are
// written once and read once, both times in order and a chunk at a
// time, so nothing is lost by keeping them on disk. The file has no
// name from the start, so it goes away with the store or the process,
// and it bypasses the page cache, so it takes no memory from the
// arrays that are read at random.
template<class Child>
class ChildStore
{
  BigArray<Child> _array;
  int _fd = -1;
  size_t _file_bytes = 0;

  static size_t round_up(size_t bytes)
  {
    return (bytes + AlignedBuffer::align - 1) & ~(AlignedBuffer::align - 1);
  }

public:

  ChildStore() = default;
  ChildStore(const ChildStore&) = delete;
  ChildStore& operator=(const ChildStore&) = delete;

  ~ChildStore()
  {
    release();
  }

  void release()
  {
    _array.release();
    if(_fd >= 0)
      {
        ::close(_fd);
      }
    _fd = -1;
    _file_bytes = 0;
  }

  void allocate_memory(size_t count)
  {
    release();
    _array.allocate(count);
  }

  // returns false, leaving the store empty, if the file cannot be
  // set up.
  bool allocate_file(size_t count, const char *directory)
  {
    release();

    int fd = ::open(directory, O_TMPFILE | O_RDWR | O_CLOEXEC | O_DIRECT, 0600);
    if(fd < 0)
      {
        return false;
      }
    size_t bytes = round_up(count * sizeof(Child));
    if(::ftruncate(fd, off_t(bytes)) != 0)
      {
        ::close(fd);
        return false;
      }

    _fd = fd;
    _file_bytes = bytes;
    return true;
  }

  bool in_file() const
  {
    return _fd >= 0;
  }

  Child *data()
  {
    assert(!in_file());
    return _array.data();
  }

  const Child *data() const
  {
    assert(!in_file());
    return _array.data();
  }

  // write entries [begin, begin + count) of a store in a file. begin
  // has to sit on an alignment boundary of the file, and the buffer
  // has to be an AlignedBuffer with the entries at its start.
  void write(size_t begin, size_t count, const Child *buffer) const
  {
    assert(in_file());

    size_t offset = begin * sizeof(Child);
    assert(offset % AlignedBuffer::align == 0);
    size_t bytes = std::min(round_up(count * sizeof(Child)), _file_bytes - offset);

    const char *from = reinterpret_cast<const char *>(buffer);
    while(bytes > 0)
      {
        ssize_t written = ::pwrite(_fd, from, bytes, off_t(offset));
        if(written <= 0)
          {
            if((written < 0) && (errno == EINTR))
              {
                continue;
              }
            throw std::runtime_error(std::string("writing children of a binary operation to scratch/binarydfa failed: ") +
                                     ((written < 0) ? std::strerror(errno) : "nothing written"));
          }
        from += written;
        offset += size_t(written);
        bytes -= size_t(written);
      }
  }

  // read entries [begin, begin + count) of a store in a file using the
  // buffer, and return where they are.
  const Child *read(size_t begin, size_t count, AlignedBuffer& buffer) const
  {
    assert(in_file());

    const size_t offset = begin * sizeof(Child);
    const size_t aligned_begin = offset & ~(AlignedBuffer::align - 1);
    const size_t aligned_end = std::min(round_up(offset + count * sizeof(Child)), _file_bytes);
    assert(offset + count * sizeof(Child) <= aligned_end);

    buffer.reserve(aligned_end - aligned_begin);
    char *to = buffer.data();
    size_t position = aligned_begin;
    while(position < aligned_end)
      {
        ssize_t done = ::pread(_fd, to, aligned_end - position, off_t(position));
        if(done <= 0)
          {
            if((done < 0) && (errno == EINTR))
              {
                continue;
              }
            throw std::runtime_error(std::string("reading children of a binary operation from scratch/binarydfa failed: ") +
                                     ((done < 0) ? std::strerror(errno) : "unexpected end of file"));
          }
        to += done;
        position += size_t(done);
      }

    return reinterpret_cast<const Child *>(buffer.data() + (offset - aligned_begin));
  }
};

// hands a thread the children of a range of pairs, wherever they are
template<class Child>
class ChildReader
{
  const ChildStore<Child>& _store;
  AlignedBuffer _buffer;

public:

  explicit ChildReader(const ChildStore<Child>& store_in)
    : _store(store_in)
  {
  }

  // children of pairs [pair_begin, pair_end): three per pair, starting
  // with those of pair_begin. valid until the next call.
  const Child *get(size_t pair_begin, size_t pair_end)
  {
    if(!_store.in_file())
      {
        return _store.data() + pair_begin * 3;
      }

    return _store.read(pair_begin * 3, (pair_end - pair_begin) * 3, _buffer);
  }
};

// Writes finished output layers to their files while the operation
// goes on with the next layer.
//
// Writing a layer is a single thread copying it into the page cache.
// For a big layer that takes about as long as computing it with
// every core did, so doing the two one after the other nearly doubles
// the time of a big operation. Here the layer is handed over instead,
// and a few threads write the layers that are waiting, each layer
// being a file of its own.
//
// Small layers are written on the spot, and so is everything in a
// build without threads.
class LayerWriter
{
  struct Job
  {
    int layer;
    size_t layer_size;
    BigArray<dfa_state_t> transitions;
  };

  std::function<void(int, size_t, const dfa_state_t *)> _write;
  size_t _inline_bytes;
  size_t _waiting_bytes_max;
  int _thread_count;

  std::mutex _mutex;
  std::condition_variable _changed;
  std::deque<Job> _jobs;
  size_t _waiting_bytes = 0; // queued or being written
  bool _closing = false;
  std::exception_ptr _error;
  std::vector<std::thread> _threads;

  void run()
  {
    std::unique_lock<std::mutex> lock(_mutex);
    while(true)
      {
        _changed.wait(lock, [&]() { return _closing || !_jobs.empty(); });
        if(_jobs.empty())
          {
            return;
          }

        Job job = std::move(_jobs.front());
        _jobs.pop_front();
        const size_t bytes = job.layer_size * 3 * sizeof(dfa_state_t);

        lock.unlock();
        std::exception_ptr error;
        try
          {
            _write(job.layer, job.layer_size, job.transitions.data());
          }
        catch(...)
          {
            error = std::current_exception();
          }
        job.transitions.release();
        lock.lock();

        if(error && !_error)
          {
            _error = error;
          }
        _waiting_bytes -= bytes;
        _changed.notify_all();
      }
  }

  void stop()
  {
    {
      std::lock_guard<std::mutex> lock(_mutex);
      _closing = true;
    }
    _changed.notify_all();
    for(std::thread& thread : _threads)
      {
        thread.join();
      }
    _threads.clear();
  }

public:

  explicit LayerWriter(std::function<void(int, size_t, const dfa_state_t *)> write_in)
    : _write(write_in),
      _inline_bytes(size_t(1) << 20),
      _waiting_bytes_max(size_t(64) << 30),
      _thread_count(std::min(max_threads(), 4))
  {
    const char *env = std::getenv("DFA_GAMES_MEM_WRITERS");
    if(env)
      {
        _thread_count = std::max(std::atoi(env), 0);
      }
#if !BINARY_MEM_PARALLEL
    _thread_count = 0;
#endif
  }

  LayerWriter(const LayerWriter&) = delete;
  LayerWriter& operator=(const LayerWriter&) = delete;

  ~LayerWriter()
  {
    // only gets here with work left if the operation is being
    // abandoned, so there is nobody to tell about errors
    stop();
  }

  // write layer, which has layer_size states. takes the transitions.
  void submit(int layer, size_t layer_size, BigArray<dfa_state_t>&& transitions)
  {
    const size_t bytes = layer_size * 3 * sizeof(dfa_state_t);
    if((_thread_count == 0) || (bytes < _inline_bytes))
      {
        _write(layer, layer_size, transitions.data());
        transitions.release();
        return;
      }

    std::unique_lock<std::mutex> lock(_mutex);
    if(_error)
      {
        std::rethrow_exception(_error);
      }
    // the layers waiting to be written are memory the rest of the
    // operation cannot use, so hold on if they pile up
    _changed.wait(lock, [&]() { return (_waiting_bytes == 0) || (_waiting_bytes + bytes <= _waiting_bytes_max); });

    _jobs.push_back(Job{layer, layer_size, std::move(transitions)});
    _waiting_bytes += bytes;
    if(_threads.size() < size_t(_thread_count))
      {
        _threads.emplace_back([this]() { this->run(); });
      }
    _changed.notify_all();
  }

  // wait until every layer has been written
  void finish()
  {
    {
      std::unique_lock<std::mutex> lock(_mutex);
      _changed.wait(lock, [&]() { return _waiting_bytes == 0; });
    }
    stop();
    if(_error)
      {
        std::rethrow_exception(_error);
      }
  }
};

// optional breakdown of where the time goes, printed per operation
// when DFA_GAMES_MEM_VERBOSE is set.
enum Phase
  {
    PHASE_COPY,
    PHASE_EXPAND,
    PHASE_REHASH,
    PHASE_SAMPLE,
    PHASE_DEAL,
    PHASE_SORT,
    PHASE_EMIT,
    PHASE_WRITE,
    PHASE_COUNT
  };

const char *phase_names[PHASE_COUNT] = {"copy", "expand", "rehash", "sample", "deal", "sort", "emit", "write"};

double phase_seconds[PHASE_COUNT] = {0};

bool phase_verbose()
{
  static const bool output = (std::getenv("DFA_GAMES_MEM_VERBOSE") != nullptr);
  return output;
}

class PhaseTimer
{
  Phase phase;
  std::chrono::time_point<std::chrono::steady_clock> start;

public:

  explicit PhaseTimer(Phase phase_in)
    : phase(phase_in),
      start(std::chrono::steady_clock::now())
  {
  }

  void next(Phase phase_in)
  {
    auto now = std::chrono::steady_clock::now();
    phase_seconds[phase] += std::chrono::duration<double>(now - start).count();
    phase = phase_in;
    start = now;
  }

  ~PhaseTimer()
  {
    next(phase);
  }
};

////////////////////////////////////////////////////////////
// forward pass ////////////////////////////////////////////
////////////////////////////////////////////////////////////

// hash table slot mapping a pair of the next layer to its index.
struct PairSlot
{
  uint64_t key; // packed pair plus one. zero means empty.
  uint64_t value; // pair index plus two. zero until the inserter fills it in.
};
static_assert(sizeof(PairSlot) == 16);

struct ExpandThread
{
  size_t index_next = 0;
  size_t index_end = 0;
};

// what expand_layer returns when the indexes of the next layer do not
// fit in the type of the children.
const size_t expand_overflow = ~size_t(0);

// the largest value a 32 bit child or row index may take. lowering it
// with the environment variable sends small inputs down the 64 bit
// paths, which is how those get tested.
size_t narrow_limit()
{
  static const size_t output = []()
  {
    size_t limit = size_t(DFA_STATE_MAX);
    const char *env = std::getenv("DFA_GAMES_MEM_INDEX_LIMIT");
    if(env)
      {
        limit = std::min(limit, size_t(std::strtoull(env, nullptr, 10)));
      }
    return limit;
  }();

  return output;
}

// use 64 bit indexes everywhere, also for testing.
bool force_wide()
{
  static const bool output = (std::getenv("DFA_GAMES_MEM_WIDE") != nullptr);
  return output;
}

// tables up to this many slots are kept at most half full. bigger
// ones are allowed to fill further, since at that size it is memory
// that runs out first.
size_t big_table_slots()
{
  static const size_t output = []()
  {
    const char *env = std::getenv("DFA_GAMES_MEM_BIG_TABLE");
    return env ? size_t(std::strtoull(env, nullptr, 10)) : (size_t(1) << 31);
  }();

  return output;
}

// how many entries a table may hold before it has to be replaced
inline size_t table_fill_limit(size_t capacity)
{
  return (capacity <= big_table_slots()) ? (capacity / 2) : (capacity - capacity * 3 / 10);
}

// smallest capacity whose fill limit covers this many entries
inline size_t table_capacity_for(size_t entries)
{
  if(entries * 2 <= big_table_slots())
    {
      return entries * 2;
    }

  return std::max(big_table_slots() + 1, entries + entries * 3 / 7 + 2);
}

__extension__ typedef unsigned __int128 uint128_wide;

// where the search for a key starts. capacities are not powers of
// two, so this scales the hash instead of masking it.
inline size_t table_slot(uint64_t key, size_t capacity)
{
  return size_t((uint128_wide(mix64(key)) * uint128_wide(capacity)) >> 64);
}

inline size_t table_next(size_t position, size_t capacity)
{
  ++position;
  return (position == capacity) ? 0 : position;
}

// Expand every pair of one layer into its children.
//
// children gets one entry per pair and character: 0 or 1 if the child
// is already decided, otherwise the index of the child in next_pairs
// plus two. Child is uint32_t or uint64_t.
//
// next_pairs is allocated here. Returns how many of its entries are
// in use. A few of those can be zero filled holes, which are harmless:
// they read as the pair (0, 0), nothing refers to them, and they
// collapse to a constant on the way back.
//
// Returns expand_overflow, with nothing usable in children or
// next_pairs, if Child cannot hold the indexes. That cannot happen
// with uint64_t.
//
// next_estimate is a guess at the number of pairs in the next layer.
template<class Child>
size_t expand_layer(const uint8_t terminal[3][3],
                    const dfa_state_t *left_rows,
                    const dfa_state_t *right_rows,
                    size_t next_estimate,
                    bool last_layer,
                    const uint64_t *pairs,
                    size_t pair_count,
                    ChildStore<Child>& store,
                    BigArray<uint64_t>& next_pairs)
{
  const bool narrow = (sizeof(Child) < sizeof(uint64_t));

  // children that go to a file are collected a chunk at a time and
  // written with one call, which wants chunks that are big and that
  // start on an alignment boundary of the file.
  const bool spill = store.in_file();
  Child * const children = spill ? nullptr : store.data();

  const int threads = pick_threads(pair_count, 4096);
  const size_t chunk_pairs = spill ? 16384 : ((threads == 1) ? 64 : 512);
  static_assert((16384 * 3 * sizeof(Child)) % AlignedBuffer::align == 0);
  const size_t chunk_count = (pair_count + chunk_pairs - 1) / chunk_pairs;
  const size_t index_block = (threads == 1) ? 1 : 64;
  const size_t batch_pairs = 16;

  // indexes have to fit in a Child after adding two, and each thread
  // can strand part of one block.
  const size_t index_slack = size_t(threads) * index_block;
  size_t index_limit = pair_count * 3;
  if(narrow)
    {
      const size_t limit = narrow_limit();
      index_limit = std::min(index_limit, (limit > index_slack + 2) ? (limit - index_slack - 2) : size_t(0));
    }
  const size_t next_capacity = (last_layer ? 0 : index_limit) + index_slack;
  // only the front of this gets used, and nobody knows how much yet
  next_pairs.allocate(next_capacity, ARRAY_MANUAL);
  next_pairs.populate_start();
  uint64_t *next_pairs_data = next_pairs.data();

  // the table is only checked for growth between chunks, so it needs
  // room for everything the chunks in flight might insert.
  const size_t capacity_min = 4 * size_t(threads) * chunk_pairs * 3;

  BigArray<PairSlot> table;
  size_t capacity = 0;
  if(!last_layer)
    {
      capacity = std::max(capacity_min, table_capacity_for(next_estimate + next_estimate / 8));
      table.allocate(capacity);
    }

  std::vector<Padded<ExpandThread>> thread_states{static_cast<size_t>(threads)};

  // everything the threads write to gets a cache line of its own.
  // sharing a line with values they only read (the locals around
  // here, which the thread bodies reach by reference) makes every
  // update stall every other thread's reads.
  Padded<std::atomic<size_t>> next_chunk_padded;
  Padded<std::atomic<size_t>> next_index_padded;
  Padded<std::atomic<size_t>> inserted_padded;
  Padded<std::atomic<bool>> index_overflow_padded;
  Padded<std::atomic<bool>> unexpected_child_padded;
  std::atomic<size_t>& next_chunk = next_chunk_padded.value;
  std::atomic<size_t>& next_index = next_index_padded.value;
  std::atomic<size_t>& inserted = inserted_padded.value;
  std::atomic<bool>& index_overflow = index_overflow_padded.value;
  std::atomic<bool>& unexpected_child = unexpected_child_padded.value;
  next_chunk.store(0);
  next_index.store(0);
  inserted.store(0);
  index_overflow.store(false);
  unexpected_child.store(false);

  PhaseTimer timer(PHASE_EXPAND);

  while(true)
    {
      timer.next(PHASE_EXPAND);

      PairSlot * const slots = table.data();
      const size_t slot_count = capacity;
      const size_t threshold = table_fill_limit(capacity);

      run_threads(threads, [&](int thread)
      {
        ExpandThread& state = thread_states[size_t(thread)].value;

        auto allocate_index = [&]() -> size_t
        {
          if(state.index_next == state.index_end)
            {
              size_t block_start = next_index.fetch_add(index_block, std::memory_order_relaxed);
              if(block_start + index_block > next_capacity)
                {
                  // out of indexes. keep handing out a valid one so
                  // nothing is written out of bounds, and let the
                  // caller deal with it once the threads have stopped.
                  index_overflow.store(true, std::memory_order_relaxed);
                  return size_t(0);
                }
              next_pairs.populate_ahead(block_start, block_start + index_block);
              state.index_next = block_start;
              state.index_end = block_start + index_block;
            }

          return state.index_next++;
        };

        uint64_t pending_keys[batch_pairs * 3];
        Child *pending_out[batch_pairs * 3];
        PairSlot *pending_slots[batch_pairs * 3];

        AlignedBuffer write_buffer;
        if(spill)
          {
            write_buffer.reserve(chunk_pairs * 3 * sizeof(Child));
          }

        while(true)
          {
            if(index_overflow.load(std::memory_order_relaxed) ||
               (inserted.load(std::memory_order_relaxed) > threshold))
              {
                break;
              }

            size_t chunk = next_chunk.fetch_add(1, std::memory_order_relaxed);
            if(chunk >= chunk_count)
              {
                break;
              }

            size_t local_inserted = 0;

            const size_t chunk_begin = chunk * chunk_pairs;
            const size_t chunk_end = std::min(chunk_begin + chunk_pairs, pair_count);
            Child * const chunk_children = spill ? reinterpret_cast<Child *>(write_buffer.data()) : (children + chunk_begin * 3);
            for(size_t batch_begin = chunk_begin; batch_begin < chunk_end; batch_begin += batch_pairs)
              {
                const size_t batch_end = std::min(batch_begin + batch_pairs, chunk_end);

                // start loading the operand rows of the batch after
                // this one. rows are twelve bytes, so they can
                // straddle two cache lines.
                const size_t ahead_end = std::min(batch_end + batch_pairs, pair_count);
                for(size_t i = batch_end; i < ahead_end; ++i)
                  {
                    uint64_t pair = pairs[i];
                    const dfa_state_t *left_row = left_rows + size_t(pair >> 32) * 3;
                    const dfa_state_t *right_row = right_rows + size_t(uint32_t(pair)) * 3;
                    __builtin_prefetch(left_row, 0, 3);
                    __builtin_prefetch(left_row + 2, 0, 3);
                    __builtin_prefetch(right_row, 0, 3);
                    __builtin_prefetch(right_row + 2, 0, 3);
                  }

                // work out the children, and start loading the table
                // slots of the ones that have to be looked up.
                size_t pending = 0;
                for(size_t i = batch_begin; i < batch_end; ++i)
                  {
                    uint64_t pair = pairs[i];
                    const dfa_state_t *left_row = left_rows + size_t(pair >> 32) * 3;
                    const dfa_state_t *right_row = right_rows + size_t(uint32_t(pair)) * 3;
                    for(size_t c = 0; c < 3; ++c)
                      {
                        dfa_state_t next_left = left_row[c];
                        dfa_state_t next_right = right_row[c];
                        uint8_t decided = terminal[(next_left < 2) ? next_left : 2][(next_right < 2) ? next_right : 2];
                        Child *out = chunk_children + (i - chunk_begin) * 3 + c;
                        if(decided < 2)
                          {
                            *out = decided;
                            continue;
                          }

                        if(last_layer)
                          {
                            unexpected_child.store(true, std::memory_order_relaxed);
                            *out = 0;
                            continue;
                          }

                        uint64_t key = pack_pair(next_left, next_right) + 1;
                        PairSlot *slot = slots + table_slot(key, slot_count);
                        __builtin_prefetch(slot, 1, 3);

                        pending_keys[pending] = key;
                        pending_out[pending] = out;
                        pending_slots[pending] = slot;
                        ++pending;
                      }
                  }

                // find or insert each of those children
                for(size_t p = 0; p < pending; ++p)
                  {
                    const uint64_t key = pending_keys[p];
                    size_t position = size_t(pending_slots[p] - slots);
                    uint64_t value = 0;
                    while(true)
                      {
                        PairSlot *slot = slots + position;
                        uint64_t slot_key = __atomic_load_n(&slot->key, __ATOMIC_ACQUIRE);
                        if(slot_key == 0)
                          {
                            if(__atomic_compare_exchange_n(&slot->key, &slot_key, key, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                              {
                                // new pair
                                size_t index = allocate_index();
                                next_pairs_data[index] = key - 1;
                                value = uint64_t(index) + 2;
                                __atomic_store_n(&slot->value, value, __ATOMIC_RELEASE);
                                ++local_inserted;
                                break;
                              }
                            // lost the race. slot_key now has the winner.
                          }

                        if(slot_key == key)
                          {
                            // the inserter may not have filled in the value yet
                            while((value = __atomic_load_n(&slot->value, __ATOMIC_ACQUIRE)) == 0)
                              {
                                cpu_pause();
                              }
                            break;
                          }

                        position = table_next(position, slot_count);
                      }

                    *pending_out[p] = Child(value);
                  }
              }

            if(spill)
              {
                store.write(chunk_begin * 3, (chunk_end - chunk_begin) * 3, chunk_children);
              }

            inserted.fetch_add(local_inserted, std::memory_order_relaxed);
          }
      });

      if(index_overflow.load())
        {
          if(narrow)
            {
              next_pairs.release();
              return expand_overflow;
            }
          throw std::logic_error("binary operation ran out of 64 bit pair indexes");
        }
      if(unexpected_child.load())
        {
          throw std::logic_error("last layer has a transition that is not constant");
        }

      size_t chunks_done = std::min(next_chunk.load(), chunk_count);
      if(chunks_done >= chunk_count)
        {
          break;
        }

      // table is getting full. size the replacement for what the
      // rest of the layer looks like it will add, within reason.
      //
      // everything in the table is also in next_pairs (the pair of
      // every index handed out, zero where an index was never used),
      // so the old table is dropped before the new one is filled and
      // the two never exist side by side.

      timer.next(PHASE_REHASH);

      size_t inserted_now = inserted.load();
      double projected = double(inserted_now) * double(chunk_count) / double(std::max(chunks_done, size_t(1)));
      size_t capacity_new = table_capacity_for(size_t(projected * 1.25));
      capacity_new = std::min(capacity_new, capacity * 4);
      capacity_new = std::max(capacity_new, capacity + capacity / 4 + 1);
      // must at least hold what is there plus the chunks in flight
      capacity_new = std::max(capacity_new, table_capacity_for(inserted_now + inserted_now / 8) + capacity_min);

      table.release();
      table.allocate(capacity_new);
      PairSlot * const slots_new = table.data();

      const size_t index_end = std::min(next_index.load(), next_capacity);
      const size_t rebuild_chunk = 1 << 14;
      const size_t rebuild_chunk_count = index_end / rebuild_chunk + 1;
      const size_t rebuild_ahead = 8;
      Padded<std::atomic<size_t>> next_rebuild_chunk_padded;
      std::atomic<size_t>& next_rebuild_chunk = next_rebuild_chunk_padded.value;
      next_rebuild_chunk.store(0);
      run_threads(pick_threads(index_end, 1 << 16), [&](int)
      {
        while(true)
          {
            size_t chunk = next_rebuild_chunk.fetch_add(1, std::memory_order_relaxed);
            if(chunk >= rebuild_chunk_count)
              {
                break;
              }

            const size_t begin = chunk * rebuild_chunk;
            const size_t end = std::min(begin + rebuild_chunk, index_end);
            for(size_t i = begin; i < end; ++i)
              {
                if(i + rebuild_ahead < end)
                  {
                    const uint64_t pair_ahead = next_pairs_data[i + rebuild_ahead];
                    if(pair_ahead != 0)
                      {
                        __builtin_prefetch(slots_new + table_slot(pair_ahead + 1, capacity_new), 1, 3);
                      }
                  }

                const uint64_t pair = next_pairs_data[i];
                if(pair == 0)
                  {
                    // index that no thread has used (yet)
                    continue;
                  }

                const uint64_t key = pair + 1;
                size_t position = table_slot(key, capacity_new);
                while(true)
                  {
                    PairSlot *slot = slots_new + position;
                    uint64_t slot_key = __atomic_load_n(&slot->key, __ATOMIC_ACQUIRE);
                    if((slot_key == 0) &&
                       __atomic_compare_exchange_n(&slot->key, &slot_key, key, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                      {
                        slot->value = uint64_t(i) + 2;
                        break;
                      }
                    assert(slot_key != key);
                    position = table_next(position, capacity_new);
                  }
              }
          }
      });

      capacity = capacity_new;
    }

  size_t next_count = std::min(next_index.load(), next_capacity);
  if(last_layer)
    {
      assert(next_count == 0);
      next_count = 0;
    }
  next_pairs.shrink(next_count);

  return next_count;
}

////////////////////////////////////////////////////////////
// backward pass ///////////////////////////////////////////
////////////////////////////////////////////////////////////

// the transitions of one pair once its children are final states,
// with the index of the pair in 32 or 64 bits.
struct PairRow32
{
  dfa_state_t transitions[3];
  uint32_t index;

  size_t get_index() const
  {
    return size_t(index);
  }

  void set_index(size_t index_in)
  {
    index = uint32_t(index_in);
  }
};
static_assert(sizeof(PairRow32) == 16);

struct PairRow64
{
  dfa_state_t transitions[3];
  uint32_t index_low;
  uint32_t index_high;

  size_t get_index() const
  {
    return (size_t(index_high) << 32) | size_t(index_low);
  }

  void set_index(size_t index_in)
  {
    index_low = uint32_t(index_in);
    index_high = uint32_t(index_in >> 32);
  }
};
static_assert(sizeof(PairRow64) == 20);

struct RowLess
{
  template<class Row>
  bool operator()(const Row& a, const Row& b) const
  {
    // same order the original implementation sorts states in
    if(a.transitions[0] != b.transitions[0])
      {
        return a.transitions[0] < b.transitions[0];
      }
    if(a.transitions[1] != b.transitions[1])
      {
        return a.transitions[1] < b.transitions[1];
      }
    return a.transitions[2] < b.transitions[2];
  }
};

template<class Row>
inline bool row_same(const Row& a, const Row& b)
{
  return ((a.transitions[0] == b.transitions[0]) &&
          (a.transitions[1] == b.transitions[1]) &&
          (a.transitions[2] == b.transitions[2]));
}

template<class Row>
inline bool row_constant(const Row& row)
{
  return ((row.transitions[0] < 2) &&
          (row.transitions[1] == row.transitions[0]) &&
          (row.transitions[2] == row.transitions[0]));
}

// pair_children are the three children of the pair
template<class Row, class Child>
inline Row make_row(const Child *pair_children, const uint32_t *next_map, size_t pair_index)
{
  Row output;
  output.transitions[0] = next_map[pair_children[0]];
  output.transitions[1] = next_map[pair_children[1]];
  output.transitions[2] = next_map[pair_children[2]];
  output.set_index(pair_index);
  return output;
}

void check_layer_size(size_t unique_count)
{
  if(unique_count + 2 >= size_t(DFA_STATE_MAX))
    {
      throw std::runtime_error("binary operation output has more than 2^32 states in one layer, which dfa_state_t cannot index");
    }
}

// Turn the pairs of one layer into output states.
//
// next_map maps a child entry (as stored by expand_layer) to the
// output state it became. curr_map gets the same for this layer: it
// has pair_count + 2 entries, with the first two already set.
//
// write_layer(n, transitions) stores the output layer, which has n
// states including the two constant ones. it is handed the array.
template<class Row, class Child, class WriteLayer>
void reduce_layer(const ChildStore<Child>& store,
                  size_t pair_count,
                  const uint32_t *next_map,
                  uint32_t *curr_map,
                  WriteLayer&& write_layer)
{
  const int threads = pick_threads(pair_count, 4096);

  PhaseTimer timer(PHASE_SAMPLE);

  // the output layer is built in memory and then written in one go.
  // filling a mapping of the output file from many threads spends
  // far longer in page faults than the copy costs.
  BigArray<dfa_state_t> output_array;
  auto open_layer = [&](size_t layer_size) -> dfa_state_t *
  {
    output_array.allocate(layer_size * 3);
    dfa_state_t *output = output_array.data();
    for(size_t c = 0; c < 3; ++c)
      {
        output[c] = 0;
        output[3 + c] = 1;
      }
    return output;
  };

  if(threads == 1)
    {
      // small layer

      std::vector<Row> rows;
      rows.reserve(pair_count);
      ChildReader<Child> reader(store);
      const size_t chunk_pairs = 4096;
      for(size_t chunk_begin = 0; chunk_begin < pair_count; chunk_begin += chunk_pairs)
        {
          const size_t chunk_end = std::min(chunk_begin + chunk_pairs, pair_count);
          const Child * const chunk_children = reader.get(chunk_begin, chunk_end);
          for(size_t i = chunk_begin; i < chunk_end; ++i)
            {
              Row row = make_row<Row, Child>(chunk_children + (i - chunk_begin) * 3, next_map, i);
              if(row_constant(row))
                {
                  curr_map[i + 2] = row.transitions[0];
                }
              else
                {
                  rows.push_back(row);
                }
            }
        }

      std::sort(rows.begin(), rows.end(), RowLess());

      size_t unique_count = 0;
      for(size_t i = 0; i < rows.size(); ++i)
        {
          if((i == 0) || !row_same(rows[i - 1], rows[i]))
            {
              ++unique_count;
            }
        }
      check_layer_size(unique_count);

      dfa_state_t *output = open_layer(unique_count + 2);

      size_t state = 1;
      for(size_t i = 0; i < rows.size(); ++i)
        {
          if((i == 0) || !row_same(rows[i - 1], rows[i]))
            {
              ++state;
              std::memcpy(output + state * 3, rows[i].transitions, sizeof(rows[i].transitions));
            }
          curr_map[size_t(rows[i].get_index()) + 2] = dfa_state_t(state);
        }
      assert(state == unique_count + 1);

      timer.next(PHASE_WRITE);
      write_layer(unique_count + 2, std::move(output_array));

      return;
    }

  // big layer: parallel sample sort.

  // 1. pick splitters from a sample so the rows can be dealt into
  // buckets covering consecutive ranges of the sort order.

  // enough buckets to keep every thread busy sorting them, as long
  // as the blocks left partly filled in the deal below (up to one per
  // thread and bucket) stay small next to the rows themselves.
  const size_t bucket_target = std::clamp<size_t>(pow2_ceil(pair_count / (size_t(threads) * 1024)), 16, 1024);

  std::vector<Row> splitters;
  {
    const size_t sample_target = std::min(pair_count, bucket_target * 64);
    // the sample is scattered over the layer. when the children are
    // in a file that is one small read per row, so share them out.
    const int sample_threads = store.in_file() ? pick_threads(sample_target, 64) : 1;
    std::vector<std::vector<Row>> thread_samples{static_cast<size_t>(sample_threads)};
    run_threads(sample_threads, [&](int thread)
    {
      std::vector<Row>& thread_sample = thread_samples[size_t(thread)];
      ChildReader<Child> reader(store);
      for(size_t j = size_t(thread); j < sample_target; j += size_t(sample_threads))
        {
          size_t i = (sample_target == pair_count) ? j : size_t(mix64(j + 1) % pair_count);
          Row row = make_row<Row, Child>(reader.get(i, i + 1), next_map, i);
          if(!row_constant(row))
            {
              thread_sample.push_back(row);
            }
        }
    });

    std::vector<Row> sample;
    sample.reserve(sample_target);
    for(const std::vector<Row>& thread_sample : thread_samples)
      {
        sample.insert(sample.end(), thread_sample.begin(), thread_sample.end());
      }
    std::sort(sample.begin(), sample.end(), RowLess());

    if(sample.size() > 0)
      {
        for(size_t j = 1; j < bucket_target; ++j)
          {
            splitters.push_back(sample[j * sample.size() / bucket_target]);
          }
      }
  }
  const size_t bucket_count = splitters.size() + 1;
  const Row * const splitters_data = splitters.data();
  const size_t splitters_size = splitters.size();

  // number of splitters <= row. rows that compare equal always get
  // the same bucket, and buckets are in sort order.
  auto pick_bucket = [&](const Row& row) -> size_t
  {
    size_t low = 0;
    size_t length = splitters_size;
    while(length > 0)
      {
        size_t half = length >> 1;
        if(RowLess()(row, splitters_data[low + half]))
          {
            length = half;
          }
        else
          {
            low += half + 1;
            length -= half + 1;
          }
      }
    return low;
  };

  timer.next(PHASE_DEAL);

  // 2. deal rows into buckets. a bucket is a list of fixed size
  // blocks from one pool, and each thread fills its own blocks, so
  // there is one pass over the pairs and no contention.

  const size_t block_rows = 256;
  const uint32_t no_block = ~uint32_t(0);
  const size_t block_capacity = pair_count / block_rows + size_t(threads) * bucket_count + 1;
  assert(block_capacity < size_t(no_block));

  BigArray<Row> pool(block_capacity * block_rows, ARRAY_MANUAL);
  pool.populate_start();
  Row * const pool_data = pool.data();
  // bucket in the low 16 bits, rows used above that
  BigArray<uint32_t> block_info(block_capacity);
  uint32_t * const block_info_data = block_info.data();
  Padded<std::atomic<size_t>> next_block_padded;
  std::atomic<size_t>& next_block = next_block_padded.value;
  next_block.store(0);

  {
    const size_t chunk_pairs = 4096;
    const size_t chunk_count = (pair_count + chunk_pairs - 1) / chunk_pairs;
    const size_t batch_pairs = 16;
    Padded<std::atomic<size_t>> next_chunk_padded;
    std::atomic<size_t>& next_chunk = next_chunk_padded.value;
    next_chunk.store(0);

    run_threads(threads, [&](int)
    {
      struct OpenBlock
      {
        uint32_t block;
        uint32_t used;
      };
      std::vector<OpenBlock> open_blocks(bucket_count, OpenBlock{no_block, uint32_t(block_rows)});
      ChildReader<Child> reader(store);

      while(true)
        {
          size_t chunk = next_chunk.fetch_add(1, std::memory_order_relaxed);
          if(chunk >= chunk_count)
            {
              break;
            }

          const size_t chunk_begin = chunk * chunk_pairs;
          const size_t chunk_end = std::min(chunk_begin + chunk_pairs, pair_count);
          const Child * const chunk_children = reader.get(chunk_begin, chunk_end);
          for(size_t batch_begin = chunk_begin; batch_begin < chunk_end; batch_begin += batch_pairs)
            {
              const size_t batch_end = std::min(batch_begin + batch_pairs, chunk_end);

              // start loading the map entries of the batch after this one
              const size_t ahead_end = std::min(batch_end + batch_pairs, chunk_end);
              for(size_t i = (batch_end - chunk_begin) * 3; i < (ahead_end - chunk_begin) * 3; ++i)
                {
                  __builtin_prefetch(next_map + chunk_children[i], 0, 3);
                }

              for(size_t i = batch_begin; i < batch_end; ++i)
                {
                  Row row = make_row<Row, Child>(chunk_children + (i - chunk_begin) * 3, next_map, i);
                  if(row_constant(row))
                    {
                      curr_map[i + 2] = row.transitions[0];
                      continue;
                    }

                  size_t bucket = pick_bucket(row);
                  OpenBlock& open_block = open_blocks[bucket];
                  if(open_block.used == block_rows)
                    {
                      if(open_block.block != no_block)
                        {
                          block_info_data[open_block.block] = uint32_t(bucket) | (uint32_t(block_rows) << 16);
                        }
                      size_t block = next_block.fetch_add(1, std::memory_order_relaxed);
                      assert(block < block_capacity);
                      pool.populate_ahead(block * block_rows, (block + 1) * block_rows);
                      open_block.block = uint32_t(block);
                      open_block.used = 0;
                    }
                  pool_data[size_t(open_block.block) * block_rows + open_block.used] = row;
                  ++open_block.used;
                }
            }
        }

      for(size_t bucket = 0; bucket < bucket_count; ++bucket)
        {
          const OpenBlock& open_block = open_blocks[bucket];
          if(open_block.block != no_block)
            {
              block_info_data[open_block.block] = uint32_t(bucket) | (open_block.used << 16);
            }
        }
    });
  }

  // 3. list the blocks of each bucket

  const size_t blocks_used = next_block.load();
  std::vector<size_t> bucket_block_begin(bucket_count + 1, 0);
  std::vector<size_t> bucket_rows(bucket_count, 0);
  for(size_t block = 0; block < blocks_used; ++block)
    {
      uint32_t info = block_info_data[block];
      ++bucket_block_begin[size_t(info & 0xffff) + 1];
      bucket_rows[info & 0xffff] += info >> 16;
    }
  for(size_t bucket = 0; bucket < bucket_count; ++bucket)
    {
      bucket_block_begin[bucket + 1] += bucket_block_begin[bucket];
    }
  std::vector<uint32_t> bucket_blocks(blocks_used);
  {
    std::vector<size_t> fill(bucket_block_begin.begin(), bucket_block_begin.end() - 1);
    for(size_t block = 0; block < blocks_used; ++block)
      {
        uint32_t info = block_info_data[block];
        bucket_blocks[fill[info & 0xffff]++] = uint32_t(block);
      }
  }

  timer.next(PHASE_SORT);

  // 4. sort each bucket and count its distinct rows. the sorted rows
  // go back into the same blocks.

  std::vector<size_t> bucket_order(bucket_count);
  for(size_t bucket = 0; bucket < bucket_count; ++bucket)
    {
      bucket_order[bucket] = bucket;
    }
  std::sort(bucket_order.begin(), bucket_order.end(), [&](size_t a, size_t b)
  {
    return (bucket_rows[a] > bucket_rows[b]) || ((bucket_rows[a] == bucket_rows[b]) && (a < b));
  });

  std::vector<size_t> bucket_unique(bucket_count, 0);

  auto sort_bucket = [&](size_t bucket, Row *scratch, bool parallel_sort)
  {
    const size_t rows = bucket_rows[bucket];

    size_t copied = 0;
    for(size_t b = bucket_block_begin[bucket]; b < bucket_block_begin[bucket + 1]; ++b)
      {
        size_t block = bucket_blocks[b];
        size_t used = block_info_data[block] >> 16;
        std::memcpy(static_cast<void *>(scratch + copied), pool_data + block * block_rows, used * sizeof(Row));
        copied += used;
      }
    assert(copied == rows);

#if BINARY_MEM_PARALLEL
    if(parallel_sort)
      {
        tbb::parallel_sort(scratch, scratch + rows, RowLess());
      }
    else
#endif
      {
        (void) parallel_sort;
        std::sort(scratch, scratch + rows, RowLess());
      }

    size_t unique_count = 0;
    for(size_t i = 0; i < rows; ++i)
      {
        if((i == 0) || !row_same(scratch[i - 1], scratch[i]))
          {
            ++unique_count;
          }
      }
    bucket_unique[bucket] = unique_count;

    copied = 0;
    for(size_t b = bucket_block_begin[bucket]; b < bucket_block_begin[bucket + 1]; ++b)
      {
        size_t block = bucket_blocks[b];
        size_t used = block_info_data[block] >> 16;
        std::memcpy(static_cast<void *>(pool_data + block * block_rows), scratch + copied, used * sizeof(Row));
        copied += used;
      }
  };

  // buckets too big for a per-thread buffer get the whole machine,
  // one at a time. only happens if a huge share of the pairs have
  // nearly the same transitions.
  const size_t big_bucket_rows = size_t(1) << 26;
  size_t order_begin = 0;
  while((order_begin < bucket_count) && (bucket_rows[bucket_order[order_begin]] > big_bucket_rows))
    {
      size_t bucket = bucket_order[order_begin];
      BigArray<Row> scratch(bucket_rows[bucket]);
      sort_bucket(bucket, scratch.data(), true);
      ++order_begin;
    }

  {
    Padded<std::atomic<size_t>> next_order_padded;
    std::atomic<size_t>& next_order = next_order_padded.value;
    next_order.store(order_begin);
    run_threads(threads, [&](int)
    {
      BigArray<Row> scratch;
      while(true)
        {
          size_t order = next_order.fetch_add(1, std::memory_order_relaxed);
          if(order >= bucket_count)
            {
              break;
            }

          size_t bucket = bucket_order[order];
          size_t rows = bucket_rows[bucket];
          if(rows == 0)
            {
              continue;
            }
          if(scratch.size() < rows)
            {
              // buckets come in decreasing size, so this happens once
              scratch.allocate(rows, ARRAY_MANUAL);
            }
          sort_bucket(bucket, scratch.data(), false);
        }
    });
  }

  timer.next(PHASE_EMIT);

  // 5. number the distinct rows across buckets and write them out

  std::vector<size_t> bucket_state_begin(bucket_count + 1, 0);
  for(size_t bucket = 0; bucket < bucket_count; ++bucket)
    {
      bucket_state_begin[bucket + 1] = bucket_state_begin[bucket] + bucket_unique[bucket];
    }
  const size_t unique_count = bucket_state_begin[bucket_count];
  check_layer_size(unique_count);

  dfa_state_t * const output = open_layer(unique_count + 2);

  {
    Padded<std::atomic<size_t>> next_order_padded;
    std::atomic<size_t>& next_order = next_order_padded.value;
    next_order.store(0);
    run_threads(threads, [&](int)
    {
      while(true)
        {
          size_t order = next_order.fetch_add(1, std::memory_order_relaxed);
          if(order >= bucket_count)
            {
              break;
            }

          const size_t bucket = bucket_order[order];

          // state of the previous distinct row
          size_t state = bucket_state_begin[bucket] + 1;
          Row previous = {};
          bool have_previous = false;

          for(size_t b = bucket_block_begin[bucket]; b < bucket_block_begin[bucket + 1]; ++b)
            {
              const size_t block = bucket_blocks[b];
              const size_t used = block_info_data[block] >> 16;
              const Row *rows = pool_data + block * block_rows;

              // the map writes are scattered, so get them started
              for(size_t i = 0; i < used; ++i)
                {
                  __builtin_prefetch(curr_map + size_t(rows[i].get_index()) + 2, 1, 3);
                }

              for(size_t i = 0; i < used; ++i)
                {
                  const Row& row = rows[i];
                  if(!have_previous || !row_same(previous, row))
                    {
                      ++state;
                      std::memcpy(output + state * 3, row.transitions, sizeof(row.transitions));
                      previous = row;
                      have_previous = true;
                    }
                  curr_map[size_t(row.get_index()) + 2] = dfa_state_t(state);
                }
            }

          assert(state == bucket_state_begin[bucket + 1] + 1);
        }
    });
  }

  timer.next(PHASE_WRITE);
  write_layer(unique_count + 2, std::move(output_array));
}

bool copy_operands()
{
  static const bool output = (std::getenv("DFA_GAMES_MEM_NO_COPY") == nullptr);
  return output;
}

// how many bytes of children one operation keeps in memory. layers
// past that go to files under scratch/binarydfa (see ChildStore).
//
// the default leaves most of the machine to the arrays that are read
// at random. it is far more than any operation needed up to the 6x6
// Breakthrough solve, so nothing changes there.
size_t children_budget_bytes()
{
  static const size_t output = []()
  {
    const char *env = std::getenv("DFA_GAMES_MEM_CHILDREN_GIB");
    if(env)
      {
        return size_t(std::strtod(env, nullptr) * double(size_t(1) << 30));
      }

    long pages = ::sysconf(_SC_PHYS_PAGES);
    long page_bytes = ::sysconf(_SC_PAGE_SIZE);
    if((pages <= 0) || (page_bytes <= 0))
      {
        return ~size_t(0);
      }
    return size_t(pages) / 5 * size_t(page_bytes);
  }();

  return output;
}

// arrays smaller than this stay in memory whatever the budget says
size_t children_spill_min_bytes()
{
  static const size_t output = []()
  {
    const char *env = std::getenv("DFA_GAMES_MEM_SPILL_MIN_MIB");
    return (env ? size_t(std::strtoull(env, nullptr, 10)) : size_t(64)) << 20;
  }();

  return output;
}

// set up the children of one layer. returns the bytes of memory
// used, which is zero if they went to a file.
template<class Child>
size_t allocate_children(ChildStore<Child>& store, size_t count, size_t bytes_in_memory)
{
  const size_t bytes = count * sizeof(Child);
  if((bytes >= children_spill_min_bytes()) &&
     (bytes_in_memory + bytes > children_budget_bytes()) &&
     store.allocate_file(count, "scratch/binarydfa"))
    {
      return 0;
    }

  store.allocate_memory(count);
  return bytes;
}

// copy the rows of an operand layer into huge pages if the layer is
// big enough and used enough for that to pay off. returns the rows
// to use.
const dfa_state_t *copy_rows(const dfa_state_t *rows, size_t layer_size, size_t pair_count, BigArray<dfa_state_t>& copy)
{
  const size_t bytes = layer_size * 3 * sizeof(dfa_state_t);
  if((bytes < (size_t(1) << 25)) || (pair_count < layer_size / 4))
    {
      return rows;
    }

  copy.allocate(layer_size * 3, ARRAY_MANUAL);
  dfa_state_t * const copy_data = copy.data();

  // each thread faults in and fills its own slice
  const size_t slice_bytes_min = size_t(1) << 24;
  const int threads = pick_threads(bytes, slice_bytes_min);
  const size_t slice_bytes = ((bytes / size_t(threads)) + huge_page_bytes - 1) & ~(huge_page_bytes - 1);
  run_threads(threads, [&](int thread)
  {
    size_t slice_begin = std::min(size_t(thread) * slice_bytes, bytes);
    size_t slice_end = (thread == threads - 1) ? bytes : std::min(slice_begin + slice_bytes, bytes);
    if(slice_begin < slice_end)
      {
        std::memcpy(reinterpret_cast<char *>(copy_data) + slice_begin,
                    reinterpret_cast<const char *>(rows) + slice_begin,
                    slice_end - slice_begin);
      }
  });

  return copy_data;
}

} // namespace

////////////////////////////////////////////////////////////
// entry point /////////////////////////////////////////////
////////////////////////////////////////////////////////////

bool BinaryDFA::build_quadratic_mem(const DFA& left_in, const DFA& right_in)
{
  // returns false without doing anything if this implementation does
  // not handle the inputs, in which case the caller falls back to the
  // original.

  static const bool disabled = (std::getenv("DFA_GAMES_KERNEL_OLD") != nullptr);
  if(disabled)
    {
      return false;
    }

  const int ndim = get_shape_size();
  for(int layer = 0; layer < ndim; ++layer)
    {
      if(get_layer_shape(layer) != 3)
        {
          return false;
        }
    }

  Profile profile("build_quadratic_mem");

  if(phase_verbose())
    {
      std::fill_n(phase_seconds, size_t(PHASE_COUNT), 0.0);
    }

  // which pairs are decided without looking further: both sides
  // constant, or one side a constant that fixes the result.

  uint8_t terminal[3][3];
  for(int left = 0; left < 3; ++left)
    {
      for(int right = 0; right < 3; ++right)
        {
          uint8_t decided = 2;
          if((left < 2) && (right < 2))
            {
              decided = uint8_t(leaf_func(left, right));
            }
          else if(left < 2)
            {
              if(leaf_func(left, 0) == leaf_func(left, 1))
                {
                  decided = uint8_t(leaf_func(left, 0));
                }
            }
          else if(right < 2)
            {
              if(leaf_func(0, right) == leaf_func(1, right))
                {
                  decided = uint8_t(leaf_func(0, right));
                }
            }
          terminal[left][right] = decided;
        }
    }

  const dfa_state_t initial_left = left_in.get_initial_state();
  const dfa_state_t initial_right = right_in.get_initial_state();
  {
    uint8_t decided = terminal[(initial_left < 2) ? initial_left : 2][(initial_right < 2) ? initial_right : 2];
    if(decided < 2)
      {
        this->set_initial_state(decided);
        return true;
      }
  }

  // forward pass: find the pairs of each layer and their children

  // the children of a layer are 32 bit indexes unless the next layer
  // turns out to have too many pairs for that.
  std::vector<ChildStore<uint32_t>> children_narrow{static_cast<size_t>(ndim)};
  std::vector<ChildStore<uint64_t>> children_wide{static_cast<size_t>(ndim)};
  std::vector<bool> layer_wide(static_cast<size_t>(ndim), false);
  std::vector<size_t> children_memory(static_cast<size_t>(ndim), 0);
  size_t children_memory_total = 0;
  int layers_wide = 0;
  int layers_spilled = 0;
  std::vector<size_t> pair_counts(static_cast<size_t>(ndim), 0);
  int layers_used = 0;
  {
    BigArray<uint64_t> curr_pairs(1);
    curr_pairs[0] = pack_pair(initial_left, initial_right);
    size_t curr_count = 1;
    size_t prev_count = 1;

    for(int layer = 0; layer < ndim; ++layer)
      {
        profile.tic("forward layer=" + std::to_string(layer));

        pair_counts[size_t(layer)] = curr_count;

        // the operands are read at random from here on. mappings of
        // their files use ordinary pages, where address translation
        // costs as much as the read itself once a layer is big, so
        // big layers are copied into huge pages first.
        const dfa_state_t *left_rows = left_in.get_layer_data(layer);
        const dfa_state_t *right_rows = right_in.get_layer_data(layer);
        BigArray<dfa_state_t> left_copy;
        BigArray<dfa_state_t> right_copy;
        if(copy_operands())
          {
            PhaseTimer timer(PHASE_COPY);
            left_rows = copy_rows(left_rows, left_in.get_layer_size(layer), curr_count, left_copy);
            right_rows = copy_rows(right_rows, right_in.get_layer_size(layer), curr_count, right_copy);
          }

        // guess the size of the next layer from how this one compares
        // with the one before. a low guess costs a rebuild of the
        // table, a high one some memory.
        size_t next_estimate = curr_count;
        if(layer + 1 < ndim)
          {
            double growth = std::clamp(double(curr_count) / double(prev_count), 1.0, 3.0);
            double estimate = double(curr_count) * growth;
            double product = double(left_in.get_layer_size(layer + 1)) * double(right_in.get_layer_size(layer + 1));
            next_estimate = size_t(std::min(estimate, product));

            // for testing: a guess that is far too low makes the table
            // get rebuilt several times per layer
            static const char * const estimate_percent = std::getenv("DFA_GAMES_MEM_ESTIMATE_PERCENT");
            if(estimate_percent)
              {
                next_estimate = size_t(double(next_estimate) * std::strtod(estimate_percent, nullptr) / 100.0);
              }
          }

        const bool last_layer = (layer == ndim - 1);
        BigArray<uint64_t> next_pairs;
        size_t next_count = expand_overflow;
        if(!force_wide())
          {
            ChildStore<uint32_t>& children = children_narrow[size_t(layer)];
            children_memory[size_t(layer)] = allocate_children(children, curr_count * 3, children_memory_total);
            next_count = expand_layer(terminal,
                                      left_rows,
                                      right_rows,
                                      next_estimate,
                                      last_layer,
                                      curr_pairs.data(),
                                      curr_count,
                                      children,
                                      next_pairs);
            if(next_count == expand_overflow)
              {
                // start this layer over with wider indexes
                children.release();
              }
          }
        if(next_count == expand_overflow)
          {
            ChildStore<uint64_t>& children = children_wide[size_t(layer)];
            children_memory[size_t(layer)] = allocate_children(children, curr_count * 3, children_memory_total);
            layer_wide[size_t(layer)] = true;
            ++layers_wide;
            next_count = expand_layer(terminal,
                                      left_rows,
                                      right_rows,
                                      next_estimate,
                                      last_layer,
                                      curr_pairs.data(),
                                      curr_count,
                                      children,
                                      next_pairs);
            assert(next_count != expand_overflow);
          }
        children_memory_total += children_memory[size_t(layer)];
        if(children_memory[size_t(layer)] == 0)
          {
            ++layers_spilled;
          }

        layers_used = layer + 1;
        if(next_count == 0)
          {
            break;
          }

        prev_count = curr_count;
        curr_pairs = std::move(next_pairs);
        curr_count = next_count;
      }
  }

  // backward pass: merge pairs with the same transitions into states

  LayerWriter writer([&](int layer, size_t layer_size, const dfa_state_t *transitions)
  {
    this->build_layer_write(layer, layer_size, transitions);
  });

  BigArray<uint32_t> next_map(2);
  next_map[0] = 0;
  next_map[1] = 1;

  for(int layer = layers_used - 1; layer >= 0; --layer)
    {
      profile.tic("backward layer=" + std::to_string(layer));

      const size_t pair_count = pair_counts[size_t(layer)];

      BigArray<uint32_t> curr_map(pair_count + 2);
      curr_map[0] = 0;
      curr_map[1] = 1;

      auto write_layer = [&](size_t layer_size, BigArray<dfa_state_t>&& transitions)
      {
        writer.submit(layer, layer_size, std::move(transitions));
      };

      // rows carry the index of their pair in this layer, while the
      // children are indexes into the next one, so the two widths are
      // separate questions.
      const bool wide_rows = force_wide() || (pair_count > narrow_limit());
      if(layer_wide[size_t(layer)])
        {
          const ChildStore<uint64_t>& children = children_wide[size_t(layer)];
          if(wide_rows)
            {
              reduce_layer<PairRow64>(children, pair_count, next_map.data(), curr_map.data(), write_layer);
            }
          else
            {
              reduce_layer<PairRow32>(children, pair_count, next_map.data(), curr_map.data(), write_layer);
            }
          children_wide[size_t(layer)].release();
        }
      else
        {
          const ChildStore<uint32_t>& children = children_narrow[size_t(layer)];
          if(wide_rows)
            {
              reduce_layer<PairRow64>(children, pair_count, next_map.data(), curr_map.data(), write_layer);
            }
          else
            {
              reduce_layer<PairRow32>(children, pair_count, next_map.data(), curr_map.data(), write_layer);
            }
          children_narrow[size_t(layer)].release();
        }

      next_map = std::move(curr_map);
    }

  profile.tic("write");

  {
    PhaseTimer timer(PHASE_WRITE);
    writer.finish();
  }

  profile.tic("initial state");

  // the first pair of the first layer is the initial pair
  this->set_initial_state(next_map[2]);

  if(phase_verbose())
    {
      size_t pair_total = 0;
      size_t pair_max = 0;
      for(size_t pair_count : pair_counts)
        {
          pair_total += pair_count;
          pair_max = std::max(pair_max, pair_count);
        }

      std::cout << "build_quadratic_mem pairs=" << pair_total << " maxpairs=" << pair_max << " states=" << this->states()
                << " wide=" << layers_wide << " spilled=" << layers_spilled;
      for(int phase = 0; phase < PHASE_COUNT; ++phase)
        {
          std::cout << " " << phase_names[phase] << "=" << phase_seconds[phase] << "s";
        }
      std::cout << std::endl;
    }

  return true;
}

////////////////////////////////////////////////////////////
// linear case /////////////////////////////////////////////
////////////////////////////////////////////////////////////

namespace
{

// one word of a set of states plus the number of states in the words
// before it, so the rank of a state takes a single memory access.
struct RankWord
{
  uint64_t bits;
  uint64_t before;
};
static_assert(sizeof(RankWord) == 16);

inline size_t rank_of(const RankWord *rank_words, dfa_state_t state)
{
  const RankWord& word = rank_words[state >> 6];
  return size_t(word.before) + size_t(__builtin_popcountll(word.bits & ((uint64_t(1) << (state & 63)) - 1)));
}

} // namespace

bool BinaryDFA::build_linear_mem(const DFA& left_in, const DFA& right_in)
{
  // same result as the rest of build_linear(), state for state: every
  // right state reachable under the left DFA's constraints becomes
  // one output state, in the same order, and nothing is merged. the
  // difference is that the passes over the states run in parallel
  // and the output layers are assembled in memory.
  //
  // returns false without doing anything if this implementation does
  // not handle the inputs.

  static const bool disabled = (std::getenv("DFA_GAMES_KERNEL_OLD") != nullptr);
  if(disabled)
    {
      return false;
    }

  const int ndim = get_shape_size();
  for(int layer = 0; layer < ndim; ++layer)
    {
      if(get_layer_shape(layer) != 3)
        {
          return false;
        }
    }

  Profile profile("build_linear_mem");

  // which characters the left DFA allows in each layer

  std::vector<std::array<bool, 3>> left_filters{static_cast<size_t>(ndim)};
  {
    dfa_state_t left_state = left_in.get_initial_state();
    for(int layer = 0; layer < ndim; ++layer)
      {
        const dfa_state_t *left_row = left_in.get_layer_data(layer) + size_t(left_state) * 3;

        dfa_state_t next_left_state = 0;
        for(size_t c = 0; c < 3; ++c)
          {
            left_filters[size_t(layer)][c] = (left_row[c] != 0);
            if(left_row[c] != 0)
              {
                next_left_state = left_row[c];
              }
          }
        assert(next_left_state);
        left_state = next_left_state;
      }
    assert(left_state == 1);
  }

  // forward pass: mark the right states that can be reached

  profile.tic("reachable");

  std::vector<BigArray<uint64_t>> reachable{static_cast<size_t>(ndim)};
  reachable[0].allocate((right_in.get_layer_size(0) + 63) / 64);
  {
    dfa_state_t initial_right = right_in.get_initial_state();
    reachable[0][initial_right >> 6] |= uint64_t(1) << (initial_right & 63);
  }

  const size_t chunk_words = 256;

  for(int layer = 0; layer < ndim - 1; ++layer)
    {
      const size_t curr_words = (right_in.get_layer_size(layer) + 63) / 64;
      const size_t next_words = (right_in.get_layer_size(layer + 1) + 63) / 64;
      reachable[size_t(layer) + 1].allocate(next_words);

      const uint64_t * const curr_bits = reachable[size_t(layer)].data();
      uint64_t * const next_bits = reachable[size_t(layer) + 1].data();
      const dfa_state_t * const right_rows = right_in.get_layer_data(layer);
      const std::array<bool, 3> filter = left_filters[size_t(layer)];

      const size_t chunk_count = (curr_words + chunk_words - 1) / chunk_words;
      Padded<std::atomic<size_t>> next_chunk_padded;
      std::atomic<size_t>& next_chunk = next_chunk_padded.value;
      next_chunk.store(0);

      run_threads(pick_threads(curr_words, 4 * chunk_words), [&](int)
      {
        while(true)
          {
            size_t chunk = next_chunk.fetch_add(1, std::memory_order_relaxed);
            if(chunk >= chunk_count)
              {
                break;
              }

            const size_t word_begin = chunk * chunk_words;
            const size_t word_end = std::min(word_begin + chunk_words, curr_words);
            for(size_t word = word_begin; word < word_end; ++word)
              {
                uint64_t bits = curr_bits[word];
                while(bits)
                  {
                    size_t state = word * 64 + size_t(__builtin_ctzll(bits));
                    bits &= bits - 1;

                    const dfa_state_t *right_row = right_rows + state * 3;
                    for(size_t c = 0; c < 3; ++c)
                      {
                        if(!filter[c])
                          {
                            continue;
                          }

                        dfa_state_t next_state = right_row[c];
                        uint64_t *next_word = next_bits + (next_state >> 6);
                        uint64_t next_mask = uint64_t(1) << (next_state & 63);
                        // most states are already marked by the time
                        // they come up again, so look before locking
                        if(!(__atomic_load_n(next_word, __ATOMIC_RELAXED) & next_mask))
                          {
                            __atomic_fetch_or(next_word, next_mask, __ATOMIC_RELAXED);
                          }
                      }
                  }
              }
          }
      });
    }

  // rank index of each layer's reachable states, plus the terminal
  // pseudo-layer where both constants count as reachable.

  profile.tic("rank");

  std::vector<BigArray<RankWord>> rank_words{static_cast<size_t>(ndim) + 1};
  std::vector<size_t> reachable_counts(static_cast<size_t>(ndim) + 1, 0);
  for(int layer = 0; layer < ndim; ++layer)
    {
      const size_t words = (right_in.get_layer_size(layer) + 63) / 64;
      rank_words[size_t(layer)].allocate(words);

      const uint64_t *bits = reachable[size_t(layer)].data();
      RankWord *layer_rank_words = rank_words[size_t(layer)].data();
      size_t before = 0;
      for(size_t word = 0; word < words; ++word)
        {
          layer_rank_words[word].bits = bits[word];
          layer_rank_words[word].before = before;
          before += size_t(__builtin_popcountll(bits[word]));
        }
      reachable_counts[size_t(layer)] = before;

      reachable[size_t(layer)].release();
    }
  rank_words[size_t(ndim)].allocate(1);
  rank_words[size_t(ndim)][0].bits = 3;
  rank_words[size_t(ndim)][0].before = 0;
  reachable_counts[size_t(ndim)] = 2;

  // prune if nothing reachable at the end

  if(reachable_counts[size_t(ndim) - 1] == 0)
    {
      this->set_initial_state(0);
      return true;
    }

  // backward pass: rewrite the reachable states

  LayerWriter writer([&](int layer, size_t layer_size, const dfa_state_t *transitions)
  {
    this->build_layer_write(layer, layer_size, transitions);
  });

  BigArray<dfa_state_t> next_changed(2);
  next_changed[0] = leaf_func(1, 0);
  next_changed[1] = leaf_func(1, 1);

  for(int layer = ndim - 1; layer >= 0; --layer)
    {
      profile.tic("states layer=" + std::to_string(layer));

      const size_t curr_words = (right_in.get_layer_size(layer) + 63) / 64;
      const size_t curr_count = reachable_counts[size_t(layer)];
      if(curr_count + 2 >= size_t(DFA_STATE_MAX))
        {
          throw std::runtime_error("binary operation output has more than 2^32 states in one layer, which dfa_state_t cannot index");
        }

      const RankWord * const curr_rank_words = rank_words[size_t(layer)].data();
      const RankWord * const next_rank_words = rank_words[size_t(layer) + 1].data();
      const dfa_state_t * const next_changed_data = next_changed.data();
      const dfa_state_t * const right_rows = right_in.get_layer_data(layer);
      const std::array<bool, 3> filter = left_filters[size_t(layer)];

      BigArray<dfa_state_t> curr_changed(curr_count);
      dfa_state_t * const curr_changed_data = curr_changed.data();

      BigArray<dfa_state_t> output_array((curr_count + 2) * 3);
      dfa_state_t * const output = output_array.data();
      for(size_t c = 0; c < 3; ++c)
        {
          output[c] = 0;
          output[3 + c] = 1;
        }

      const size_t chunk_count = (curr_words + chunk_words - 1) / chunk_words;
      Padded<std::atomic<size_t>> next_chunk_padded;
      std::atomic<size_t>& next_chunk = next_chunk_padded.value;
      next_chunk.store(0);

      run_threads(pick_threads(curr_words, 4 * chunk_words), [&](int)
      {
        const size_t batch_states = 32;
        size_t batch_in[batch_states];
        size_t batch_ranks[batch_states * 3];

        while(true)
          {
            size_t chunk = next_chunk.fetch_add(1, std::memory_order_relaxed);
            if(chunk >= chunk_count)
              {
                break;
              }

            const size_t word_begin = chunk * chunk_words;
            const size_t word_end = std::min(word_begin + chunk_words, curr_words);

            // output states are numbered in the order the reachable
            // states come in
            size_t rank = size_t(curr_rank_words[word_begin].before);

            size_t word = word_begin;
            uint64_t bits = (word < word_end) ? curr_rank_words[word].bits : 0;
            while(true)
              {
                // collect a batch of reachable states
                size_t batch_size = 0;
                while(batch_size < batch_states)
                  {
                    if(bits == 0)
                      {
                        ++word;
                        if(word >= word_end)
                          {
                            break;
                          }
                        bits = curr_rank_words[word].bits;
                        continue;
                      }
                    batch_in[batch_size++] = word * 64 + size_t(__builtin_ctzll(bits));
                    bits &= bits - 1;
                  }
                if(batch_size == 0)
                  {
                    break;
                  }

                // the lookups below are scattered, so start each
                // stage's loads for the whole batch before using them
                for(size_t b = 0; b < batch_size; ++b)
                  {
                    const dfa_state_t *right_row = right_rows + batch_in[b] * 3;
                    for(size_t c = 0; c < 3; ++c)
                      {
                        if(filter[c])
                          {
                            __builtin_prefetch(next_rank_words + (right_row[c] >> 6), 0, 3);
                          }
                      }
                  }
                for(size_t b = 0; b < batch_size; ++b)
                  {
                    const dfa_state_t *right_row = right_rows + batch_in[b] * 3;
                    for(size_t c = 0; c < 3; ++c)
                      {
                        if(filter[c])
                          {
                            size_t next_rank = rank_of(next_rank_words, right_row[c]);
                            batch_ranks[b * 3 + c] = next_rank;
                            __builtin_prefetch(next_changed_data + next_rank, 0, 3);
                          }
                      }
                  }
                for(size_t b = 0; b < batch_size; ++b)
                  {
                    dfa_state_t *transitions_out = output + (rank + 2) * 3;
                    dfa_state_t transitions_max = 0;
                    dfa_state_t transitions_min = ~dfa_state_t(0);
                    for(size_t c = 0; c < 3; ++c)
                      {
                        dfa_state_t transition = filter[c] ? next_changed_data[batch_ranks[b * 3 + c]] : 0;
                        transitions_out[c] = transition;
                        transitions_max = std::max(transitions_max, transition);
                        transitions_min = std::min(transitions_min, transition);
                      }

                    if(transitions_max == 0)
                      {
                        // reject state
                        curr_changed_data[rank] = 0;
                      }
                    else if((transitions_max == 1) && (transitions_min == 1))
                      {
                        // accept state
                        curr_changed_data[rank] = 1;
                      }
                    else
                      {
                        curr_changed_data[rank] = dfa_state_t(rank + 2);
                      }

                    ++rank;
                  }
              }

            assert(rank == ((word_end < curr_words) ? size_t(curr_rank_words[word_end].before) : curr_count));
          }
      });

      writer.submit(layer, curr_count + 2, std::move(output_array));

      rank_words[size_t(layer) + 1].release();
      next_changed = std::move(curr_changed);
    }

  profile.tic("write");

  writer.finish();

  profile.tic("initial state");

  // the first layer has exactly one reachable state
  assert(reachable_counts[0] == 1);
  this->set_initial_state(next_changed[0]);

  return true;
}

