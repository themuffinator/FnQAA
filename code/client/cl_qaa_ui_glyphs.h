/*
===========================================================================
FnQAA: button glyphs for the input device in use, in QAA's front end.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.

PC deviation. Retail's button prompts ("A Select", "B Back") are the
buttonHelp and buttonHelp_right clips of ui/library.gfx: one frame per pad
button (labels a, b, x, y, rt, lt, rb, lb, back, start), each a coloured
disc or grey pill shape with a text field, beside a caption field named
"text". The movies pick the frame with gotoAndStop("<button>").

PatchLibrary rewrites that movie as it is read, in memory (the file is
never changed), so the prompt can show other glyphs in the same style:
keyboard key caps, mouse buttons, PlayStation and Nintendo face buttons
and shoulder labels. Each prompt clip keeps retail's frames and labels;
its glyph moves into a child clip ("fnqaaPad"), beside a second child
("fnqaaAlt") holding the new glyphs. A frame script shows one of the two
from _global.fnqaa_<button>, a descriptor string the client publishes for
the device in use:

  ""              retail's glyph (an Xbox pad)
  "key:<label>"   a key cap sized to its label (a keyboard key)
  "disc:<L>"      a neutral disc with a letter (Nintendo face buttons)
  "cross" "circle" "square" "triangle"
                  PlayStation face buttons, as retail's discs
  "lb:<l>" "rb:<l>" "lt:<l>" "rt:<l>"
                  retail's shoulder shapes with another label (L1, ZR)
  "mouse1" "mouse2" "mouse3"
                  a mouse with its left, right or middle button marked

Everything is generated from geometry here and from the movie's own
definitions; nothing from the retail data is stored. This file knows
nothing about the engine and is unit-tested on synthetic movies.
===========================================================================
*/
#ifndef CL_QAA_UI_GLYPHS_H
#define CL_QAA_UI_GLYPHS_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace qaa_glyphs {

/* The prompt clips' frame labels, in the order descriptors are published. */
enum Button { A, B, X, Y, RT, LT, RB, LB, BACK, START, BUTTON_COUNT };
const char *ButtonLabel( int button );	// "a" .. "start"

/* ui/library.gfx, which holds the prompt clips; any front-end movie. */
bool IsLibraryMovie( const char *qpath );
bool IsFrontEndMovie( const char *qpath );

/* Rewrites ui/library.gfx (an uncompressed GFX/FWS movie). False, with
 * *why set, when the movie is not as expected; the caller then serves it
 * unchanged. */
bool PatchLibrary( const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string *why = nullptr );

/* Rewrites a front-end movie: ui/library.gfx as PatchLibrary does, and in
 * the others the retail art some draw beside a prompt (hud.gfx's respawn
 * prompt draws its own "A" disc), so the script can hide it while another
 * glyph shows. False, with *why set, when there is nothing to rewrite. */
bool PatchMovie( const char *qpath, const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string *why = nullptr );

/* ---- descriptors --------------------------------------------------------- */

/* A pad's face labels, from SDL's button labels for south, east, west
 * and north: 'A' 'B' 'X' 'Y', 'C' (cross) 'O' (circle) 'S' (square) 'T'
 * (triangle), '?' unknown. */
struct PadStyle {
	std::string type;			// SDL's type string ("xboxone", "ps5", "switchpro", ...), "" none
	char faces[5] = "ABXY";		// south, east, west, north
};

/* The descriptors for a pad: "" throughout for an Xbox layout (retail's
 * glyphs). */
void PadDescriptors( const PadStyle &pad, std::string out[BUTTON_COUNT] );

/* The label a key cap shows for an engine key name (Key_KeynumToString's:
 * "ENTER", "KP_LEFTARROW", "MOUSE4", "a"). */
std::string KeyCapLabel( const char *keyName );

/* A descriptor for an engine key name: mouse buttons 1 to 3 as mouse
 * glyphs, everything else as a key cap. */
std::string KeyDescriptor( const char *keyName );

}

#endif
