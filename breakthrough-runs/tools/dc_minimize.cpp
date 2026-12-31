// dc_minimize.cpp : experiment, not part of the solver.
//
// How much smaller can a DFA get if it only has to be right on a care
// set? Given a DFA F and a care set C (both ternary, same number of
// layers), builds a DFA F' that agrees with F on every string of C and
// is free elsewhere, using the sibling substitution heuristic known
// from BDDs as "restrict": wherever a transition leads to strings
// that are all outside C, it is redirected to wherever a sibling
// transition goes, and the result is reduced as usual.
//
// usage: dc_minimize NDIM F_DIR C_DIR [VARIANT]
//
// F_DIR and C_DIR are DFA directories (initial_state, layer=K files).
// Prints the states of F, of C, and of F' per variant of the heuristic.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

struct StoredDFA
{
  int ndim = 0;
  uint32_t initial = 0;
  std::vector<const uint32_t *> layers;
  std::vector<size_t> layer_sizes;
  size_t states = 0;

  void load(const std::string& dir, int ndim_in)
  {
    ndim = ndim_in;
    {
      FILE *f = fopen((dir + "/initial_state").c_str(), "rb");
      if(!f || fread(&initial, sizeof(initial), 1, f) != 1)
        {
          fprintf(stderr, "cannot read %s/initial_state\n", dir.c_str());
          exit(1);
        }
      fclose(f);
    }
    for(int layer = 0; layer < ndim; ++layer)
      {
        char name[64];
        snprintf(name, sizeof(name), "/layer=%d", layer);
        std::string path = dir + name;
        int fd = open(path.c_str(), O_RDONLY);
        if(fd < 0)
          {
            snprintf(name, sizeof(name), "/layer=%02d", layer);
            path = dir + name;
            fd = open(path.c_str(), O_RDONLY);
          }
        if(fd < 0)
          {
            fprintf(stderr, "cannot open layer %d of %s\n", layer, dir.c_str());
            exit(1);
          }
        struct stat st;
        fstat(fd, &st);
        void *p = (st.st_size > 0) ? mmap(nullptr, size_t(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0) : nullptr;
        close(fd);
        layers.push_back(static_cast<const uint32_t *>(p));
        layer_sizes.push_back(size_t(st.st_size) / 12);
        states += size_t(st.st_size) / 12;
      }
  }
};

inline uint64_t mix64(uint64_t x)
{
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return x;
}

// open addressing set of nonzero 64 bit keys with the index each was given
class IndexTable
{
  std::vector<uint64_t> keys;
  std::vector<uint32_t> values;
  size_t mask = 0;
  size_t used = 0;

  void grow()
  {
    std::vector<uint64_t> old_keys;
    std::vector<uint32_t> old_values;
    old_keys.swap(keys);
    old_values.swap(values);
    size_t capacity = old_keys.empty() ? 1024 : old_keys.size() * 2;
    keys.assign(capacity, 0);
    values.assign(capacity, 0);
    mask = capacity - 1;
    for(size_t i = 0; i < old_keys.size(); ++i)
      {
        if(old_keys[i])
          {
            size_t p = mix64(old_keys[i]) & mask;
            while(keys[p])
              {
                p = (p + 1) & mask;
              }
            keys[p] = old_keys[i];
            values[p] = old_values[i];
          }
      }
  }

public:

  // returns the index of key, giving it next_index if it is new
  uint32_t find_or_add(uint64_t key, uint32_t next_index, bool& added)
  {
    if(used * 2 >= keys.size())
      {
        grow();
      }
    size_t p = mix64(key) & mask;
    while(keys[p])
      {
        if(keys[p] == key)
          {
            added = false;
            return values[p];
          }
        p = (p + 1) & mask;
      }
    keys[p] = key;
    values[p] = next_index;
    ++used;
    added = true;
    return next_index;
  }

  size_t size() const
  {
    return used;
  }
};

const uint32_t CHILD_DC = 0xffffffffu; // all strings below are outside the care set
// child entries: 0 or 1 decided, CHILD_DC, else index of the pair in the next layer plus two

struct Row
{
  uint32_t t[3];
};

inline uint64_t hash_row(const Row& r)
{
  return mix64(mix64(uint64_t(r.t[0]) * 0x9e3779b97f4a7c15ULL + r.t[1]) + r.t[2] * 0xc2b2ae3d27d4eb4fULL);
}

} // namespace

int main(int argc, char **argv)
{
  if(argc < 4)
    {
      fprintf(stderr, "usage: dc_minimize NDIM F_DIR C_DIR [VARIANTS]\n");
      return 1;
    }

  const int ndim = atoi(argv[1]);
  StoredDFA f, c;
  f.load(argv[2], ndim);
  c.load(argv[3], ndim);
  const int variants = (argc >= 5) ? atoi(argv[4]) : 3;

  // forward: pairs (f state, c state) with c state not rejecting

  std::vector<std::vector<uint32_t>> children(static_cast<size_t>(ndim));
  std::vector<size_t> pair_counts(static_cast<size_t>(ndim), 0);

  std::vector<uint64_t> curr_pairs;
  if(c.initial == 0)
    {
      printf("care set is empty\n");
      return 0;
    }
  curr_pairs.push_back((uint64_t(f.initial) << 32) | c.initial);

  int layers_used = 0;
  size_t pair_total = 0;
  for(int layer = 0; layer < ndim; ++layer)
    {
      const uint32_t *f_rows = f.layers[size_t(layer)];
      const uint32_t *c_rows = c.layers[size_t(layer)];
      std::vector<uint32_t>& layer_children = children[size_t(layer)];
      layer_children.resize(curr_pairs.size() * 3);
      pair_counts[size_t(layer)] = curr_pairs.size();
      pair_total += curr_pairs.size();

      IndexTable table;
      std::vector<uint64_t> next_pairs;
      for(size_t i = 0; i < curr_pairs.size(); ++i)
        {
          uint32_t fs = uint32_t(curr_pairs[i] >> 32);
          uint32_t cs = uint32_t(curr_pairs[i]);
          for(int x = 0; x < 3; ++x)
            {
              uint32_t fn = (fs < 2) ? fs : f_rows[size_t(fs) * 3 + size_t(x)];
              uint32_t cn = c_rows[size_t(cs) * 3 + size_t(x)];
              uint32_t entry;
              if(cn == 0)
                {
                  entry = CHILD_DC;
                }
              else if(fn < 2)
                {
                  // constant below, whatever the care set looks like
                  entry = fn;
                }
              else
                {
                  uint64_t key = ((uint64_t(fn) << 32) | cn) + 1;
                  bool added = false;
                  uint32_t index = table.find_or_add(key, uint32_t(next_pairs.size()), added);
                  if(added)
                    {
                      next_pairs.push_back(key - 1);
                    }
                  entry = index + 2;
                }
              layer_children[i * 3 + size_t(x)] = entry;
            }
        }

      layers_used = layer + 1;
      if(next_pairs.empty())
        {
          break;
        }
      curr_pairs.swap(next_pairs);
    }

  printf("F states %zu, C states %zu, pairs %zu\n", f.states, c.states, pair_total);

  // backward, once per variant of the substitution rule

  size_t best = ~size_t(0);
  for(int variant = 0; variant < variants; ++variant)
    {
      // value of each pair of the next layer: 0, 1, CHILD_DC, or state id >= 2
      std::vector<uint32_t> next_value;
      size_t total_states = 0;

      for(int layer = layers_used - 1; layer >= 0; --layer)
        {
          const std::vector<uint32_t>& layer_children = children[size_t(layer)];
          const size_t count = pair_counts[size_t(layer)];
          std::vector<uint32_t> curr_value(count);

          IndexTable rows;
          std::vector<Row> row_list;
          for(size_t i = 0; i < count; ++i)
            {
              Row row;
              int care = 0;
              for(int x = 0; x < 3; ++x)
                {
                  uint32_t entry = layer_children[i * 3 + size_t(x)];
                  uint32_t value = (entry == CHILD_DC) ? CHILD_DC : ((entry < 2) ? entry : next_value[entry - 2]);
                  row.t[x] = value;
                  if(value != CHILD_DC)
                    {
                      ++care;
                    }
                }

              if(care == 0)
                {
                  curr_value[i] = CHILD_DC;
                  continue;
                }

              if(care < 3)
                {
                  // fill in the transitions that are free
                  const Row known = row;
                  uint32_t donor = CHILD_DC;
                  if(variant == 0)
                    {
                      // from the lowest character that is not free
                      for(int y = 2; y >= 0; --y)
                        {
                          if(known.t[y] != CHILD_DC)
                            {
                              donor = known.t[y];
                            }
                        }
                    }
                  else if(variant == 1)
                    {
                      // from the highest character that is not free
                      for(int y = 0; y < 3; ++y)
                        {
                          if(known.t[y] != CHILD_DC)
                            {
                              donor = known.t[y];
                            }
                        }
                    }
                  else
                    {
                      // the smallest value among the ones that are not free
                      for(int y = 0; y < 3; ++y)
                        {
                          if(known.t[y] != CHILD_DC)
                            {
                              donor = std::min(donor, known.t[y]);
                            }
                        }
                    }
                  for(int x = 0; x < 3; ++x)
                    {
                      if(row.t[x] == CHILD_DC)
                        {
                          row.t[x] = donor;
                        }
                    }
                }

              if((row.t[0] < 2) && (row.t[1] == row.t[0]) && (row.t[2] == row.t[0]))
                {
                  curr_value[i] = row.t[0];
                  continue;
                }

              // distinct rows become states. hash collisions between
              // different rows are resolved by comparing the rows.
              uint64_t key = hash_row(row) | 1;
              while(true)
                {
                  bool added = false;
                  uint32_t index = rows.find_or_add(key, uint32_t(row_list.size()), added);
                  if(added)
                    {
                      row_list.push_back(row);
                      curr_value[i] = index + 2;
                      break;
                    }
                  const Row& other = row_list[index];
                  if((other.t[0] == row.t[0]) && (other.t[1] == row.t[1]) && (other.t[2] == row.t[2]))
                    {
                      curr_value[i] = index + 2;
                      break;
                    }
                  key = mix64(key) | 1;
                }
            }

          total_states += row_list.size() + 2;
          next_value.swap(curr_value);
        }

      // layers below the last one used hold only the two constants
      total_states += size_t(ndim - layers_used) * 2;

      printf("variant %d: %zu states (%.3f of F)\n", variant, total_states, double(total_states) / double(f.states));
      best = std::min(best, total_states);
    }

  printf("RESULT F %zu C %zu best %zu ratio %.4f\n", f.states, c.states, best, double(best) / double(f.states));
  return 0;
}
