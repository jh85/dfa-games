// Profile.cpp

#include "Profile.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <utility>
#include <vector>

static std::vector<Profile *> profile_stack;
static std::vector<std::string> profile_label_stack;

static std::vector<std::string> profile_total_order;
static std::map<std::string, std::chrono::milliseconds> profile_totals;

// totals by kind of work, whatever it was done for: the first word of
// the profile's name plus the step's label without its numbers. the
// time of nested profiles counts toward each enclosing step too.
static std::map<std::string, std::chrono::nanoseconds> profile_flat_totals;
static std::map<std::string, size_t> profile_flat_counts;

static std::string profile_flat_key(const std::string& name, const std::string& label)
{
  std::string key = name.substr(0, name.find(' '));
  if(label != "")
    {
      key += " / ";
      for(char c : label)
        {
          if((c < '0') || ('9' < c))
            {
              key += c;
            }
        }
    }
  return key;
}

static long profile_rss_anon_kb()
{
  std::ifstream status("/proc/self/status");
  std::string line;
  while(std::getline(status, line))
    {
      if(line.rfind("RssAnon:", 0) == 0)
        {
          return std::atol(line.c_str() + 8);
        }
    }
  return -1;
}

Profile::Profile(std::string name_in)
  : name(name_in),
    last_label(""),
    last_time(std::chrono::steady_clock::now()),
    prefix("")
{
  profile_stack.push_back(this);

  assert(profile_label_stack.size() % 2 == 0);

  push_label_suffix(name);
  push_label_suffix(last_label);
}

Profile::Profile(const std::ostringstream& oss)
  : Profile(oss.str())
{
  profile_stack.push_back(this);
}

Profile::~Profile()
{
  tic("done");

  assert(profile_stack.back() == this);
  profile_stack.pop_back();

  profile_label_stack.pop_back();
  profile_label_stack.pop_back();
}

void Profile::push_label_suffix(std::string suffix_in)
{
  if(suffix_in == "")
    {
      // reuse previous label when suffix is empty
      assert(profile_label_stack.size() > 0);
      profile_label_stack.push_back(profile_label_stack.back());
      return;
    }

  std::string total_label = ((profile_label_stack.size() == 0) ?
			     suffix_in :
			     profile_label_stack.back() + " / " + suffix_in);

  auto search = profile_totals.find(total_label);
  if(search == profile_totals.end())
    {
      profile_total_order.push_back(total_label);
      profile_totals[total_label] = std::chrono::milliseconds(0);
    }

  profile_label_stack.push_back(total_label);
}

void Profile::set_prefix(std::string prefix_in)
{
  tic("set_prefix");
  prefix = prefix_in;
}

void Profile::tic(std::string label_in)
{
  auto finish_time = std::chrono::steady_clock::now();
  auto diff = finish_time - last_time;
  auto second = std::chrono::seconds(1);
  if(diff > second)
    {
      auto diff_seconds = std::chrono::duration_cast<std::chrono::seconds>(diff);
      std::cout << name << " ";
      if(prefix != "")
	{
	  std::cout << prefix << " ";
	}
      std::cout << last_label << " took " << diff_seconds.count() << "s";
      long rss_anon_kb = profile_rss_anon_kb();
      if(rss_anon_kb >= 0)
        {
          std::cout << " RssAnon=" << (double(rss_anon_kb) / 1048576.0) << "GiB";
        }
      std::cout << std::endl;
    }

  {
    std::string flat_key = profile_flat_key(name, last_label);
    profile_flat_totals[flat_key] += std::chrono::duration_cast<std::chrono::nanoseconds>(diff);
    profile_flat_counts[flat_key] += 1;
  }

  assert(profile_label_stack.size() > 0);
  std::string total_label = profile_label_stack.back();
  auto diff_ms = std::chrono::duration_cast<std::chrono::milliseconds>(diff);

  profile_totals[total_label] = profile_totals[total_label] + diff_ms;

  // update label

  last_label = label_in;
  last_time = std::chrono::steady_clock::now();

  profile_label_stack.pop_back();
  push_label_suffix(last_label);
}

// static object to output profile totals on shutdown

class ProfileReport
{
public:
  ~ProfileReport();
};

ProfileReport::~ProfileReport()
{
  for(std::string label : profile_total_order)
    {
      auto total_ms = profile_totals[label];
      auto total_s = std::chrono::duration_cast<std::chrono::seconds>(total_ms);

      if(total_s.count() > 0)
	{
	  std::cout << "Profile : " << label << " = " << total_s.count() << std::endl;
	}
    }

  // the kinds of work that took the most time

  std::vector<std::pair<std::chrono::nanoseconds, std::string>> flat_sorted;
  for(const auto& [key, total] : profile_flat_totals)
    {
      flat_sorted.emplace_back(total, key);
    }
  std::sort(flat_sorted.begin(), flat_sorted.end(), std::greater<>());
  if(flat_sorted.size() > 60)
    {
      flat_sorted.resize(60);
    }
  for(const auto& [total, key] : flat_sorted)
    {
      double total_seconds = std::chrono::duration<double>(total).count();
      if(total_seconds >= 0.01)
        {
          std::cout << "ProfileFlat : " << total_seconds << " s in " << profile_flat_counts[key] << " steps of " << key << std::endl;
        }
    }
}

static ProfileReport profile_report;
