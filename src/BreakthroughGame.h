// BreakthroughGame.h

#ifndef BREAKTHROUGH_GAME_H
#define BREAKTHROUGH_GAME_H

#include <string>
#include <vector>

#include "NormalPlayGame.h"

class BreakthroughBase
  : public NormalPlayGame
{
protected:

  int width;
  int height;

  BreakthroughBase(std::string, int, int);

  virtual shared_dfa_ptr build_positions_reversed(shared_dfa_ptr) const;
  virtual int calculate_layer(int row, int column) const = 0;

public:

  virtual MoveGraph build_move_graph(int) const;
  virtual DFAString get_position_initial() const;
  virtual std::string position_to_string(const DFAString&) const;

  // validation

  virtual std::vector<DFAString> validate_moves(int, DFAString) const;
};

class BreakthroughColumnWiseGame
  : public BreakthroughBase
{
protected:

  virtual int calculate_layer(int row, int column) const;

public:

    BreakthroughColumnWiseGame(int, int);
};

class BreakthroughRowWiseGame
  : public BreakthroughBase
{
protected:

  virtual int calculate_layer(int row, int column) const;

public:

  BreakthroughRowWiseGame(int, int);
};

// Same game with the cells visited in a chosen order, to see what the
// order does to the sizes of the DFAs.
//
// The order is a letter followed by one digit per row or column:
//
// r : the rows in the order given, each from left to right.
//     r012345 is the row wise game.
// s : the same, but every second row visited runs from right to left.
// c : the columns in the order given, each from top to bottom.
//     c0123 is the column wise game.
// z : the same, but every second column visited runs from bottom to top.
// i : the rows in the order given, two at a time, alternating between
//     the two rows of a pair on the way across.
//
// After the digits, "k" and one digit per cell of a line gives the order
// of the cells within every line. r012345k1203 visits the columns of
// each row in the order 1, 2, 0, 3.
class BreakthroughOrderedGame
  : public BreakthroughBase
{
  std::vector<int> layers; // row * width + column -> layer
  bool symmetric; // rotating the board by half a turn reverses the layers

protected:

  virtual shared_dfa_ptr build_positions_reversed(shared_dfa_ptr) const;
  virtual int calculate_layer(int row, int column) const;

public:

  BreakthroughOrderedGame(std::string, int, int);
};

typedef BreakthroughRowWiseGame BreakthroughGame;

#endif
