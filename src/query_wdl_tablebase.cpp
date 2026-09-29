#include <cctype>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "Game.h"
#include "WDLTablebase.h"
#include "test_utils.h"

namespace
{

DFAString parse_position(const dfa_shape_t& shape, const std::string& text)
{
  std::vector<int> characters;
  for(char raw : text)
    {
      unsigned char c = static_cast<unsigned char>(raw);
      if(std::isspace(c) || raw == '/' || raw == '|')
        {
          continue;
        }
      if(raw == '.')
        {
          characters.push_back(0);
        }
      else if(raw == 'x' || raw == 'X')
        {
          characters.push_back(1);
        }
      else if(raw == 'o' || raw == 'O')
        {
          characters.push_back(2);
        }
      else
        {
          throw std::runtime_error(std::string("invalid board character: ") + raw);
        }
    }

  if(characters.size() != shape.size())
    {
      throw std::runtime_error("board has " + std::to_string(characters.size()) +
                               " squares; expected " + std::to_string(shape.size()));
    }
  return DFAString(shape, characters);
}

} // namespace

int main(int argc, char **argv)
{
  try
    {
      if(argc < 4 || argc > 5)
        {
          std::cerr << "usage: " << argv[0]
                    << " GAME_NAME MANIFEST SIDE_TO_MOVE [BOARD]\n"
                    << "BOARD uses '.', 'x', and 'o'; '/', '|', and whitespace are ignored.\n";
          return 1;
        }

      std::string game_name(argv[1]);
      std::string manifest_path(argv[2]);
      int side_to_move = std::stoi(argv[3]);
      const std::unique_ptr<Game> game(get_game(game_name));
      WDLTablebase tablebase(*game, manifest_path);

      std::string board_text;
      if(argc == 5)
        {
          board_text = argv[4];
        }
      else
        {
          board_text.assign(std::istreambuf_iterator<char>(std::cin),
                            std::istreambuf_iterator<char>());
        }

      DFAString position = parse_position(game->get_shape(), board_text);
      WDLValue value = tablebase.query(position, side_to_move);
      std::cout << wdl_value_string(value) << std::endl;
      return 0;
    }
  catch(const std::exception& error)
    {
      std::cerr << "query_wdl_tablebase: " << error.what() << std::endl;
      return 1;
    }
}
