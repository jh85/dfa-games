#include "WDLTablebase.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "Game.h"

namespace
{

constexpr const char *format_name = "compressed-dfa-wdl-v1";
constexpr const char *format_name_v2 = "compressed-dfa-wdl-v2";

int parse_int(const std::map<std::string, std::string>& fields,
              const std::string& key)
{
  auto iter = fields.find(key);
  if(iter == fields.end())
    {
      throw std::runtime_error("missing tablebase manifest field: " + key);
    }

  size_t parsed = 0;
  int output = std::stoi(iter->second, &parsed);
  if(parsed != iter->second.size())
    {
      throw std::runtime_error("invalid integer in tablebase manifest: " + key);
    }
  return output;
}

std::string get_field(const std::map<std::string, std::string>& fields,
                      const std::string& key)
{
  auto iter = fields.find(key);
  if(iter == fields.end() || iter->second.empty())
    {
      throw std::runtime_error("missing tablebase manifest field: " + key);
    }
  return iter->second;
}

} // namespace

WDLTablebaseManifest WDLTablebaseManifest::load(const std::string& path)
{
  std::ifstream input(path);
  if(!input)
    {
      throw std::runtime_error("could not open tablebase manifest: " + path);
    }

  std::map<std::string, std::string> fields;
  std::string line;
  int line_number = 0;
  while(std::getline(input, line))
    {
      ++line_number;
      if(line.empty() || line.starts_with("#"))
        {
          continue;
        }

      size_t separator = line.find('=');
      if(separator == std::string::npos || separator == 0)
        {
          throw std::runtime_error("invalid tablebase manifest line " +
                                   std::to_string(line_number));
        }
      fields[line.substr(0, separator)] = line.substr(separator + 1);
    }

  WDLTablebaseManifest output;
  output.format = get_field(fields, "format");
  output.game = get_field(fields, "game");
  output.first_empty_ply = parse_int(fields, "first_empty_ply");
  output.backward_ply_max = parse_int(fields, "backward_ply_max");
  output.domain = get_field(fields, "domain");
  output.reachable_hash[0] = get_field(fields, "side0_reachable_hash");
  output.reachable_hash[1] = get_field(fields, "side1_reachable_hash");

  if(output.format == format_name)
    {
      for(int side = 0; side < 2; ++side)
        {
          output.winning_hash[side] = get_field(fields, "side" + std::to_string(side) + "_winning_hash");
          output.winning_hashes[side].push_back(output.winning_hash[side]);
        }
    }
  else if(output.format == format_name_v2)
    {
      for(int side = 0; side < 2; ++side)
        {
          std::string side_prefix = "side" + std::to_string(side) + "_winning_";
          int parts = parse_int(fields, side_prefix + "parts");
          if(parts <= 0)
            {
              throw std::runtime_error("invalid number of winning parts in tablebase manifest");
            }
          for(int part = 0; part < parts; ++part)
            {
              std::string part_prefix = side_prefix + "part" + std::to_string(part) + "_";
              output.winning_hashes[side].push_back(get_field(fields, part_prefix + "hash"));
              output.winning_part_names[side].push_back(get_field(fields, part_prefix + "name"));
              output.winning_part_top_rows[side].push_back(get_field(fields, part_prefix + "top_rows"));
            }
        }
    }
  else
    {
      throw std::runtime_error("unsupported tablebase format: " + output.format);
    }
  if(output.domain != "reachable-from-standard-initial-position")
    {
      throw std::runtime_error("unsupported tablebase domain: " + output.domain);
    }
  if(output.first_empty_ply <= 0 || output.backward_ply_max < 0)
    {
      throw std::runtime_error("invalid tablebase ply metadata");
    }

  return output;
}

void WDLTablebaseManifest::save(const std::string& path) const
{
  std::string temporary_path = path + ".tmp";
  {
    std::ofstream output(temporary_path, std::ios::trunc);
    if(!output)
      {
        throw std::runtime_error("could not create tablebase manifest: " +
                                 temporary_path);
      }

    output << "format=" << format << "\n";
    output << "game=" << game << "\n";
    output << "first_empty_ply=" << first_empty_ply << "\n";
    output << "backward_ply_max=" << backward_ply_max << "\n";
    output << "domain=" << domain << "\n";
    if(format == format_name)
      {
        output << "side0_reachable_hash=" << reachable_hash[0] << "\n";
        output << "side0_winning_hash=" << winning_hash[0] << "\n";
        output << "side1_reachable_hash=" << reachable_hash[1] << "\n";
        output << "side1_winning_hash=" << winning_hash[1] << "\n";
      }
    else if(format == format_name_v2)
      {
        output << "winning_split=top-row-side0-pieces\n";
        for(int side = 0; side < 2; ++side)
          {
            std::string side_prefix = "side" + std::to_string(side) + "_";
            if(winning_hashes[side].empty() ||
               (winning_part_names[side].size() != winning_hashes[side].size()) ||
               (winning_part_top_rows[side].size() != winning_hashes[side].size()))
              {
                throw std::runtime_error("tablebase manifest has incomplete winning parts");
              }
            output << side_prefix << "reachable_hash=" << reachable_hash[side] << "\n";
            output << side_prefix << "winning_parts=" << winning_hashes[side].size() << "\n";
            for(size_t part = 0; part < winning_hashes[side].size(); ++part)
              {
                std::string part_prefix = side_prefix + "winning_part" + std::to_string(part) + "_";
                output << part_prefix << "name=" << winning_part_names[side][part] << "\n";
                output << part_prefix << "top_rows=" << winning_part_top_rows[side][part] << "\n";
                output << part_prefix << "hash=" << winning_hashes[side][part] << "\n";
              }
          }
      }
    else
      {
        throw std::runtime_error("unsupported tablebase format: " + format);
      }
    output.flush();
    if(!output)
      {
        throw std::runtime_error("could not write tablebase manifest: " +
                                 temporary_path);
      }
  }

  if(std::rename(temporary_path.c_str(), path.c_str()) != 0)
    {
      throw std::runtime_error("could not atomically install tablebase manifest: " +
                               path);
    }
}

WDLTablebase::WDLTablebase(const Game& game, const std::string& manifest_path)
  : manifest(WDLTablebaseManifest::load(manifest_path))
{
  if(manifest.game != game.get_name())
    {
      throw std::runtime_error("tablebase is for " + manifest.game +
                               ", not " + game.get_name());
    }

  for(int side = 0; side < 2; ++side)
    {
      reachable[side] = game.load_by_hash(manifest.reachable_hash[side]);
      if(!reachable[side])
        {
          throw std::runtime_error("tablebase DFA hash is missing from scratch/dfas_by_hash");
        }
      for(const std::string& hash : manifest.winning_hashes[side])
        {
          shared_dfa_ptr part = game.load_by_hash(hash);
          if(!part)
            {
              throw std::runtime_error("tablebase DFA hash is missing from scratch/dfas_by_hash");
            }
          winning[side].push_back(part);
        }
    }
}

const WDLTablebaseManifest& WDLTablebase::get_manifest() const
{
  return manifest;
}

WDLValue WDLTablebase::query(const DFAString& position, int side_to_move) const
{
  if(side_to_move < 0 || side_to_move >= 2)
    {
      throw std::out_of_range("side to move must be 0 or 1");
    }
  if(!reachable[side_to_move]->contains(position))
    {
      return WDLValue::unreachable;
    }
  // the parts of a v2 tablebase are disjoint: winning means that one
  // of them has the position
  for(const shared_dfa_ptr& part : winning[side_to_move])
    {
      if(part->contains(position))
        {
          return WDLValue::win;
        }
    }
  return WDLValue::loss;
}

std::string wdl_tablebase_prefix(int first_empty_ply, int backward_ply_max)
{
  char output[128];
  std::snprintf(output, sizeof output,
                "wdl-tablebase-v1,first_empty_ply=%03d,backward_ply_max=%03d",
                first_empty_ply, backward_ply_max);
  return output;
}

std::string wdl_tablebase_manifest_path(const std::string& game,
                                        int first_empty_ply,
                                        int backward_ply_max)
{
  return "scratch/" + game + "/" +
         wdl_tablebase_prefix(first_empty_ply, backward_ply_max) + ".manifest";
}

std::string wdl_tablebase_v2_prefix(int first_empty_ply, int backward_ply_max)
{
  char output[128];
  std::snprintf(output, sizeof output,
                "wdl-tablebase-v2,first_empty_ply=%03d,backward_ply_max=%03d",
                first_empty_ply, backward_ply_max);
  return output;
}

std::string wdl_tablebase_v2_manifest_path(const std::string& game,
                                           int first_empty_ply,
                                           int backward_ply_max)
{
  return "scratch/" + game + "/" +
         wdl_tablebase_v2_prefix(first_empty_ply, backward_ply_max) + ".manifest";
}

std::string wdl_value_string(WDLValue value)
{
  switch(value)
    {
    case WDLValue::unreachable:
      return "UNREACHABLE";
    case WDLValue::loss:
      return "LOSS";
    case WDLValue::win:
      return "WIN";
    }
  throw std::logic_error("invalid WDL value");
}
