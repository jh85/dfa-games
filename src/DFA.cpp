// DFA.cpp

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <deque>
#include <exception>
#include <iomanip>
#include <mutex>
#include <numeric>
#include <ranges>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>

#include "DFA.h"
#include "Profile.h"
#include "parallel.h"
#include "utils.h"

static int next_dfa_id = 0;

std::vector<std::string> get_layer_file_names(int ndim, std::string directory)
{
  std::vector<std::string> output;

  for(int layer = 0; layer < ndim; ++layer)
    {
      output.push_back(directory + "/layer=" + std::to_string(layer));
    }

  return output;
}

std::string create_directory(std::string directory)
{
  mkdir(directory.c_str(), 0700);
  return directory;
}

void remove_directory(std::string directory)
{
  // If the path is a symlink (e.g. an offloaded dfas_by_hash entry pointing
  // into /mnt/dfa-cold), replace the symlink itself.  Do NOT opendir through
  // it: the old behavior unlinked every file inside the remote directory and
  // then failed rmdir (ENOTDIR), destroying offloaded content (2026-09-22).
  struct stat st;
  if(lstat(directory.c_str(), &st) == 0 && S_ISLNK(st.st_mode))
    {
      if(unlink(directory.c_str()))
	{
	  perror("DFA save unlink symlink");
	  throw std::runtime_error("DFA save unlink symlink failed");
	}
      return;
    }

  DIR *dir = opendir(directory.c_str());
  if(dir)
    {
      // DFA was previously saved with this name?

      for(struct dirent *dirent = readdir(dir);
	  dirent;
	  dirent = readdir(dir))
	{
	  if(strncmp(dirent->d_name, ".", sizeof(dirent->d_name)) &&
	     strncmp(dirent->d_name, "..", sizeof(dirent->d_name)))
	    {
	      std::string old_file_name = directory + "/" + dirent->d_name;
	      int unlink_ret = unlink(old_file_name.c_str());
	      if(unlink_ret)
		{
		  perror("DFA save unlink");
		  throw std::runtime_error("DFA save unlink failed");
		}
	    }
	}

      closedir(dir);

      int rmdir_ret = rmdir(directory.c_str());
      if(rmdir_ret)
	{
	  perror("DFA save rmdir");
	  throw std::runtime_error("DFA save rmdir failed");
	}
    }
}

// the directory of a new temporary DFA.
//
// a directory that an earlier process left behind under the same name
// (it died, or it still held DFAs when it exited) is emptied first.
// its files must not be written to: a layer file in it can be a hard
// link to the layer of a saved DFA (see DFA::link_layer), and filling
// in the new DFA's states would change the saved DFA as well.
std::string create_temporary_directory(std::string directory)
{
  if(mkdir(directory.c_str(), 0700) == 0)
    {
      return directory;
    }
  if(errno != EEXIST)
    {
      perror(("DFA mkdir " + directory).c_str());
      throw std::runtime_error("DFA mkdir failed");
    }

  remove_directory(directory);
  if(mkdir(directory.c_str(), 0700))
    {
      perror(("DFA mkdir " + directory).c_str());
      throw std::runtime_error("DFA mkdir failed");
    }
  return directory;
}

////////////////////////////////////////////////////////////
// lifetimes of saved DFAs /////////////////////////////////
////////////////////////////////////////////////////////////

// DFA_GAMES_CACHE_LIMIT_GIB=N bounds the disk space taken by DFAs
// that this process saved and has no more use for: no DFA object
// refers to them, and no name that the process will read again (the
// move graph's node outputs) points to them. They stay on disk for
// the caches to find, most recently used last, and the oldest are
// deleted once together they take more than N GiB. N=0 deletes each
// as soon as it is out of use.
//
// DFAs saved under any name outside of the caches are kept for good,
// as are all DFAs that were on disk before the process started. The
// names of deleted DFAs left behind in the caches point nowhere,
// which reads as "not built yet" to everything that looks them up.
//
// Without the variable nothing is ever deleted, as before, and the
// caches of a solve grow to many times the size of its results.

namespace
{
  struct SavedDFA
  {
    // DFA objects of this process using the directory
    int objects = 0;
    // names that this process will read again
    int pins = 0;
    // made by this process, and not saved under a lasting name
    bool disposable = false;
    // size of the layer files
    size_t bytes = 0;
    // place in the queue of DFAs out of use, or zero when in use
    uint64_t unused_order = 0;
  };

  std::mutex saved_dfas_mutex;
  std::unordered_map<std::string, SavedDFA> saved_dfas;

  // by hash: which characters lead anywhere in each layer of a DFA,
  // as far as some DFA object of this process has worked it out (see
  // DFA::note_layer_summary; -1 for a layer nobody looked at). kept
  // for as long as the process runs, so that loading a DFA another
  // time does not mean reading all of it another time.
  std::unordered_map<std::string, std::vector<int>> saved_layer_summaries;

  // DFAs out of use, oldest first. entries whose order no longer
  // matches their DFA's are stale: the DFA was used again since.
  std::deque<std::pair<std::string, uint64_t>> unused_queue;
  uint64_t unused_order_last = 0;
  size_t unused_bytes = 0;

  // negative when there is no limit
  double get_cache_limit_gib()
  {
    static const double limit = []()
    {
      const char *env = std::getenv("DFA_GAMES_CACHE_LIMIT_GIB");
      if(!env)
	{
	  return -1.0;
	}

      char *env_end = 0;
      double value = std::strtod(env, &env_end);
      if((env_end == env) || (*env_end != 0) || !(value >= 0.0))
	{
	  throw std::runtime_error("DFA_GAMES_CACHE_LIMIT_GIB must be a number of GiB, zero or more");
	}
      return value;
    }();
    return limit;
  }

  enum NameKind {NAME_CACHE, NAME_PIN, NAME_LASTING};

  NameKind get_name_kind(const std::string& name_in)
  {
    std::string top = name_in.substr(0, name_in.find('/'));
    if(top == "move_nodes")
      {
	return NAME_PIN;
      }
    if(top.ends_with("_cache"))
      {
	return NAME_CACHE;
      }
    return NAME_LASTING;
  }

  // the functions below are called with saved_dfas_mutex held

  // add what one DFA object knows about its layers to what is kept
  // for the DFA with this hash.
  void saved_dfa_note_summaries(const std::string& hash, const std::vector<int>& layer_summaries_in)
  {
    std::vector<int>& kept = saved_layer_summaries[hash];
    if(kept.size() != layer_summaries_in.size())
      {
	kept = layer_summaries_in;
	return;
      }

    for(size_t layer = 0; layer < layer_summaries_in.size(); ++layer)
      {
	if(kept[layer] < 0)
	  {
	    kept[layer] = layer_summaries_in[layer];
	  }
      }
  }

  void saved_dfa_use(SavedDFA& saved)
  {
    if(saved.unused_order)
      {
	assert(unused_bytes >= saved.bytes);
	unused_bytes -= saved.bytes;
	saved.unused_order = 0;
      }
  }

  void saved_dfa_check(const std::string& hash)
  {
    auto search = saved_dfas.find(hash);
    if(search == saved_dfas.end())
      {
	return;
      }

    SavedDFA& saved = search->second;
    if((saved.objects > 0) || (saved.pins > 0))
      {
	return;
      }

    if(!saved.disposable || (get_cache_limit_gib() < 0.0))
      {
	// not ours to delete: nothing left to keep track of
	saved_dfas.erase(search);
	return;
      }

    // out of use from now on

    assert(saved.unused_order == 0);
    saved.unused_order = ++unused_order_last;
    unused_queue.emplace_back(hash, saved.unused_order);
    unused_bytes += saved.bytes;

    // delete the DFAs longest out of use while over the limit

    const double unused_bytes_max = get_cache_limit_gib() * double(size_t(1) << 30);
    while((double(unused_bytes) > unused_bytes_max) && !unused_queue.empty())
      {
	std::pair<std::string, uint64_t> oldest = unused_queue.front();
	unused_queue.pop_front();

	auto oldest_search = saved_dfas.find(oldest.first);
	if((oldest_search == saved_dfas.end()) ||
	   (oldest_search->second.unused_order != oldest.second))
	  {
	    continue;
	  }

	assert(oldest_search->second.objects == 0);
	assert(oldest_search->second.pins == 0);
	assert(unused_bytes >= oldest_search->second.bytes);
	unused_bytes -= oldest_search->second.bytes;
	saved_dfas.erase(oldest_search);

	remove_directory("scratch/dfas_by_hash/" + oldest.first);
      }
  }
}

bool DFA::cache_limited()
{
  return get_cache_limit_gib() >= 0.0;
}

DFATransitionsReference::DFATransitionsReference(const MemoryMap<dfa_state_t>& layer_transitions_in,
						 size_t state_in,
						 int layer_shape_in)
  : layer_transitions(layer_transitions_in),
    offset(state_in * size_t(layer_shape_in)),
    layer_shape(layer_shape_in)
{
  assert(layer_shape > 0);
  size_t size_temp = layer_transitions.size();
  assert(offset < size_temp);
  assert(offset + layer_shape <= size_temp);
}

DFATransitionsReference::DFATransitionsReference(const DFATransitionsReference& reference_in)
  : layer_transitions(reference_in.layer_transitions),
    offset(reference_in.offset),
    layer_shape(reference_in.layer_shape)
{
  size_t size_temp = layer_transitions.size();
  assert(offset < size_temp);

  assert(layer_shape > 0);
  assert(offset + layer_shape <= size_temp);
}

// summary of the transitions of a layer's states for the linear
// bound: bit c is set if some state has a transition on character c
// that does not reject, and bit 30 if some transition goes straight
// to the accept state. the two constant states are left out by the
// callers.

// Make a file that was just written end after its first bytes_in bytes.
//
// Nearly always it ends there already, and then this must not call
// ftruncate(): XFS writes a file's pending data to disk and waits for
// it whenever the file is truncated, also when the size stays what it
// was. That turns every layer written into a synchronous disk write,
// which is most of the time a big operation takes and is pointless for
// the many DFAs that are deleted again within seconds. Durability is
// DFA::sync_files()'s job.
// open a layer file that bytes_in bytes are about to be written to,
// from its start.
//
// the file exists already when the layer had its two constant states
// and room for more. writing less than its length means cutting the
// file short afterwards, and XFS makes that expensive: a file that was
// cut is written to disk when it is closed (xfs_file_release and
// XFS_ITRUNCATED), which took milliseconds for each small layer of
// each DFA and added up to a third of the time of a mid-sized solve.
// a file that would have to be cut is replaced by a new one instead.
static int open_layer_file_for_write(const std::string& file_name, size_t bytes_in)
{
  struct stat stat_buffer;
  if((stat(file_name.c_str(), &stat_buffer) == 0) &&
     (size_t(stat_buffer.st_size) > bytes_in))
    {
      if(unlink(file_name.c_str()))
	{
	  perror(("unlink " + file_name).c_str());
	  throw std::runtime_error("unlink() failed");
	}
    }

  int fildes = open(file_name.c_str(), O_RDWR | O_CREAT, S_IRUSR | S_IWUSR);
  if(fildes == -1)
    {
      perror(("open " + file_name).c_str());
      throw std::runtime_error("open() failed");
    }
  return fildes;
}

// map a layer's file for writing with room for size_in transitions,
// as MemoryMap<dfa_state_t>(file_name_in, size_in) does, but without
// ever cutting a file short (see open_layer_file_for_write): a file
// that is too long is replaced. keep_in tells whether the transitions
// it holds are still needed, which then means copying them.
static void map_layer_file_for_write(MemoryMap<dfa_state_t>& transitions_in,
				     const std::string& file_name_in,
				     size_t size_in,
				     bool keep_in)
{
  struct stat stat_buffer;
  if((stat(file_name_in.c_str(), &stat_buffer) == 0) &&
     (size_t(stat_buffer.st_size) > size_in * sizeof(dfa_state_t)))
    {
      std::vector<dfa_state_t> kept;
      if(keep_in)
	{
	  transitions_in.mmap();
	  assert(transitions_in.size() >= size_in);
	  kept.assign(transitions_in.begin(), transitions_in.begin() + size_in);
	}
      transitions_in.munmap();

      int fildes = open_layer_file_for_write(file_name_in, size_in * sizeof(dfa_state_t));
      if(keep_in)
	{
	  write_buffer(fildes, kept.data(), kept.size());
	}
      if(close(fildes))
	{
	  perror("close");
	  throw std::runtime_error("close() failed");
	}
    }

  transitions_in = MemoryMap<dfa_state_t>(file_name_in, size_in);
}

static void truncate_written_file(int fildes, size_t bytes_in)
{
  struct stat stat_buffer;
  if(fstat(fildes, &stat_buffer))
    {
      perror("fstat");
      throw std::runtime_error("fstat() failed");
    }
  if(size_t(stat_buffer.st_size) == bytes_in)
    {
      return;
    }

  if(ftruncate(fildes, bytes_in))
    {
      perror("ftruncate");
      throw std::runtime_error("ftruncate() failed");
    }
}

static const int LAYER_SUMMARY_ACCEPT = 1 << 30;
static const int LAYER_SUMMARY_SHAPE_MAX = 30;

static int summarize_transitions(const dfa_state_t *transitions, size_t state_count, int layer_shape)
{
  assert(layer_shape <= LAYER_SUMMARY_SHAPE_MAX);

  const size_t block_states = size_t(1) << 16;
  std::ranges::iota_view block_view(size_t(0), (state_count + block_states - 1) / block_states);

  auto summarize_block = [&](size_t block)
  {
    const size_t state_begin = block * block_states;
    const size_t state_end = std::min(state_begin + block_states, state_count);

    int summary = 0;
    const dfa_state_t *row = transitions + state_begin * size_t(layer_shape);
    for(size_t state = state_begin; state < state_end; ++state, row += layer_shape)
      {
	for(int c = 0; c < layer_shape; ++c)
	  {
	    summary |= int(row[c] != 0) << c;
	    summary |= (row[c] == 1) ? LAYER_SUMMARY_ACCEPT : 0;
	  }
      }
    return summary;
  };

  return TRY_PARALLEL_5(std::transform_reduce,
			block_view.begin(),
			block_view.end(),
			0,
			[](int a, int b) {return a | b;},
			summarize_block);
}

DFA::DFA(const dfa_shape_t& shape_in)
  : shape(shape_in),
    ndim(int(shape.size())),
    directory(create_temporary_directory("scratch/temp/" + std::to_string(next_dfa_id++))),
    layer_file_names(get_layer_file_names(int(shape_in.size()), directory)),
    layer_sizes(),
    layer_transitions(),
    size_cache(directory + "/size_cache", size_t(1)),
    temporary(true)
{
  assert(ndim > 0);

  mkdir(directory.c_str(), 0700);

  for(int layer = 0; layer < ndim; ++layer)
    {
      // initialize each layer with the two uniform states

      layer_sizes.push_back(2);
      // TODO: make sure initial layer size is big enough for giant
      // layer shapes
      layer_transitions.emplace_back(layer_file_names.at(layer), size_t(1024));

      int layer_shape = get_layer_shape(layer);
      for(dfa_state_t state = 0; state < 2; ++state)
	{
	  for(int c = 0; c < layer_shape; ++c)
	    {
	      layer_transitions[layer][state * layer_shape + c] = state;
	    }
	}
    }

  assert(layer_sizes.size() == ndim);
  assert(layer_file_names.size() == ndim);
  assert(layer_transitions.size() == ndim);

  layer_summaries.assign(size_t(ndim), -1);

  // finish size_cache initialization
  size_cache[0] = 0.0;
}

DFA::DFA(const dfa_shape_t& shape_in, std::string name_in)
  : shape(shape_in),
    ndim(int(shape.size())),
    directory("scratch/" + name_in),
    name(name_in),
    layer_file_names(get_layer_file_names(ndim, directory)),
    layer_sizes(),
    layer_transitions(),
    size_cache(directory + "/size_cache", size_t(1)),
    temporary(false)
{
  assert(shape.size() == ndim);

  for(int layer = 0; layer < ndim; ++layer)
    {
      layer_transitions.emplace_back(layer_file_names.at(layer));

      int layer_shape = get_layer_shape(layer);
      assert(layer_transitions[layer].size() % layer_shape == 0);
      layer_sizes.push_back(layer_transitions[layer].size() / layer_shape);
    }

  layer_summaries.assign(size_t(ndim), -1);

  MemoryMap<dfa_state_t> initial_state_mmap(directory + "/initial_state");
  if(initial_state_mmap.size() != 1)
    {
      throw std::runtime_error("initial_state file has an invalid size");
    }
  set_initial_state(initial_state_mmap[0]);

  hash = parse_hash(name_in);
  assert(hash);
  assert(hash->length() == 64);

  {
    std::lock_guard<std::mutex> lock(saved_dfas_mutex);
    SavedDFA& saved = saved_dfas[*hash];
    saved_dfa_use(saved);
    saved.objects += 1;
    saved.bytes = get_layers_bytes();
    auto summaries_search = saved_layer_summaries.find(*hash);
    if((summaries_search != saved_layer_summaries.end()) &&
       (summaries_search->second.size() == size_t(ndim)))
      {
	layer_summaries = summaries_search->second;
      }
  }
}

DFA::~DFA() noexcept(false)
{
  if(temporary)
    {
      remove_directory(directory);
    }
  else if(hash)
    {
      std::lock_guard<std::mutex> lock(saved_dfas_mutex);
      auto search = saved_dfas.find(*hash);
      if(search != saved_dfas.end())
	{
	  search->second.objects -= 1;
	  saved_dfa_check(*hash);
	}
    }

  if(linear_bound)
    {
      delete linear_bound;
      linear_bound = 0;
    }
}

dfa_state_t DFA::add_state(int layer, const DFATransitionsStaging& transitions)
{
  assert((0 <= layer) && (layer < ndim));

  int layer_shape = get_layer_shape(layer);
  assert(transitions.size() == layer_shape);

  // check for uniform states

  if(transitions[0] < 2)
    {
      bool is_uniform = true;
      for(int i = 1; i < layer_shape; ++i)
	{
	  if(transitions[i] != transitions[0])
	    {
	      is_uniform = false;
	      break;
	    }
	}

      if(is_uniform)
	{
	  return transitions[0];
	}
    }

  // add new state

  assert(layer_sizes[layer] < DFA_STATE_MAX);

  size_t current_offset = size_t(layer_sizes[layer]) * size_t(layer_shape);
  size_t next_offset = current_offset + size_t(layer_shape);

  MemoryMap<dfa_state_t>& current_transitions = layer_transitions[layer];
  size_t current_size = current_transitions.size();
  if(next_offset > current_size)
    {
      size_t next_size = current_size * 2;
      assert(next_size <= size_t(DFA_STATE_MAX));
      current_transitions = MemoryMap<dfa_state_t>(layer_file_names[layer], next_size);
    }

  size_t transition_bound = this->get_layer_size(layer + 1);
  for(int i = 0; i < layer_shape; ++i)
    {
      assert(transitions[i] < transition_bound);
      current_transitions[current_offset + i] = transitions[i];
    }

  return dfa_state_t(layer_sizes[layer]++);
}

dfa_state_t DFA::add_state_by_function(int layer, std::function<dfa_state_t(int)> transition_func)
{
  int layer_shape = this->get_layer_shape(layer);

  static DFATransitionsStaging transitions;
  transitions.resize(layer_shape);
  for(int i = 0; i < layer_shape; ++i)
    {
      transitions[i] = transition_func(i);
    }

  return add_state(layer, transitions);
}

dfa_state_t DFA::add_state_by_reference(int layer, const DFATransitionsReference& next_states)
{
  int layer_shape = this->get_layer_shape(layer);
  assert(next_states.get_layer_shape() == layer_shape);

  static DFATransitionsStaging temp_states;
  temp_states.resize(layer_shape);
  for(int i = 0; i < layer_shape; ++i)
    {
      temp_states[i] = next_states[i];
    }

  return this->add_state(layer, temp_states);
}

void DFA::note_layer_summary(int layer, const dfa_state_t *transitions_in, size_t layer_size_in) const
{
  // transitions_in holds all layer_size_in states of the layer.

  int layer_shape = get_layer_shape(layer);
  if(layer_shape > LAYER_SUMMARY_SHAPE_MAX)
    {
      return;
    }

  assert(layer_size_in >= 2);
  layer_summaries[layer] = summarize_transitions(transitions_in + 2 * size_t(layer_shape),
						 layer_size_in - 2,
						 layer_shape);
}

void DFA::build_layer(int layer, size_t layer_size_in, std::function<void(dfa_state_t, dfa_state_t *)> populate_func)
{
  assert(initial_state == ~dfa_state_t(0));
  assert(0 <= layer);
  assert(layer < ndim);

  assert(layer_sizes[layer] == 2);
  assert(2 <= layer_size_in);
  assert(layer_size_in < ~dfa_state_t(0));

  int layer_shape = get_layer_shape(layer);

  // close memory map and open file directly

  layer_transitions[layer].munmap();

  int fildes = open_layer_file_for_write(layer_transitions[layer].filename(),
					 size_t(layer_size_in) * size_t(layer_shape) * sizeof(dfa_state_t));

  // write file in chunks

  const size_t chunk_bytes_max = size_t(1) << 30; // 1GB
  const size_t chunk_transitions_max = chunk_bytes_max / sizeof(dfa_state_t);
  const size_t chunk_states_max = chunk_transitions_max / size_t(layer_shape);
  const size_t chunk_states = std::min(layer_size_in, chunk_states_max);
  assert(chunk_states >= 2);

  std::vector<dfa_state_t> chunk_buffer;
  chunk_buffer.reserve(chunk_states * layer_shape);

  std::vector<dfa_state_t> chunk_iota(chunk_states);
  std::iota(chunk_iota.begin(), chunk_iota.end(), 0);

  int layer_summary = (layer_shape <= LAYER_SUMMARY_SHAPE_MAX) ? 0 : -1;

  for(size_t chunk_start = 0; chunk_start < layer_size_in; chunk_start += chunk_states)
    {
      size_t chunk_end = std::min(chunk_start + chunk_states, layer_size_in);
      size_t chunk_size = chunk_end - chunk_start;
      chunk_buffer.resize(chunk_size * layer_shape);

      auto populate_buffer = [&](size_t i)
      {
        size_t state_id = chunk_start + i;
        assert(state_id <= DFA_STATE_MAX);
        populate_func(dfa_state_t(state_id), chunk_buffer.data() + i * layer_shape);
      };

      if(chunk_start == 0)
        {
          // constant state handling
          std::fill_n(chunk_buffer.begin(), layer_shape, 0);
          std::fill_n(chunk_buffer.begin() + layer_shape, layer_shape, 1);

          TRY_PARALLEL_3(std::for_each,
                         chunk_iota.begin() + 2,
                         chunk_iota.begin() + chunk_size,
                         populate_buffer);
        }
      else
        {
          TRY_PARALLEL_3(std::for_each,
                         chunk_iota.begin(),
                         chunk_iota.begin() + chunk_size,
                         populate_buffer);
        }

      if(layer_summary >= 0)
	{
	  size_t chunk_skip = (chunk_start == 0) ? 2 : 0;
	  layer_summary |= summarize_transitions(chunk_buffer.data() + chunk_skip * size_t(layer_shape),
						 chunk_size - chunk_skip,
						 layer_shape);
	}

      write_buffer(fildes, chunk_buffer.data(), chunk_buffer.size());
    }

  truncate_written_file(fildes, size_t(layer_size_in) * size_t(get_layer_shape(layer)) * sizeof(dfa_state_t));

    if(close(fildes))
    {
      perror("close");
      throw std::runtime_error("close() failed");
    }

  layer_sizes[layer] = layer_size_in;
  layer_summaries[layer] = layer_summary;
  // open layer transitions for read only
  layer_transitions[layer] = MemoryMap<dfa_state_t>(layer_file_names[layer], true);
  assert(layer_transitions[layer].size() == size_t(layer_size_in) * size_t(get_layer_shape(layer)));
}

dfa_state_t *DFA::build_layer_open(int layer, size_t layer_size_in)
{
  // size a layer for layer_size_in states and return its writable
  // transitions so the caller can fill in states 2 and up directly
  // (in parallel if it wants to). the two constant states are filled
  // in here.

  assert(initial_state == ~dfa_state_t(0));
  assert(0 <= layer);
  assert(layer < ndim);

  assert(layer_sizes[layer] == 2);
  assert(2 <= layer_size_in);
  assert(layer_size_in < ~dfa_state_t(0));

  int layer_shape = get_layer_shape(layer);

  map_layer_file_for_write(layer_transitions[layer], layer_file_names[layer], size_t(layer_size_in) * size_t(layer_shape), false);
  layer_sizes[layer] = layer_size_in;

  dfa_state_t *transitions = layer_transitions[layer].begin();
  for(dfa_state_t state = 0; state < 2; ++state)
    {
      for(int c = 0; c < layer_shape; ++c)
	{
	  transitions[state * layer_shape + c] = state;
	}
    }

  return transitions;
}

void DFA::build_layer_write(int layer, size_t layer_size_in, const dfa_state_t *transitions_in)
{
  // write a whole layer from memory. transitions_in holds every state
  // of the layer, constant states included.

  assert(initial_state == ~dfa_state_t(0));
  assert(0 <= layer);
  assert(layer < ndim);

  assert(layer_sizes[layer] == 2);
  assert(2 <= layer_size_in);
  assert(layer_size_in < ~dfa_state_t(0));

  int layer_shape = get_layer_shape(layer);
  for(dfa_state_t state = 0; state < 2; ++state)
    {
      for(int c = 0; c < layer_shape; ++c)
	{
	  assert(transitions_in[state * layer_shape + c] == state);
	}
    }

  layer_transitions[layer].munmap();

  size_t layer_transitions_size = size_t(layer_size_in) * size_t(layer_shape);

  int fildes = open_layer_file_for_write(layer_transitions[layer].filename(),
					 layer_transitions_size * sizeof(dfa_state_t));

  note_layer_summary(layer, transitions_in, layer_size_in);

  write_buffer(fildes, transitions_in, layer_transitions_size);

  truncate_written_file(fildes, layer_transitions_size * sizeof(dfa_state_t));

  if(close(fildes))
    {
      perror("close");
      throw std::runtime_error("close() failed");
    }

  layer_sizes[layer] = layer_size_in;
  // open layer transitions for read only
  layer_transitions[layer] = MemoryMap<dfa_state_t>(layer_file_names[layer], true);
  assert(layer_transitions[layer].size() == layer_transitions_size);
}

void DFA::copy_layer(int layer, const DFA& dfa_in)
{
  assert(dfa_in.ready());

  assert(initial_state == ~dfa_state_t(0));
  assert(0 <= layer);
  assert(layer < ndim);

  assert(layer_sizes[layer] == 2);
  assert(dfa_in.get_layer_size(layer) >= 2);

  layer_sizes[layer] = dfa_in.get_layer_size(layer);
  map_layer_file_for_write(layer_transitions[layer], layer_file_names[layer], size_t(layer_sizes[layer]) * size_t(get_layer_shape(layer)), false);
  assert(layer_transitions[layer].size() == dfa_in.layer_transitions[layer].size());

  // make sure the source layer is mapped
  dfa_in.layer_transitions[layer].mmap();

  TRY_PARALLEL_3(std::copy,
                 dfa_in.layer_transitions[layer].begin(),
                 dfa_in.layer_transitions[layer].end(),
                 layer_transitions[layer].begin());

  layer_summaries[layer] = dfa_in.layer_summaries[layer];
}

void DFA::link_layer(int layer, const DFA& dfa_in)
{
  // same result as copy_layer(), without copying: layer files are
  // never modified once their DFA is built, so this DFA can share
  // the file of dfa_in through a hard link. copies instead if the
  // file cannot be linked, as when it is on another file system.

  assert(dfa_in.ready());

  assert(initial_state == ~dfa_state_t(0));
  assert(0 <= layer);
  assert(layer < ndim);

  assert(layer_sizes[layer] == 2);
  assert(dfa_in.get_layer_size(layer) >= 2);

  static const bool link_disabled = (std::getenv("DFA_GAMES_NO_LINK") != nullptr);

  std::string link_name = layer_file_names[layer] + ".link";
  if(link_disabled ||
     link(dfa_in.layer_file_names[layer].c_str(), link_name.c_str()))
    {
      copy_layer(layer, dfa_in);
      return;
    }

  // swap the link in for this layer's placeholder file

  layer_transitions[layer].munmap();
  if(rename(link_name.c_str(), layer_file_names[layer].c_str()))
    {
      perror("link_layer rename");
      throw std::runtime_error("link_layer rename failed");
    }

  layer_sizes[layer] = dfa_in.get_layer_size(layer);
  layer_transitions[layer] = MemoryMap<dfa_state_t>(layer_file_names[layer], true);
  if(layer_transitions[layer].size() != size_t(layer_sizes[layer]) * size_t(get_layer_shape(layer)))
    {
      throw std::runtime_error("link_layer found a layer file of the wrong size");
    }

  layer_summaries[layer] = dfa_in.layer_summaries[layer];
}

void DFA::set_initial_state(dfa_state_t initial_state_in)
{
  assert(initial_state == ~dfa_state_t(0));

  assert(initial_state_in < get_layer_size(0));
  initial_state = initial_state_in;

  for(int layer = 0; layer < ndim; ++layer)
    {
      int layer_shape = get_layer_shape(layer);
      size_t expected_transitions_size = size_t(layer_sizes[layer]) * size_t(layer_shape);
      if(layer_transitions[layer].size() != expected_transitions_size)
	{
	  // the layer's file had room for more states than it got
	  map_layer_file_for_write(layer_transitions[layer], layer_file_names[layer], expected_transitions_size, true);
	}
    }

  assert(ready());
}

std::string DFA::calculate_hash_tree() const
{
  // hash that many threads can work on at once: each layer is cut
  // into pieces of a fixed size, the pieces are hashed on their own,
  // and the layer's hash is the hash of its pieces' hashes. the
  // DFA's hash covers the same header as calculate_hash() followed
  // by the layers' hashes. the values differ from calculate_hash()'s
  // by design, so the two kinds cannot be confused.

  const size_t piece_bytes = size_t(1) << 23;
  static const EVP_MD *hash_implementation = EVP_sha256();

  struct Piece
  {
    int layer;
    size_t piece;
  };
  std::vector<Piece> pieces;
  std::vector<std::vector<unsigned char>> layer_piece_hashes{static_cast<size_t>(ndim)};
  for(int layer = 0; layer < ndim; ++layer)
    {
      size_t layer_bytes = layer_transitions[layer].length();
      size_t layer_pieces = (layer_bytes + piece_bytes - 1) / piece_bytes;
      layer_piece_hashes[size_t(layer)].resize(layer_pieces * SHA256_DIGEST_LENGTH);
      for(size_t piece = 0; piece < layer_pieces; ++piece)
	{
	  pieces.push_back(Piece{layer, piece});
	}
    }

  auto hash_piece = [&](const Piece& piece)
  {
    size_t layer_bytes = layer_transitions[piece.layer].length();
    size_t piece_begin = piece.piece * piece_bytes;
    size_t piece_end = std::min(piece_begin + piece_bytes, layer_bytes);

    const unsigned char *layer_data = reinterpret_cast<const unsigned char *>(&(layer_transitions[piece.layer][0]));
    unsigned int output_length = 0;
    if(!EVP_Digest(layer_data + piece_begin,
		   piece_end - piece_begin,
		   layer_piece_hashes[size_t(piece.layer)].data() + piece.piece * SHA256_DIGEST_LENGTH,
		   &output_length,
		   hash_implementation,
		   NULL))
      {
	throw std::runtime_error("EVP_Digest failed");
      }
    assert(output_length == SHA256_DIGEST_LENGTH);
  };

  TRY_PARALLEL_3(std::for_each, pieces.begin(), pieces.end(), hash_piece);

  unsigned char hash_output[SHA256_DIGEST_LENGTH];
  EVP_MD_CTX *hash_context = EVP_MD_CTX_create();
  if(!hash_context)
    {
      throw std::runtime_error("EVP_MD_CTX_create failed");
    }

  static const char hash_kind[] = "dfa-games layered hash 1";
  EVP_DigestInit_ex(hash_context, hash_implementation, NULL);
  EVP_DigestUpdate(hash_context, hash_kind, sizeof(hash_kind));
  EVP_DigestUpdate(hash_context, &initial_state, sizeof(initial_state));
  EVP_DigestUpdate(hash_context, shape.data(), shape.size() * sizeof(shape[0]));
  EVP_DigestUpdate(hash_context, layer_sizes.data(), layer_sizes.size() * sizeof(layer_sizes[0]));
  for(int layer = 0; layer < ndim; ++layer)
    {
      const std::vector<unsigned char>& piece_hashes = layer_piece_hashes[size_t(layer)];
      unsigned char layer_hash[SHA256_DIGEST_LENGTH];
      unsigned int output_length = 0;
      if(!EVP_Digest(piece_hashes.data(), piece_hashes.size(), layer_hash, &output_length, hash_implementation, NULL))
	{
	  throw std::runtime_error("EVP_Digest failed");
	}
      EVP_DigestUpdate(hash_context, layer_hash, sizeof(layer_hash));
    }
  EVP_DigestFinal_ex(hash_context, hash_output, 0);
  EVP_MD_CTX_destroy(hash_context);

  std::stringstream ss;
  for(int i = 0; i < SHA256_DIGEST_LENGTH; i++)
    {
      ss << std::hex << std::setw(2) << std::setfill('0') << (int)hash_output[i];
    }

  return ss.str();
}

std::string DFA::calculate_hash() const
{
  Profile profile("calculate_hash");

  assert(ready());

  mmap();

  // DFA_GAMES_HASH=layered picks the hash that is computed in
  // parallel. the default stays the plain SHA-256 of the whole DFA,
  // which is what names every DFA saved so far.

  static const bool use_tree_hash = []()
  {
    const char *env = std::getenv("DFA_GAMES_HASH");
    if(!env || (std::string(env) == "sha256"))
      {
	return false;
      }
    if(std::string(env) == "layered")
      {
	return true;
      }
    throw std::runtime_error("DFA_GAMES_HASH must be sha256 or layered");
  }();
  if(use_tree_hash)
    {
      return calculate_hash_tree();
    }

  unsigned char hash_output[SHA256_DIGEST_LENGTH];
  static const EVP_MD *hash_implementation = EVP_sha256();
  static EVP_MD_CTX *hash_context = EVP_MD_CTX_create();

  EVP_DigestInit_ex(hash_context, hash_implementation, NULL);
  EVP_DigestUpdate(hash_context, &initial_state, sizeof(initial_state));
  EVP_DigestUpdate(hash_context, shape.data(), shape.size() * sizeof(shape[0]));
  EVP_DigestUpdate(hash_context, layer_sizes.data(), layer_sizes.size() * sizeof(layer_sizes[0]));
  for(int layer = 0; layer < ndim; ++layer)
    {
      EVP_DigestUpdate(hash_context, &(layer_transitions[layer][0]), layer_transitions[layer].length());
    }
  EVP_DigestFinal_ex(hash_context, hash_output, 0);

  std::stringstream ss;
  for(int i = 0; i < SHA256_DIGEST_LENGTH; i++)
    {
      ss << std::hex << std::setw(2) << std::setfill('0') << (int)hash_output[i];
    }

  return ss.str();
}

DFAIterator DFA::cbegin() const
{
  if(initial_state == 0)
    {
      return cend();
    }

  mmap();

  std::vector<int> characters;

  dfa_state_t current_state = initial_state;
  for(int layer = 0; layer < ndim; ++layer)
    {
      int layer_shape = get_layer_shape(layer);
      DFATransitionsReference transitions = get_transitions(layer, current_state);

      // scan for first accepted character
      for(characters.push_back(0);
	  (characters[layer] < layer_shape) && !transitions[characters[layer]];
	  ++characters[layer])
	{
	}
      assert(characters[layer] < layer_shape);
      assert(transitions[characters[layer]]);

      current_state = transitions[characters[layer]];
    }

  assert(current_state == 1);

  return DFAIterator(*this, characters);
}

DFAIterator DFA::cend() const
{
  std::vector<int> characters;
  characters.push_back(shape[0]);
  for(int layer = 1; layer < ndim; ++layer)
    {
      characters.push_back(0);
    }

  return DFAIterator(*this, characters);
}

bool DFA::contains(const DFAString& string_in) const
{
  // not int: layers of the 4x12 Breakthrough tablebase have more than
  // 2^31 states, and a state index that went through an int came out
  // sign-extended (assertion in get_transitions).
  dfa_state_t current_state = initial_state;
  for(int layer = 0; layer < ndim; ++layer)
    {
      current_state = this->get_transitions(layer, current_state)[string_in[layer]];
    }

  return current_state != 0;
}

std::string DFA::get_hash() const
{
  assert(ready());

  if(!hash)
    {
      hash = calculate_hash();
    }

  assert(hash->length() == 64);

  return *hash;
}

dfa_state_t DFA::get_initial_state() const
{
  assert(initial_state != ~dfa_state_t(0));
  return initial_state;
}

const dfa_state_t *DFA::get_layer_data(int layer) const
{
  assert((0 <= layer) && (layer < ndim));

  layer_transitions[layer].mmap();
  return layer_transitions[layer].begin();
}

size_t DFA::get_layers_bytes() const
{
  // roughly the disk space that the DFA's directory takes: every
  // file fills whole blocks and has an inode, which is most of the
  // space of a small DFA.

  const size_t block_bytes = 4096;
  const size_t inode_bytes = 512;

  // size_cache, initial_state and the directory itself
  size_t bytes = 3 * (block_bytes + inode_bytes);
  for(int layer = 0; layer < ndim; ++layer)
    {
      size_t layer_bytes = layer_sizes[layer] * size_t(get_layer_shape(layer)) * sizeof(dfa_state_t);
      bytes += (layer_bytes + block_bytes - 1) / block_bytes * block_bytes + inode_bytes;
    }
  return bytes;
}

int DFA::get_layer_shape(int layer) const
{
  assert((0 <= layer) && (layer < ndim));

  return shape.at(layer);
}

size_t DFA::get_layer_size(int layer) const
{
  assert(layer <= ndim);

  if(layer == ndim)
    {
      return 2;
    }

  return layer_sizes[layer];
}

const DFALinearBound& DFA::get_linear_bound() const
{
  Profile profile("get_linear_bound");

  if(!linear_bound)
    {
      assert(ready());

      std::vector<std::vector<bool>> bounds;
      bool reached_accept_all = initial_state == 1;

      mmap();

      for(int layer = 0; layer < ndim; ++layer)
	{
	  size_t layer_size = get_layer_size(layer);
	  int layer_shape = get_layer_shape(layer);
	  if(reached_accept_all)
	    {
	      bounds.emplace_back(layer_shape, true);
	      continue;
	    }

	  bounds.emplace_back(layer_shape, false);

	  std::vector<bool>& curr_bounds = bounds[layer];
	  const MemoryMap<dfa_state_t>& curr_transitions = layer_transitions[layer];

	  // narrow shape case

	  // narrow shape with the layer already summarized, or
	  // summarized now

	  if(layer_shape <= LAYER_SUMMARY_SHAPE_MAX)
	    {
	      if(layer_summaries[layer] < 0)
		{
		  note_layer_summary(layer, &(curr_transitions[0]), layer_size);
		}
	      int layer_summary = layer_summaries[layer];
	      assert(layer_summary >= 0);

	      if(layer_summary & LAYER_SUMMARY_ACCEPT)
		{
		  reached_accept_all = true;
		}
	      for(int i = 0; i < layer_shape; ++i)
		{
		  if(layer_summary & (1 << i))
		    {
		      curr_bounds[i] = true;
		    }
		}

	      continue;
	    }

	  // narrow shape case

	  if(layer_shape <= 32)
	    {
	      auto get_local = [&](dfa_state_t state_id)
		{
		  bool local_accept_all = false;
		  uint32_t local_bounds = 0;

		  size_t offset = state_id * layer_shape;
		  for(size_t i = 0; i < layer_shape; ++i)
		    {
		      if(curr_transitions[offset + i] == 1)
			{
			  local_accept_all = true;
			}
		      if(curr_transitions[offset + i])
			{
			  local_bounds |= 1 << i;
			}
		    }

		  return std::pair<bool, uint32_t>(local_accept_all, local_bounds);
		};

	      auto reduce_local = [](std::pair<bool, uint32_t> a, std::pair<bool, uint32_t> b)
	      {
		return std::pair<bool, uint32_t>(std::get<0>(a) || std::get<0>(b),
						 std::get<1>(a) | std::get<1>(b));
	      };

	      std::ranges::iota_view state_view(size_t(2), layer_size);

	      std::pair<bool, uint32_t> combined_bounds =
		TRY_PARALLEL_5(std::transform_reduce,
			       state_view.begin(),
			       state_view.end(),
			       (std::pair<bool, uint32_t>(false, 0)),
			       reduce_local,
			       get_local);

	      if(std::get<0>(combined_bounds))
		{
		  reached_accept_all = true;
		}
	      for(int i = 0; i < 32; ++i)
		{
		  if(std::get<1>(combined_bounds) & (1 << i))
		    {
		      curr_bounds[i] = true;
		    }
		}

	      continue;
	    }

	  // general shape case

	  size_t num_transitions = layer_size * layer_shape;
	  for(size_t i = 2 * layer_shape; i < num_transitions; ++i)
	    {
	      dfa_state_t t = curr_transitions[i];
	      if(t == 1)
		{
		  reached_accept_all = true;
		}
	      if(t)
		{
		  curr_bounds[i % layer_shape] = true;
		}
	    }
	}

      linear_bound = new DFALinearBound(shape, bounds);

      if(hash)
	{
	  // the layers may have been read just now to find this out.
	  // keep the result for the next time this DFA is loaded.
	  std::lock_guard<std::mutex> lock(saved_dfas_mutex);
	  saved_dfa_note_summaries(*hash, layer_summaries);
	}
    }

  return *linear_bound;
}

std::string DFA::get_name() const
{
  if(name != "")
    {
      return name;
    }

  std::stringstream output;
  output << this;
  return output.str();
}

const dfa_shape_t& DFA::get_shape() const
{
  return shape;
}

int DFA::get_shape_size() const
{
  return int(shape.size());
}

DFATransitionsReference DFA::get_transitions(int layer, size_t state_index) const
{
  assert(layer < ndim);
  assert(state_index < layer_sizes[layer]);
  return DFATransitionsReference(layer_transitions[layer], state_index, get_layer_shape(layer));
}

bool DFA::is_constant(bool constant_in) const
{
  assert(ready());
  return initial_state == int(constant_in);
}

bool DFA::is_linear() const
{
  assert(ready());

  if(initial_state < 2)
    {
      // degenerate, but treat this as linear
      return true;
    }

  mmap();

  dfa_state_t curr_accept_state = initial_state;
  for(int layer = 0; layer < ndim; ++layer)
    {
      int layer_shape = this->get_layer_shape(layer);
      DFATransitionsReference transitions = get_transitions(layer, curr_accept_state);

      int next_accept_state = 0;
      int i = 0;
      for(; i < layer_shape; ++i)
	{
	  if(transitions[i] != 0)
	    {
	      next_accept_state = transitions[i];
	      break;
	    }
	}
      // DFA construction should guarantee at least one non-rejecting
      // transition.
      assert(next_accept_state != 0);

      for(; i < layer_shape; ++i)
	{
	  if(transitions[i] == 0)
	    {
	      continue;
	    }
	  else if(transitions[i] != next_accept_state)
	    {
	      return false;
	    }
	}

      curr_accept_state = next_accept_state;
    }

  return true;
}

void DFA::mmap() const
{
  for(int layer = 0; layer < ndim; ++layer)
    {
      layer_transitions[layer].mmap();
    }
}

void DFA::munmap() const
{
  for(int layer = 0; layer < ndim; ++layer)
    {
      layer_transitions[layer].munmap();
    }
}

std::optional<std::string> DFA::parse_hash(std::string name_in)
{
  std::string hash_prefix = "dfas_by_hash/";
  if(name_in.starts_with(hash_prefix))
    {
      assert(name_in.length() == hash_prefix.length() + 64);
      std::string hash = name_in.substr(hash_prefix.length());
      assert(hash.length() == 64);
      return std::optional<std::string>(hash);
    }

  // read symbolic link which should be pointing to hash directory.

  std::string directory = "scratch/" + name_in;
  char link_target[1024] = {0};
  ssize_t ret = readlink(directory.c_str(), link_target, sizeof(link_target) - 1);
  if(ret >= 0)
    {
      std::string link_target_string(link_target);
      if(link_target_string.length() < hash_prefix.length() + 64)
        {
          // not long enough for prefix + hash
          return std::optional<std::string>();
        }

      size_t hash_offset = link_target_string.length() - hash_prefix.length() - 64;
      if(link_target_string.substr(hash_offset, hash_prefix.length()) == hash_prefix)
	{
	  std::string hash = link_target_string.substr(hash_offset + hash_prefix.length());
	  return std::optional<std::string>(hash);
	}
    }
  else if(errno != ENOENT)
    {
      perror("readlink");
    }

  return std::optional<std::string>();
}

bool DFA::ready() const
{
  return initial_state != ~dfa_state_t(0);
}

void DFA::save(std::string name_in) const
{
  assert(!name_in.starts_with("dfas_by_hash/"));

  save_by_hash();

  std::string symlink_path = std::string("scratch/") + name_in;

  // add symbolic link to existing directory in dfas_by_hash/
  std::string symlink_target = "dfas_by_hash/" + get_hash();
  for(char c : name_in)
    {
      if(c == '/')
	{
	  symlink_target = "../" + symlink_target;
	}
    }

  NameKind name_kind = get_name_kind(name_in);
  std::optional<std::string> hash_before = (name_kind == NAME_PIN) ? parse_hash(name_in) : std::optional<std::string>();

  if(name_kind == NAME_LASTING)
    {
      // results are flushed to disk before they get their name even
      // when DFA_GAMES_NO_SYNC leaves everything else to the
      // operating system: a solve resumes from them after a crash.
      sync_files();
    }

  unlink(symlink_path.c_str());

  int ret = symlink(symlink_target.c_str(), symlink_path.c_str());
  if(ret)
    {
      perror(("DFA save symlink " + symlink_path).c_str());
      throw std::runtime_error("DFA save symlink failed");
    }

  {
    std::lock_guard<std::mutex> lock(saved_dfas_mutex);
    if(name_kind == NAME_PIN)
      {
	SavedDFA& saved = saved_dfas[get_hash()];
	saved_dfa_use(saved);
	saved.pins += 1;

	// the name no longer keeps what it pointed to before
	if(hash_before)
	  {
	    auto search = saved_dfas.find(*hash_before);
	    if((search != saved_dfas.end()) && (search->second.pins > 0))
	      {
		search->second.pins -= 1;
		saved_dfa_check(*hash_before);
	      }
	  }
      }
    else if(name_kind == NAME_LASTING)
      {
	auto search = saved_dfas.find(get_hash());
	if(search != saved_dfas.end())
	  {
	    search->second.disposable = false;
	  }
      }
  }

  name = name_in;
}

void DFA::sync_files() const
{
  // waits until the files of a saved DFA are on disk.

  assert(!temporary);

  std::vector<std::string> file_names = layer_file_names;
  file_names.push_back(directory + "/size_cache");
  file_names.push_back(directory + "/initial_state");

  auto sync_file = [](const std::string& file_name)
  {
    int fildes = open(file_name.c_str(), O_RDONLY);
    if(fildes == -1)
      {
	perror(("DFA sync open " + file_name).c_str());
	throw std::runtime_error("DFA sync open failed");
      }
    if(fsync(fildes))
      {
	perror(("DFA sync fsync " + file_name).c_str());
	throw std::runtime_error("DFA sync fsync failed");
      }
    if(close(fildes))
      {
	perror(("DFA sync close " + file_name).c_str());
	throw std::runtime_error("DFA sync close failed");
      }
  };

  // the files at the same time: each fsync() waits for the file
  // system's log to reach the disk, and calls that wait together
  // share one write of it. one after another they took 0.1 s each
  // on a busy file system.

  const size_t sync_threads = std::min(file_names.size(), size_t(16));
  std::atomic<size_t> next_file(0);
  std::mutex error_mutex;
  std::exception_ptr error;
  {
    std::vector<std::thread> threads;
    for(size_t t = 0; t < sync_threads; ++t)
      {
	threads.emplace_back([&]()
	{
	  try
	    {
	      for(size_t i = next_file++; i < file_names.size(); i = next_file++)
		{
		  sync_file(file_names[i]);
		}
	    }
	  catch(...)
	    {
	      std::lock_guard<std::mutex> lock(error_mutex);
	      if(!error)
		{
		  error = std::current_exception();
		}
	    }
	});
      }
    for(std::thread& thread : threads)
      {
	thread.join();
      }
  }
  if(error)
    {
      std::rethrow_exception(error);
    }

  // and then the directory holding them
  sync_file(directory);
}

void DFA::release_name(std::string name_in)
{
  // removes a name given by save(). the DFA itself stays, unless
  // DFA_GAMES_CACHE_LIMIT_GIB has it deleted for being out of use.

  assert(!name_in.starts_with("dfas_by_hash/"));

  std::optional<std::string> hash_before = parse_hash(name_in);

  std::string symlink_path = std::string("scratch/") + name_in;
  unlink(symlink_path.c_str());

  if(hash_before && (get_name_kind(name_in) == NAME_PIN))
    {
      std::lock_guard<std::mutex> lock(saved_dfas_mutex);
      auto search = saved_dfas.find(*hash_before);
      if((search != saved_dfas.end()) && (search->second.pins > 0))
	{
	  search->second.pins -= 1;
	  saved_dfa_check(*hash_before);
	}
    }
}

void DFA::save_by_hash() const
{
  assert(ready());
  if(!temporary)
    {
      return;
    }

  std::string directory_new = std::string("scratch/dfas_by_hash/") + get_hash();
  // TODO: check if hash directory already exists and share carefully

  // flush state to disk, so that a DFA found under its hash after a
  // system crash is complete. DFA_GAMES_NO_SYNC leaves the flushing
  // to the operating system: faster, but after a crash or power loss
  // (not after the program alone dying) the DFAs saved last cannot
  // be trusted.

  static const bool sync_on_save = (std::getenv("DFA_GAMES_NO_SYNC") == nullptr);

  if(sync_on_save)
    {
      for(int layer = 0; layer < ndim; ++layer)
	{
	  layer_transitions.at(layer).msync();
	}

      size_cache.msync();
    }

  // write initial state to disk
  MemoryMap<dfa_state_t> initial_state_mmap(directory + "/initial_state", size_t(1));
  initial_state_mmap[0] = initial_state;
  if(sync_on_save)
    {
      initial_state_mmap.msync();
    }

  struct stat directory_new_stat;
  bool directory_new_existed = (lstat(directory_new.c_str(), &directory_new_stat) == 0);

  remove_directory(directory_new);

  int ret = rename(directory.c_str(), directory_new.c_str());
  if(ret)
    {
      perror("DFA save rename");
      throw std::runtime_error("DFA save rename failed");
    }

  {
    std::lock_guard<std::mutex> lock(saved_dfas_mutex);
    SavedDFA& saved = saved_dfas[get_hash()];
    saved_dfa_use(saved);
    saved.objects += 1;
    saved.bytes = get_layers_bytes();
    if(!directory_new_existed)
      {
	saved.disposable = true;
      }
    saved_dfa_note_summaries(get_hash(), layer_summaries);
  }

  // repoint internal state at new directory

  directory = directory_new;
  layer_file_names = get_layer_file_names(int(shape.size()), directory_new);

  for(int layer = 0; layer < ndim; ++layer)
    {
      // switch layer memory maps to the new file names so they do not
      // break on munmap. has an implied flush.
      layer_transitions[layer] = MemoryMap<dfa_state_t>(layer_file_names[layer]);
      assert(layer_transitions[layer].size() == size_t(layer_sizes[layer]) * size_t(shape[layer]));
    }

  temporary = false;
}

void DFA::set_name(std::string name_in) const
{
  name = name_in;
}

double DFA::size() const
{
  assert(ready());

  if(initial_state == 0)
    {
      assert(size_cache[0] == 0.0);
      return 0.0;
    }

  if(size_cache[0] == 0.0)
    {
      Profile profile("size");

      mmap();

      std::vector<double> previous_counts({0, 1}); // reject, accept
      for(int layer = ndim - 1; layer >= 0; --layer)
	{
	  int layer_shape = this->get_layer_shape(layer);

	  size_t layer_size = get_layer_size(layer);
	  std::vector<double> current_counts(layer_size);
          const double *current_counts_first = &current_counts.at(0);
          TRY_PARALLEL_3(std::for_each, current_counts.begin(), current_counts.end(), [&](double& state_count_out)
          {
            size_t state_index = &state_count_out - current_counts_first;
            DFATransitionsReference transitions = this->get_transitions(layer, state_index);

            double state_count = 0;
            for(int i = 0; i < layer_shape; ++i)
              {
                state_count += previous_counts.at(transitions[i]);
              }

            state_count_out = state_count;
          });

          std::swap(current_counts, previous_counts);
	}

      size_cache[0] = previous_counts.at(initial_state);
    }

  assert(size_cache[0] >= 1.0);

  return size_cache[0];
}

size_t DFA::states() const
{
  size_t states_out = 0;

  for(int layer = 0; layer < ndim; ++layer)
    {
      size_t layer_size = get_layer_size(layer);
      assert(layer_size > 0);
      states_out += layer_size;
    }

  return states_out;
}

DFAIterator::DFAIterator(const DFA& dfa_in, const std::vector<int>& characters_in)
  : shape(dfa_in.get_shape()),
    ndim(int(shape.size())),
    dfa(dfa_in),
    characters(characters_in)
{
  assert(characters.size() == ndim);

  if(characters[0] < shape[0])
    {
      // not at end
      for(int i = 1; i < ndim; ++i)
	{
	  assert(characters[i] < shape[i]);
	}
    }
  else
    {
      // unique end
      assert(characters[0] == shape[0]);
      for(int i = 1; i < ndim; ++i)
	{
	  assert(characters[i] == 0);
	}
    }
}

DFAString DFAIterator::operator*() const
{
  assert(characters[0] < shape[0]);

  return DFAString(shape, characters);
}

DFAIterator& DFAIterator::operator++()
{
  assert(characters[0] < shape[0]);

  std::vector<dfa_state_t> states;
  states.push_back(dfa.get_initial_state());
  for(int layer = 0; layer < ndim; ++layer)
    {
      assert(characters.at(layer) < shape[layer]);
      states.push_back(dfa.get_transitions(layer, states[layer]).at(characters[layer]));
      assert(states.at(layer + 1) < dfa.get_layer_size(layer + 1));
    }
  assert(states.size() == ndim + 1);
  assert(states[ndim] == 1);

  // advancing is like incrementing a number with carrying, except we
  // also have to skip over non-accepting states.

  states.pop_back();
  assert(states.size() == characters.size());
  while(states.size())
    {
      assert(states.size() == characters.size());

      int layer = int(states.size()) - 1;
      int layer_shape = dfa.get_layer_shape(layer);

      DFATransitionsReference transitions = dfa.get_transitions(layer, states[layer]);

      // scan for the next accepting character choice
      assert(characters[layer] < layer_shape);
      for(++characters[layer]; // initial advancement
	  ((characters[layer] < layer_shape) &&
	   !transitions[characters[layer]]);
	  ++characters[layer])
	{
	}
      if(characters[layer] < layer_shape)
	{
	  // found an accepting character/state
	  assert(states.size() == characters.size());
	  states.push_back(transitions[characters[layer]]);
	  assert(states.size() == characters.size() + 1);
	  break;
	}

      // no more character choices work at this layer
      characters.pop_back();
      states.pop_back();
    }

  if(states.size() == 0)
    {
      // no more accepting strings
      characters.push_back(shape[0]);
      for(int layer = 1; layer < ndim; ++layer)
	{
	  characters.push_back(0);
	}

      return *this;
    }

  // fill forward from accepting state found

  assert(states.size() == characters.size() + 1);

  for(int layer = int(characters.size()); layer < ndim; ++layer)
    {
      // figure out first matching character for next layer
      int layer_shape = dfa.get_layer_shape(layer);
      DFATransitionsReference transitions = dfa.get_transitions(layer, states[layer]);

      for(characters.push_back(0);
	  ((characters[layer] < layer_shape) &&
	   (transitions[characters[layer]] == 0));
	  ++characters[layer])
	{
	}

      assert(characters.at(layer) < layer_shape);
      assert(transitions[characters[layer]]);

      states.push_back(transitions[characters[layer]]);
    }
  assert(states.size() == ndim + 1);
  assert(states[ndim] == 1);
  assert(characters.size() == ndim);

  // done

  return *this;
}

bool DFAIterator::operator<(const DFAIterator& right_in) const
{
  for(int i = 0; i < ndim; ++i)
    {
      int l = characters[i];
      int r = right_in.characters[i];
      if(l < r)
	{
	  return true;
	}
      else if(l > r)
	{
	  return false;
	}
    }

  return false;
}

DFALinearBound::DFALinearBound(const dfa_shape_t& shape_in, const std::vector<std::vector<bool>>& bounds_in)
  : shape(shape_in),
    bounds(bounds_in)
{
}

bool DFALinearBound::operator<=(const DFALinearBound& bounds_right) const
{
  assert(shape == bounds_right.shape);

  int ndim = int(shape.size());
  for(int layer = 0; layer < ndim; ++layer)
    {
      int layer_shape = shape[layer];
      for(int c = 0; c < layer_shape; ++c)
	{
	  if(bounds[layer][c] && !bounds_right.bounds[layer][c])
	    {
	      return false;
	    }
	}
    }

  return true;
}

bool DFALinearBound::check_bound(int layer_in, int character_in) const
{
  assert(0 <= layer_in);
  assert(layer_in < shape.size());

  int layer_shape = shape[layer_in];
  assert(0 <= character_in);
  assert(character_in < layer_shape);

  return bounds[layer_in][character_in];
}

bool DFALinearBound::check_fixed(int layer_in, int character_in) const
{
  assert(0 <= layer_in);
  assert(layer_in < shape.size());

  int layer_shape = shape[layer_in];
  assert(character_in < shape[layer_in]);
  for(int c = 0; c < layer_shape; ++c)
    {
      if(bounds[layer_in][c] && (c != character_in))
	{
	  return false;
	}
    }

  return true;
}

DFAString::DFAString(const dfa_shape_t& shape_in, const std::vector<int>& characters_in)
  : shape(shape_in),
    characters(characters_in)
{
  int ndim = int(shape.size());
  assert(characters.size() == ndim);

  for(int i = 0; i < ndim; ++i)
    {
      assert(characters.at(i) < shape.at(i));
    }
}

int DFAString::operator[](int layer_in) const
{
  return characters.at(layer_in);
}

const dfa_shape_t& DFAString::get_shape() const
{
  return shape;
}

std::string DFAString::to_string() const
{
  std::string output("");

  output += "[";
  for(int i = 0; i < characters.size() - 1; ++i)
    {
      output += std::to_string(characters[i]) + ", ";
    }
  if(characters.size() > 0)
    {
      output += std::to_string(characters.back());
    }
  output += "]";

  return output;
}
