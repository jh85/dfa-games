#!/usr/bin/env python3
"""WDL query tool for compressed-dfa-wdl-v1 and -v2 Breakthrough tablebases.

usage: python3 tools/query.py path/to/manifest.txt SIDE_TO_MOVE [BOARD]
       BOARD: rows top-to-bottom, 'x' = side-0 piece, 'o' = side-1 piece,
       '.' = empty; '/', '|' and whitespace are ignored.
       SIDE_TO_MOVE: 0 (x to move) or 1 (o to move).
       If BOARD is omitted, it is read from stdin.

Prints WIN, LOSS, or UNREACHABLE (position not reachable from the standard
initial position). No third-party dependencies (Python 3.8+).

A v1 tablebase has one winning DFA per side. A v2 tablebase has several:
the winning positions are partitioned by the top row of the board (which
of its squares hold an 'x'), one DFA per part, and the manifest lists the
top rows of each part. The position is looked up in the part that its top
row belongs to.
"""
import mmap
import os
import struct
import sys

ALPHABET = 3  # '.', 'x', 'o' -> 0, 1, 2


def parse_manifest(path):
    fields = {}
    with open(path) as handle:
        for line in handle:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            key, _, value = line.partition('=')
            fields[key] = value
    return fields


class DFA(object):
    """One compressed DFA: directory dfas_by_hash/<hash>/ with initial_state
    (uint32 LE) and layer=0..N-1 files (uint32 LE transitions, 3 per state)."""

    def __init__(self, root, hash_value):
        directory = os.path.join(root, 'dfas_by_hash', hash_value)
        with open(os.path.join(directory, 'initial_state'), 'rb') as handle:
            self.initial = struct.unpack('<I', handle.read(4))[0]
        self.layers = []
        index = 0
        while True:
            path = os.path.join(directory, 'layer=%d' % index)
            if not os.path.exists(path):
                break
            handle = open(path, 'rb')
            self.layers.append(mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ))
            index += 1
        if index == 0:
            raise RuntimeError('no layer files in ' + directory)

    def contains(self, characters):
        state = self.initial
        for layer, character in zip(self.layers, characters):
            state = struct.unpack_from('<I', layer, (state * ALPHABET + character) * 4)[0]
        return state == 1


def winning_hashes(manifest, side, characters, width):
    """the winning DFAs to look the position up in: the one of a v1
    manifest, or the part of a v2 manifest that has the board's top row"""
    if manifest['format'] == 'compressed-dfa-wdl-v1':
        return [manifest['side%d_winning_hash' % side]]
    if manifest['format'] != 'compressed-dfa-wdl-v2':
        raise RuntimeError('unsupported tablebase format: ' + manifest['format'])
    top_row = ''.join('x' if character == 1 else '-' for character in characters[:width])
    for part in range(int(manifest['side%d_winning_parts' % side])):
        prefix = 'side%d_winning_part%d_' % (side, part)
        if top_row in manifest[prefix + 'top_rows'].split(','):
            return [manifest[prefix + 'hash']]
    raise RuntimeError('no part of the tablebase has the top row ' + top_row)


def board_width(manifest):
    # game=breakthrough_WxH
    return int(manifest['game'].split('_')[1].split('x')[0])


def parse_board(text, expected):
    characters = []
    for char in text:
        if char in '/| \t\n\r':
            continue
        if char == '.':
            characters.append(0)
        elif char in 'xX':
            characters.append(1)
        elif char in 'oO':
            characters.append(2)
        else:
            raise RuntimeError('invalid board character: ' + char)
    if len(characters) != expected:
        raise RuntimeError('board has %d squares; expected %d'
                           % (len(characters), expected))
    return characters


def main():
    if len(sys.argv) < 3 or len(sys.argv) > 4:
        sys.stderr.write('usage: query.py MANIFEST SIDE_TO_MOVE [BOARD]\n')
        return 1

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    manifest_path = sys.argv[1]
    if not os.path.isabs(manifest_path):
        manifest_path = os.path.join(root, manifest_path)
    manifest = parse_manifest(manifest_path)

    side = int(sys.argv[2])
    if side not in (0, 1):
        sys.stderr.write('side to move must be 0 or 1\n')
        return 1

    reachable = DFA(root, manifest['side%d_reachable_hash' % side])
    board_text = sys.argv[3] if len(sys.argv) > 3 else sys.stdin.read()
    characters = parse_board(board_text, len(reachable.layers))

    if not reachable.contains(characters):
        print('UNREACHABLE')
        return 0
    for hash_value in winning_hashes(manifest, side, characters, board_width(manifest)):
        if DFA(root, hash_value).contains(characters):
            print('WIN')
            return 0
    print('LOSS')
    return 0


sys.exit(main())
