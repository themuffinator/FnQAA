/*
 * The front end's button-prompt glyphs (code/client/cl_qaa_ui_glyphs.cpp)
 * on a synthetic movie shaped like ui/library.gfx's prompt clip: the
 * rewrite keeps the clip's id, frames and caption, moves its glyph into a
 * child clip, adds the glyph clip and a script to every frame, and writes
 * shapes and ActionScript that parse; the HUD's art beside a prompt is
 * wrapped and covered by a second prompt; and the descriptors for pads and
 * keys.
 */
#include "cl_qaa_ui_glyphs.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace qaa_glyphs;

namespace {

int failures;

void Check( bool ok, const char *what ) {
	if ( !ok ) {
		std::printf( "FAIL: %s\n", what );
		failures++;
	}
}

/* ---- a minimal SWF writer and reader ------------------------------------ */

typedef std::vector<uint8_t> Bytes;

struct Bits {
	Bytes &out;
	uint8_t acc = 0;
	int used = 0;
	explicit Bits( Bytes &o ) : out( o ) {}
	~Bits() { Flush(); }
	void U( uint32_t v, int n ) {
		for ( int i = n - 1; i >= 0; i-- ) {
			acc = static_cast<uint8_t>( acc << 1 | ( ( v >> i ) & 1 ) );
			if ( ++used == 8 ) {
				out.push_back( acc );
				acc = 0;
				used = 0;
			}
		}
	}
	void S( int32_t v, int n ) { U( static_cast<uint32_t>( v ) & ( ( 1u << n ) - 1 ), n ); }
	void Flush() {
		if ( used ) {
			out.push_back( static_cast<uint8_t>( acc << ( 8 - used ) ) );
			acc = 0;
			used = 0;
		}
	}
};

void P16( Bytes &b, uint32_t v ) {
	b.push_back( static_cast<uint8_t>( v ) );
	b.push_back( static_cast<uint8_t>( v >> 8 ) );
}

void PStr( Bytes &b, const char *s ) {
	b.insert( b.end(), s, s + std::strlen( s ) + 1 );
}

void Rect( Bytes &b, int x0, int x1, int y0, int y1 ) {
	Bits w( b );
	w.U( 16, 5 );
	w.S( x0, 16 );
	w.S( x1, 16 );
	w.S( y0, 16 );
	w.S( y1, 16 );
}

/* translate (and scale, if not 1) */
void Mat( Bytes &b, double sx, double sy, int tx, int ty ) {
	Bits w( b );
	if ( sx != 1 || sy != 1 ) {
		w.U( 1, 1 );
		w.U( 20, 5 );
		w.S( static_cast<int32_t>( sx * 65536 ), 20 );
		w.S( static_cast<int32_t>( sy * 65536 ), 20 );
	} else {
		w.U( 0, 1 );
	}
	w.U( 0, 1 );
	w.U( 16, 5 );
	w.S( tx, 16 );
	w.S( ty, 16 );
}

void Tag( Bytes &out, int code, const Bytes &body ) {
	P16( out, static_cast<uint32_t>( code ) << 6 | 0x3F );
	P16( out, static_cast<uint32_t>( body.size() ) & 0xFFFF );
	P16( out, static_cast<uint32_t>( body.size() ) >> 16 );
	out.insert( out.end(), body.begin(), body.end() );
}

Bytes Shape( int id, int x0, int x1, int y0, int y1 ) {
	Bytes b;
	P16( b, id );
	Rect( b, x0, x1, y0, y1 );
	b.push_back( 1 );
	b.push_back( 0 );
	b.push_back( 200 );
	b.push_back( 200 );
	b.push_back( 200 );
	b.push_back( 0 );
	Bits w( b );
	w.U( 1, 4 );
	w.U( 0, 4 );
	w.U( 0, 6 );	// an empty outline is enough here
	return b;
}

Bytes Text( int id, int height, uint8_t grey, const char *text ) {
	Bytes b;
	P16( b, id );
	Rect( b, -40, 400, -40, 535 );
	b.push_back( 0x8D );
	b.push_back( 0x20 );
	P16( b, 15 );
	P16( b, height );
	b.push_back( grey );
	b.push_back( grey );
	b.push_back( grey );
	b.push_back( 255 );
	b.push_back( 0 );
	P16( b, 0 );
	P16( b, 0 );
	P16( b, 0 );
	P16( b, 40 );
	PStr( b, "" );
	PStr( b, text );
	return b;
}

Bytes Place( int flags, int depth, int character, bool matrix, double sx, double sy, int tx, int ty, const char *name ) {
	Bytes b;
	b.push_back( static_cast<uint8_t>( flags | ( matrix ? 4 : 0 ) | ( name ? 0x20 : 0 ) ) );
	P16( b, depth );
	if ( flags & 2 ) {
		P16( b, character );
	}
	if ( matrix ) {
		Mat( b, sx, sy, tx, ty );
	}
	if ( name ) {
		PStr( b, name );
	}
	return b;
}

Bytes Label( const char *s ) {
	Bytes b;
	PStr( b, s );
	return b;
}

/* A movie with one prompt clip (id 6) exported as buttonHelp: frame "a"
 * (disc 1 and letter 3) and frame "lb" (pill 2 and label 4). */
Bytes Movie() {
	Bytes tags;
	Tag( tags, 2, Shape( 1, -460, 0, 40, 500 ) );
	Tag( tags, 2, Shape( 2, -636, -60, 171, 418 ) );
	Tag( tags, 37, Text( 3, 400, 204, "A" ) );
	Tag( tags, 37, Text( 4, 200, 0, "LB" ) );
	Tag( tags, 37, Text( 5, 400, 255, "Caption" ) );
	Bytes sprite;
	P16( sprite, 6 );
	P16( sprite, 2 );
	Tag( sprite, 12, { 0x07, 0x00 } );
	Tag( sprite, 43, Label( "a" ) );
	Tag( sprite, 26, Place( 2, 1, 5, true, 1, 1, 40, 24, "text" ) );
	Tag( sprite, 26, Place( 2, 2, 1, true, 1, 1, 0, 0, nullptr ) );
	Tag( sprite, 26, Place( 2, 3, 3, true, 0.75, 0.73, -346, 85, nullptr ) );
	Tag( sprite, 1, {} );
	Bytes remove;
	P16( remove, 3 );
	Tag( sprite, 28, remove );
	Tag( sprite, 43, Label( "lb" ) );
	Tag( sprite, 26, Place( 3, 2, 2, false, 1, 1, 0, 0, nullptr ) );
	Tag( sprite, 26, Place( 2, 3, 4, true, 1, 1, -507, 160, nullptr ) );
	Tag( sprite, 1, {} );
	Tag( sprite, 0, {} );
	Tag( tags, 39, sprite );
	Bytes exports;
	P16( exports, 1 );
	P16( exports, 6 );
	PStr( exports, "buttonHelp" );
	Tag( tags, 56, exports );
	Tag( tags, 1, {} );
	Tag( tags, 0, {} );

	Bytes movie = { 'F', 'W', 'S', 8, 0, 0, 0, 0 };
	Rect( movie, 0, 25600, 0, 14400 );
	P16( movie, 30 << 8 );
	P16( movie, 1 );
	movie.insert( movie.end(), tags.begin(), tags.end() );
	const uint32_t n = static_cast<uint32_t>( movie.size() );
	for ( int k = 0; k < 4; k++ ) {
		movie[4 + k] = static_cast<uint8_t>( n >> ( 8 * k ) );
	}
	return movie;
}

struct ReadTag {
	int code;
	Bytes body;
};

bool Tags( const uint8_t *p, size_t n, std::vector<ReadTag> &out ) {
	size_t at = 0;
	while ( at + 2 <= n ) {
		const int head = p[at] | p[at + 1] << 8;
		at += 2;
		size_t len = head & 0x3F;
		if ( len == 0x3F ) {
			if ( at + 4 > n ) {
				return false;
			}
			len = p[at] | p[at + 1] << 8 | p[at + 2] << 16 | static_cast<size_t>( p[at + 3] ) << 24;
			at += 4;
		}
		if ( len > n - at ) {
			return false;
		}
		out.push_back( { head >> 6, Bytes( p + at, p + at + len ) } );
		at += len;
		if ( out.back().code == 0 ) {
			return true;
		}
	}
	return false;
}

int U16( const Bytes &b, size_t at ) {
	return b[at] | b[at + 1] << 8;
}

struct BitIn {
	const Bytes &b;
	size_t bit;
	bool over = false;
	BitIn( const Bytes &bytes, size_t byte ) : b( bytes ), bit( byte * 8 ) {}
	uint32_t U( int n ) {
		uint32_t v = 0;
		for ( int i = 0; i < n; i++, bit++ ) {
			if ( ( bit >> 3 ) >= b.size() ) {
				over = true;
				return v;
			}
			v = v << 1 | ( ( b[bit >> 3] >> ( 7 - ( bit & 7 ) ) ) & 1 );
		}
		return v;
	}
	int32_t S( int n ) {
		const uint32_t v = U( n );
		return n && ( v >> ( n - 1 ) ) ? static_cast<int32_t>( v | ~( ( 1u << n ) - 1 ) ) : static_cast<int32_t>( v );
	}
	size_t Align() {
		bit = ( bit + 7 ) & ~static_cast<size_t>( 7 );
		return bit >> 3;
	}
};

/* A DefineShape written by the rewrite: solid fills, no lines, every
 * contour closed, ending in the end record exactly at the tag's end. */
bool ShapeParses( const Bytes &b ) {
	BitIn r( b, 2 );
	const int n = static_cast<int>( r.U( 5 ) );
	r.U( 4 * n );
	size_t at = r.Align();
	const int fills = b[at++];
	for ( int i = 0; i < fills; i++ ) {
		if ( b[at] != 0 ) {
			return false;
		}
		at += 4;
	}
	if ( b[at++] != 0 ) {
		return false;
	}
	BitIn s( b, at );
	const int fillBits = static_cast<int>( s.U( 4 ) ), lineBits = static_cast<int>( s.U( 4 ) );
	if ( lineBits != 0 ) {
		return false;
	}
	int32_t x = 0, y = 0, sx = 0, sy = 0;
	bool open = false;
	for ( ;; ) {
		if ( s.over ) {
			return false;
		}
		if ( !s.U( 1 ) ) {
			const uint32_t flags = s.U( 5 );
			if ( !flags ) {
				break;
			}
			if ( open && ( x != sx || y != sy ) ) {
				return false;
			}
			if ( flags & 1 ) {
				const int m = static_cast<int>( s.U( 5 ) );
				x = sx = s.S( m );
				y = sy = s.S( m );
			}
			if ( flags & 2 ) {
				s.U( fillBits );
			}
			if ( flags & 4 ) {
				if ( static_cast<int>( s.U( fillBits ) ) > fills ) {
					return false;
				}
			}
			if ( flags & 0x18 ) {
				return false;
			}
			open = true;
			continue;
		}
		const bool straight = s.U( 1 ) != 0;
		const int m = static_cast<int>( s.U( 4 ) ) + 2;
		if ( straight ) {
			if ( s.U( 1 ) ) {
				x += s.S( m );
				y += s.S( m );
			} else if ( s.U( 1 ) ) {
				y += s.S( m );
			} else {
				x += s.S( m );
			}
		} else {
			x += s.S( m );
			y += s.S( m );
			x += s.S( m );
			y += s.S( m );
		}
	}
	return !open || ( x == sx && y == sy ) ? s.Align() == b.size() : false;
}

/* AVM1 actions in a DoAction: each record within the tag, branches onto
 * record boundaries, the code ending in action 0. */
bool ActionsParse( const Bytes &b, std::set<std::string> *strings ) {
	std::set<size_t> starts;
	std::vector<size_t> targets;
	size_t at = 0;
	while ( at < b.size() ) {
		starts.insert( at );
		const uint8_t op = b[at++];
		if ( !op ) {
			break;
		}
		if ( op & 0x80 ) {
			if ( at + 2 > b.size() ) {
				return false;
			}
			const size_t len = static_cast<size_t>( U16( b, at ) );
			at += 2;
			if ( at + len > b.size() ) {
				return false;
			}
			if ( op == 0x99 || op == 0x9D ) {
				targets.push_back( at + len + static_cast<int16_t>( U16( b, at ) ) );
			}
			if ( op == 0x96 && strings ) {
				for ( size_t p = at; p < at + len; ) {
					const uint8_t type = b[p++];
					if ( type == 0 ) {
						const char *s = reinterpret_cast<const char *>( &b[p] );
						strings->insert( s );
						p += std::strlen( s ) + 1;
					} else {
						static const int sizes[] = { 0, 4, 0, 0, 1, 1, 8, 4, 1, 2 };
						p += type < 10 ? sizes[type] : 1;
					}
				}
			}
			at += len;
		}
	}
	if ( at != b.size() || b.back() != 0 ) {
		return false;
	}
	for ( size_t t : targets ) {
		if ( !starts.count( t ) ) {
			return false;
		}
	}
	return true;
}

std::string Cstr( const Bytes &b, size_t at ) {
	return std::string( reinterpret_cast<const char *>( &b[at] ) );
}

/* A PlaceObject2's depth, character and name. */
void Placed( const Bytes &b, int *depth, int *character, std::string *name ) {
	const int flags = b[0];
	*depth = U16( b, 1 );
	size_t at = 3;
	*character = 0;
	if ( flags & 2 ) {
		*character = U16( b, at );
		at += 2;
	}
	if ( flags & 4 ) {
		BitIn r( b, at );
		if ( r.U( 1 ) ) {
			const int n = static_cast<int>( r.U( 5 ) );
			r.U( 2 * n );
		}
		if ( r.U( 1 ) ) {
			const int n = static_cast<int>( r.U( 5 ) );
			r.U( 2 * n );
		}
		const int n = static_cast<int>( r.U( 5 ) );
		r.U( 2 * n );
		at = r.Align();
	}
	if ( flags & 0x10 ) {
		at += 2;
	}
	name->clear();
	if ( flags & 0x20 ) {
		*name = Cstr( b, at );
	}
}

void TestRewrite() {
	const Bytes movie = Movie();
	Bytes out;
	std::string why;
	Check( PatchLibrary( movie.data(), movie.size(), out, &why ), "the synthetic library is rewritten" );
	if ( out.empty() ) {
		std::printf( "  (%s)\n", why.c_str() );
		return;
	}
	Check( ( out[4] | out[5] << 8 | out[6] << 16 | static_cast<uint32_t>( out[7] ) << 24 ) == out.size(),
		"the header holds the new length" );
	const size_t start = 8 + 9 + 4;	// a 16-bit RECT is 9 bytes
	std::vector<ReadTag> tags;
	Check( Tags( out.data() + start, out.size() - start, tags ), "the rewritten movie's tags parse" );

	std::map<int, const ReadTag *> defs;
	int shapes = 0, badShapes = 0;
	for ( const ReadTag &t : tags ) {
		if ( t.code == 2 || t.code == 37 || t.code == 39 ) {
			defs[U16( t.body, 0 )] = &t;
		}
		if ( t.code == 2 && U16( t.body, 0 ) > 6 ) {
			shapes++;
			badShapes += !ShapeParses( t.body );
		}
	}
	Check( shapes >= 12, "the glyphs are written as shapes" );
	Check( badShapes == 0, "every new shape parses and closes its contours" );
	Check( defs.count( 6 ) && defs[6]->code == 39, "the prompt clip keeps its id" );
	if ( !defs.count( 6 ) ) {
		return;
	}
	// where the prompt clip and its children are defined
	size_t promptAt = 0, padAt = 0, altAt = 0;
	for ( size_t i = 0; i < tags.size(); i++ ) {
		if ( &tags[i] == defs[6] ) {
			promptAt = i;
		}
	}

	const Bytes &sprite = defs[6]->body;
	Check( U16( sprite, 2 ) == 2, "the prompt clip keeps its frame count" );
	std::vector<ReadTag> inner;
	Check( Tags( sprite.data() + 4, sprite.size() - 4, inner ), "the prompt clip's tags parse" );
	int frame = 1, scripts = 0, padId = 0, altId = 0, strayGlyphs = 0, frames = 0;
	std::vector<std::string> labels;
	bool caption = false, scriptsParse = true;
	std::set<std::string> strings;
	for ( const ReadTag &t : inner ) {
		if ( t.code == 1 ) {
			frame++;
			frames++;
		} else if ( t.code == 12 ) {
			scripts += U16( t.body, 0 ) != 0x0007;	// retail's stop() is kept too
			if ( t.body.size() > 2 ) {
				scriptsParse = scriptsParse && ActionsParse( t.body, &strings );
			}
		} else if ( t.code == 43 ) {
			labels.push_back( Cstr( t.body, 0 ) );
		} else if ( t.code == 26 ) {
			int depth, character;
			std::string name;
			Placed( t.body, &depth, &character, &name );
			if ( name == "fnqaaPad" && frame == 1 ) {
				padId = character;
			} else if ( name == "fnqaaAlt" && frame == 1 ) {
				altId = character;
			} else if ( name == "text" ) {
				caption = true;
			} else {
				strayGlyphs++;
			}
		} else if ( t.code == 28 ) {
			strayGlyphs++;
		}
	}
	Check( frames == 2 && labels.size() == 2 && labels[0] == "a" && labels[1] == "lb", "the frames keep their labels" );
	Check( caption, "the caption stays in the prompt clip" );
	Check( strayGlyphs == 0, "retail's glyph leaves the prompt clip" );
	Check( scripts == 2, "every frame runs the script" );
	Check( scriptsParse, "the script's actions parse and branch onto actions" );
	Check( strings.count( "fnqaa_" ) && strings.count( "gotoAndStop" ) && strings.count( "onEnterFrame" ) &&
		strings.count( "textWidth" ) && strings.count( "a" ) && strings.count( "lb" ), "the script reads the descriptors" );
	Check( padId && defs.count( padId ) && defs[padId]->code == 39, "the pad child is defined" );
	Check( altId && defs.count( altId ) && defs[altId]->code == 39, "the glyph child is defined" );
	for ( size_t i = 0; i < tags.size(); i++ ) {
		if ( padId && &tags[i] == defs[padId] ) {
			padAt = i;
		}
		if ( altId && &tags[i] == defs[altId] ) {
			altAt = i;
		}
	}
	Check( padAt && altAt && padAt < promptAt && altAt < promptAt, "the children are defined before the prompt clip" );
	if ( !padId || !altId || !defs.count( padId ) || !defs.count( altId ) ) {
		return;
	}

	// the pad child holds retail's glyph, frame for frame
	{
		const Bytes &pad = defs[padId]->body;
		std::vector<ReadTag> t;
		Tags( pad.data() + 4, pad.size() - 4, t );
		std::set<int> chars;
		int shown = 0;
		bool stop = false;
		for ( const ReadTag &c : t ) {
			if ( c.code == 26 ) {
				int depth, character;
				std::string name;
				Placed( c.body, &depth, &character, &name );
				chars.insert( character );
			}
			shown += c.code == 1;
			stop = stop || ( c.code == 12 && c.body[0] == 0x07 );
		}
		Check( U16( pad, 2 ) == 2 && shown == 2, "the pad child has the prompt's frames" );
		Check( stop, "the pad child stops" );
		Check( chars.count( 1 ) && chars.count( 2 ) && chars.count( 3 ) && chars.count( 4 ), "the pad child shows retail's glyphs" );
	}

	// the glyph child: one named clip per glyph kind, each placed once
	{
		const Bytes &alt = defs[altId]->body;
		std::vector<ReadTag> t;
		Tags( alt.data() + 4, alt.size() - 4, t );
		std::map<std::string, int> kinds;	// name -> clip id
		std::set<int> depths;
		int shown = 0;
		for ( const ReadTag &c : t ) {
			if ( c.code == 26 ) {
				int depth, character;
				std::string name;
				Placed( c.body, &depth, &character, &name );
				kinds[name] = character;
				depths.insert( depth );
			}
			shown += c.code == 1;
		}
		Check( U16( alt, 2 ) == 1 && shown == 1, "the glyph child has one frame" );
		Check( depths.size() == kinds.size(), "each kind has its own depth" );
		int texts = 0;
		for ( const char *kind : { "key", "disc", "cross", "circle", "square", "triangle", "lb", "rb", "lt", "rt", "mouse1",
				  "mouse2", "mouse3" } ) {
			const auto k = kinds.find( kind );
			if ( k == kinds.end() || !defs.count( k->second ) || defs[k->second]->code != 39 ) {
				std::printf( "  missing glyph clip %s\n", kind );
				failures++;
				continue;
			}
			const Bytes &clip = defs[k->second]->body;
			std::vector<ReadTag> parts;
			Tags( clip.data() + 4, clip.size() - 4, parts );
			std::set<std::string> names;
			for ( const ReadTag &c : parts ) {
				if ( c.code == 26 ) {
					int depth, character;
					std::string name;
					Placed( c.body, &depth, &character, &name );
					names.insert( name );
					// the key cap's pieces are clips, which the script can move
					if ( !std::strcmp( kind, "key" ) && ( name == "l" || name == "m" || name == "r" ) ) {
						Check( defs.count( character ) && defs[character]->code == 39, "the key cap's pieces are clips" );
					}
				}
			}
			texts += names.count( "t" ) != 0;
			if ( !std::strcmp( kind, "key" ) ) {
				Check( names.count( "l" ) && names.count( "m" ) && names.count( "r" ) && names.count( "t" ), "the key cap's parts" );
			}
		}
		Check( texts == 3, "the key cap, the disc and the bumper label have text fields" );	// lb only: no rt here
	}
}

/* A movie like hud.gfx: buttonHelp imported (id 10) and a one-frame clip
 * (id 12) with its own disc (11, depth 1), the prompt (depth 2) and an
 * "A" (13, depth 7) above it. */
Bytes HudMovie() {
	Bytes tags;
	Bytes import;
	PStr( import, "library.swf" );
	P16( import, 1 );
	P16( import, 10 );
	PStr( import, "buttonHelp" );
	Tag( tags, 57, import );
	Tag( tags, 2, Shape( 11, 0, 460, 49, 509 ) );
	Tag( tags, 37, Text( 13, 400, 204, "A" ) );
	Bytes sprite;
	P16( sprite, 12 );
	P16( sprite, 1 );
	Tag( sprite, 26, Place( 2, 1, 11, true, 1, 1, 0, 0, nullptr ) );
	Tag( sprite, 26, Place( 2, 2, 10, true, 1, 1, 966, 16, "respawnNow" ) );
	Tag( sprite, 26, Place( 2, 7, 13, true, 0.75, 0.73, 114, 94, nullptr ) );
	Tag( sprite, 1, {} );
	Tag( sprite, 0, {} );
	Tag( tags, 39, sprite );
	Tag( tags, 1, {} );
	Tag( tags, 0, {} );
	Bytes movie = { 'F', 'W', 'S', 8, 0, 0, 0, 0 };
	Rect( movie, 0, 25600, 0, 14400 );
	P16( movie, 30 << 8 );
	P16( movie, 1 );
	movie.insert( movie.end(), tags.begin(), tags.end() );
	const uint32_t n = static_cast<uint32_t>( movie.size() );
	for ( int k = 0; k < 4; k++ ) {
		movie[4 + k] = static_cast<uint8_t>( n >> ( 8 * k ) );
	}
	return movie;
}

void TestUnderlays() {
	const Bytes movie = HudMovie();
	Bytes out;
	std::string why;
	Check( PatchMovie( "ui/hud.gfx", movie.data(), movie.size(), out, &why ), "the HUD's art beside a prompt is rewritten" );
	if ( out.empty() ) {
		std::printf( "  (%s)\n", why.c_str() );
		return;
	}
	std::vector<ReadTag> tags;
	Check( Tags( out.data() + 21, out.size() - 21, tags ), "the rewritten HUD's tags parse" );
	const ReadTag *sprite = nullptr;
	for ( const ReadTag &t : tags ) {
		if ( t.code == 39 && U16( t.body, 0 ) == 12 ) {
			sprite = &t;
		}
	}
	Check( sprite != nullptr, "the clip keeps its id" );
	if ( !sprite ) {
		return;
	}
	std::vector<ReadTag> inner;
	Tags( sprite->body.data() + 4, sprite->body.size() - 4, inner );
	std::map<std::string, int> depths;
	int frames = 0, scripts = 0, overChar = 0;
	bool afterFrame = false;
	for ( const ReadTag &c : inner ) {
		if ( c.code == 26 ) {
			int depth, character;
			std::string name;
			Placed( c.body, &depth, &character, &name );
			depths[name] = depth;
			if ( name == "fnqaaUnderA" ) {
				overChar = character;
			}
			afterFrame = afterFrame || frames > 0;
		}
		if ( c.code == 12 ) {
			scripts++;
			Check( ActionsParse( c.body, nullptr ), "the clip's script parses" );
		}
		frames += c.code == 1;
	}
	Check( frames == 1 && !afterFrame, "everything is placed in the clip's one frame" );
	Check( depths.count( "respawnNow" ) && depths["respawnNow"] == 2, "the prompt stays" );
	Check( depths.count( "fnqaaUnder0" ) && depths["fnqaaUnder0"] == 1 && depths.count( "fnqaaUnder1" ) &&
		depths["fnqaaUnder1"] == 7, "the art keeps its depths, in clips the script can hide" );
	Check( overChar == 10, "a second prompt goes over the art" );
	Check( scripts == 1, "the clip turns the second prompt to the art's button" );

	// a movie with no art beside its prompts is left alone
	Check( !PatchMovie( "ui/mainmenu.gfx", Movie().data(), Movie().size(), out, &why ), "other movies are left alone" );
}

void TestRefusals() {
	Bytes out;
	std::string why;
	const uint8_t junk[16] = { 'C', 'W', 'S', 8 };
	Check( !PatchLibrary( junk, sizeof( junk ), out, &why ) && !why.empty(), "a compressed movie is left alone" );
	Bytes movie = Movie();
	// rename the export: no prompt clips
	for ( size_t i = 0; i + 10 < movie.size(); i++ ) {
		if ( !std::memcmp( &movie[i], "buttonHelp", 10 ) ) {
			movie[i] = 'X';
		}
	}
	Check( !PatchLibrary( movie.data(), movie.size(), out, &why ), "a movie without prompt clips is left alone" );
	Check( IsLibraryMovie( "ui/library.gfx" ) && IsLibraryMovie( "UI\\Library.GFX" ) && !IsLibraryMovie( "ui/mylibrary.gfx" ),
		"the library is recognised by its path" );
	Check( IsFrontEndMovie( "ui/hud.gfx" ) && !IsFrontEndMovie( "ui/abutton.dds" ) && !IsFrontEndMovie( "maps/x.gfx" ),
		"front-end movies are recognised by their path" );
}

void TestDescriptors() {
	std::string d[BUTTON_COUNT];
	PadStyle xbox;
	xbox.type = "xboxone";
	PadDescriptors( xbox, d );
	bool retail = true;
	for ( const std::string &s : d ) {
		retail = retail && s.empty();
	}
	Check( retail, "an Xbox pad keeps retail's glyphs" );

	PadStyle ps;
	ps.type = "ps5";
	std::memcpy( ps.faces, "COST", 4 );
	PadDescriptors( ps, d );
	Check( d[A] == "cross" && d[B] == "circle" && d[X] == "square" && d[Y] == "triangle", "PlayStation face buttons" );
	Check( d[LB] == "lb:L1" && d[RT] == "rt:R2" && d[BACK] == "key:Create" && d[START] == "key:Options",
		"PlayStation shoulders and menu buttons" );

	PadStyle nin;
	nin.type = "switchpro";
	std::memcpy( nin.faces, "BAYX", 4 );
	PadDescriptors( nin, d );
	Check( d[A] == "disc:B" && d[B] == "disc:A" && d[X] == "disc:Y" && d[Y] == "disc:X", "Nintendo face buttons by position" );
	Check( d[LT] == "lt:ZL" && d[RB] == "rb:R" && d[START] == "key:+", "Nintendo shoulders and menu buttons" );

	Check( KeyCapLabel( "ENTER" ) == "Enter" && KeyCapLabel( "ESCAPE" ) == "Esc" && KeyCapLabel( "x" ) == "X" &&
		KeyCapLabel( "KP_LEFTARROW" ) == "Num 4" && KeyCapLabel( "F10" ) == "F10", "key cap labels" );
	Check( KeyDescriptor( "MOUSE1" ) == "mouse1" && KeyDescriptor( "MOUSE2" ) == "mouse2" &&
		KeyDescriptor( "MOUSE4" ) == "key:Mouse 4" && KeyDescriptor( "TAB" ) == "key:Tab", "key descriptors" );
	Check( std::strcmp( ButtonLabel( START ), "start" ) == 0 && std::strcmp( ButtonLabel( A ), "a" ) == 0, "button labels" );
}

}

int main() {
	TestRewrite();
	TestUnderlays();
	TestRefusals();
	TestDescriptors();
	if ( failures ) {
		std::printf( "%d failure(s)\n", failures );
		return 1;
	}
	std::printf( "qaa_ui_glyphs: all tests passed\n" );
	return 0;
}
