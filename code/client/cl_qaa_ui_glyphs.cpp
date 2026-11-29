/*
===========================================================================
FnQAA: button glyphs for the input device in use, in QAA's front end.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.

See cl_qaa_ui_glyphs.h and docs/UI.md (Button prompts).
===========================================================================
*/
#include "cl_qaa_ui_glyphs.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace qaa_glyphs {

namespace {

constexpr double PI = 3.14159265358979323846;

const char *const buttonLabels[BUTTON_COUNT] = { "a", "b", "x", "y", "rt", "lt", "rb", "lb", "back", "start" };

/* ==== SWF reading ========================================================= */

enum TagCode : uint16_t {
	TAG_END = 0, TAG_SHOW_FRAME = 1, TAG_DEFINE_SHAPE = 2, TAG_PLACE_OBJECT = 4, TAG_REMOVE_OBJECT = 5,
	TAG_DO_ACTION = 12, TAG_DEFINE_SHAPE2 = 22, TAG_PLACE_OBJECT2 = 26, TAG_REMOVE_OBJECT2 = 28,
	TAG_DEFINE_SHAPE3 = 32, TAG_DEFINE_EDIT_TEXT = 37, TAG_DEFINE_SPRITE = 39, TAG_FRAME_LABEL = 43,
	TAG_EXPORT_ASSETS = 56, TAG_IMPORT_ASSETS = 57, TAG_PLACE_OBJECT3 = 70, TAG_IMPORT_ASSETS2 = 71,
	TAG_DEFINE_SHAPE4 = 83,
};

/* Tags whose body starts with the character id they define (or, for the
 * font information tags, refer to: harmless when finding the largest). */
const std::set<uint16_t> idTags = { 2, 6, 7, 10, 11, 13, 14, 20, 21, 22, 32, 33, 34, 35, 36, 37, 39, 46, 48, 60,
	62, 73, 75, 83, 84, 88, 90, 1001, 1003, 1005, 1006, 1007, 1008, 1009 };

bool IsShapeTag( uint16_t code ) {
	return code == TAG_DEFINE_SHAPE || code == TAG_DEFINE_SHAPE2 || code == TAG_DEFINE_SHAPE3 || code == TAG_DEFINE_SHAPE4;
}

struct Tag {
	uint16_t code = 0;
	std::vector<uint8_t> body;
	bool longHeader = false;	// as read: written back the same way
};

bool ParseTags( const uint8_t *p, size_t size, std::vector<Tag> &tags ) {
	size_t at = 0;
	while ( at + 2 <= size ) {
		const uint16_t head = static_cast<uint16_t>( p[at] | p[at + 1] << 8 );
		at += 2;
		Tag t;
		t.code = head >> 6;
		size_t length = head & 0x3F;
		if ( length == 0x3F ) {
			if ( at + 4 > size ) {
				return false;
			}
			length = static_cast<size_t>( p[at] ) | static_cast<size_t>( p[at + 1] ) << 8 |
				static_cast<size_t>( p[at + 2] ) << 16 | static_cast<size_t>( p[at + 3] ) << 24;
			at += 4;
			t.longHeader = true;
		}
		if ( length > size - at ) {
			return false;
		}
		t.body.assign( p + at, p + at + length );
		at += length;
		tags.push_back( std::move( t ) );
		if ( tags.back().code == TAG_END ) {
			return true;
		}
	}
	return false;
}

uint16_t U16( const std::vector<uint8_t> &b, size_t at ) {
	return at + 2 <= b.size() ? static_cast<uint16_t>( b[at] | b[at + 1] << 8 ) : 0;
}

class BitReader {
public:
	BitReader( const std::vector<uint8_t> &b, size_t byte ) : bytes( b ), bit( byte * 8 ) {}
	uint32_t U( int n ) {
		uint32_t v = 0;
		for ( int i = 0; i < n; i++, bit++ ) {
			const size_t byte = bit >> 3;
			if ( byte >= bytes.size() ) {
				overrun = true;
				return v;
			}
			v = v << 1 | ( ( bytes[byte] >> ( 7 - ( bit & 7 ) ) ) & 1 );
		}
		return v;
	}
	int32_t S( int n ) {
		const uint32_t v = U( n );
		return n > 0 && ( v & ( 1u << ( n - 1 ) ) ) ? static_cast<int32_t>( v | ~( ( 1u << n ) - 1 ) ) : static_cast<int32_t>( v );
	}
	size_t Align() {
		bit = ( bit + 7 ) & ~static_cast<size_t>( 7 );
		return bit >> 3;
	}
	bool overrun = false;

private:
	const std::vector<uint8_t> &bytes;
	size_t bit;
};

struct Rect {
	int32_t x0 = 0, x1 = 0, y0 = 0, y1 = 0;
};

Rect ReadRect( BitReader &r ) {
	const int n = static_cast<int>( r.U( 5 ) );
	Rect rc;
	rc.x0 = r.S( n );
	rc.x1 = r.S( n );
	rc.y0 = r.S( n );
	rc.y1 = r.S( n );
	r.Align();
	return rc;
}

/* A 2D transform in twips: x' = sx x + r1 y + tx, y' = r0 x + sy y + ty. */
struct Matrix {
	double sx = 1, r0 = 0, r1 = 0, sy = 1, tx = 0, ty = 0;
};

Matrix ReadMatrix( BitReader &r ) {
	Matrix m;
	if ( r.U( 1 ) ) {
		const int n = static_cast<int>( r.U( 5 ) );
		m.sx = r.S( n ) / 65536.0;
		m.sy = r.S( n ) / 65536.0;
	}
	if ( r.U( 1 ) ) {
		const int n = static_cast<int>( r.U( 5 ) );
		m.r0 = r.S( n ) / 65536.0;
		m.r1 = r.S( n ) / 65536.0;
	}
	const int n = static_cast<int>( r.U( 5 ) );
	m.tx = r.S( n );
	m.ty = r.S( n );
	r.Align();
	return m;
}

void SkipColorTransform( BitReader &r, bool alpha ) {
	const bool add = r.U( 1 ) != 0, mult = r.U( 1 ) != 0;
	const int n = static_cast<int>( r.U( 4 ) );
	const int channels = alpha ? 4 : 3;
	if ( mult ) {
		r.U( n * channels );
	}
	if ( add ) {
		r.U( n * channels );
	}
	r.Align();
}

/* A PlaceObject2/3 or RemoveObject(2) tag, as far as a display list needs. */
struct Placement {
	bool remove = false, move = false, hasChar = false, hasMatrix = false;
	uint16_t depth = 0, character = 0;
	Matrix matrix;
	std::string name;
};

bool ReadPlacement( const Tag &t, Placement &p ) {
	const std::vector<uint8_t> &b = t.body;
	switch ( t.code ) {
	case TAG_REMOVE_OBJECT:
		p.remove = true;
		p.depth = U16( b, 2 );
		return b.size() >= 4;
	case TAG_REMOVE_OBJECT2:
		p.remove = true;
		p.depth = U16( b, 0 );
		return b.size() >= 2;
	case TAG_PLACE_OBJECT2:
	case TAG_PLACE_OBJECT3: {
		const bool v3 = t.code == TAG_PLACE_OBJECT3;
		if ( b.size() < ( v3 ? 4u : 3u ) ) {
			return false;
		}
		const uint8_t flags = b[0], flags2 = v3 ? b[1] : 0;
		size_t at = v3 ? 2 : 1;
		p.depth = U16( b, at );
		at += 2;
		p.move = ( flags & 0x01 ) != 0;
		p.hasChar = ( flags & 0x02 ) != 0;
		p.hasMatrix = ( flags & 0x04 ) != 0;
		if ( v3 && ( ( flags2 & 0x08 ) || ( ( flags2 & 0x10 ) && p.hasChar ) ) ) {
			while ( at < b.size() && b[at] ) {
				at++;
			}
			at++;
		}
		if ( p.hasChar ) {
			p.character = U16( b, at );
			at += 2;
		}
		BitReader r( b, at );
		if ( p.hasMatrix ) {
			p.matrix = ReadMatrix( r );
		}
		if ( flags & 0x08 ) {
			SkipColorTransform( r, true );
		}
		at = r.Align();
		if ( flags & 0x10 ) {
			at += 2;	// ratio
		}
		if ( flags & 0x20 ) {
			while ( at < b.size() && b[at] ) {
				p.name += static_cast<char>( b[at++] );
			}
			at++;
		}
		return !r.overrun && at <= b.size();
	}
	default:
		return false;
	}
}

bool IsPlacementTag( uint16_t code ) {
	return code == TAG_PLACE_OBJECT || code == TAG_PLACE_OBJECT2 || code == TAG_PLACE_OBJECT3 ||
		code == TAG_REMOVE_OBJECT || code == TAG_REMOVE_OBJECT2;
}

struct EditTextInfo {
	Rect bounds;
	uint16_t font = 0, height = 0;
	uint8_t color[4] = { 0, 0, 0, 255 };
};

bool ReadEditText( const std::vector<uint8_t> &b, EditTextInfo &e ) {
	BitReader r( b, 2 );
	e.bounds = ReadRect( r );
	size_t at = r.Align();
	if ( at + 2 > b.size() ) {
		return false;
	}
	const uint8_t f1 = b[at];
	at += 2;
	if ( !( f1 & 0x01 ) ) {
		return false;	// no font
	}
	e.font = U16( b, at );
	e.height = U16( b, at + 2 );
	at += 4;
	if ( f1 & 0x04 ) {
		if ( at + 4 > b.size() ) {
			return false;
		}
		std::memcpy( e.color, &b[at], 4 );
	}
	return true;
}

Rect ShapeBounds( const std::vector<uint8_t> &b ) {
	BitReader r( b, 2 );
	return ReadRect( r );
}

/* ==== SWF writing ========================================================= */

void Put16( std::vector<uint8_t> &out, uint32_t v ) {
	out.push_back( static_cast<uint8_t>( v ) );
	out.push_back( static_cast<uint8_t>( v >> 8 ) );
}

void PutString( std::vector<uint8_t> &out, const std::string &s ) {
	out.insert( out.end(), s.begin(), s.end() );
	out.push_back( 0 );
}

void WriteTag( std::vector<uint8_t> &out, const Tag &t ) {
	if ( t.body.size() < 0x3F && !t.longHeader ) {
		Put16( out, static_cast<uint32_t>( t.code ) << 6 | static_cast<uint32_t>( t.body.size() ) );
	} else {
		Put16( out, static_cast<uint32_t>( t.code ) << 6 | 0x3F );
		const uint32_t n = static_cast<uint32_t>( t.body.size() );
		Put16( out, n & 0xFFFF );
		Put16( out, n >> 16 );
	}
	out.insert( out.end(), t.body.begin(), t.body.end() );
}

class BitWriter {
public:
	explicit BitWriter( std::vector<uint8_t> &o ) : out( o ) {}
	~BitWriter() { Flush(); }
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
	void S( int32_t v, int n ) { U( static_cast<uint32_t>( v ) & ( n >= 32 ? ~0u : ( 1u << n ) - 1 ), n ); }
	void Flush() {
		if ( used ) {
			out.push_back( static_cast<uint8_t>( acc << ( 8 - used ) ) );
			acc = 0;
			used = 0;
		}
	}

private:
	std::vector<uint8_t> &out;
	uint8_t acc = 0;
	int used = 0;
};

int SignedBits( int32_t v ) {
	int n = 1;
	while ( v < -( 1 << ( n - 1 ) ) || v >= ( 1 << ( n - 1 ) ) ) {
		n++;
	}
	return n;
}

int UnsignedBits( uint32_t v ) {
	int n = 0;
	while ( v >> n ) {
		n++;
	}
	return n;
}

void WriteRect( BitWriter &w, const Rect &r ) {
	const int n = std::max( { SignedBits( r.x0 ), SignedBits( r.x1 ), SignedBits( r.y0 ), SignedBits( r.y1 ) } );
	w.U( static_cast<uint32_t>( n ), 5 );
	w.S( r.x0, n );
	w.S( r.x1, n );
	w.S( r.y0, n );
	w.S( r.y1, n );
	w.Flush();
}

void WriteMatrix( BitWriter &w, const Matrix &m ) {
	const int32_t sx = static_cast<int32_t>( std::lround( m.sx * 65536 ) ), sy = static_cast<int32_t>( std::lround( m.sy * 65536 ) );
	if ( sx != 65536 || sy != 65536 ) {
		const int n = std::max( SignedBits( sx ), SignedBits( sy ) );
		w.U( 1, 1 );
		w.U( static_cast<uint32_t>( n ), 5 );
		w.S( sx, n );
		w.S( sy, n );
	} else {
		w.U( 0, 1 );
	}
	w.U( 0, 1 );	// no rotation
	const int32_t tx = static_cast<int32_t>( std::lround( m.tx ) ), ty = static_cast<int32_t>( std::lround( m.ty ) );
	const int n = ( tx || ty ) ? std::max( SignedBits( tx ), SignedBits( ty ) ) : 0;
	w.U( static_cast<uint32_t>( n ), 5 );
	w.S( tx, n );
	w.S( ty, n );
	w.Flush();
}

Matrix Translate( double tx, double ty, double sx = 1, double sy = 1 ) {
	Matrix m;
	m.sx = sx;
	m.sy = sy;
	m.tx = tx;
	m.ty = ty;
	return m;
}

Tag PlaceObject2( uint16_t depth, uint16_t character, const Matrix *matrix, const std::string &name ) {
	Tag t;
	t.code = TAG_PLACE_OBJECT2;
	uint8_t flags = character ? 0x02 : 0;
	if ( matrix ) {
		flags |= 0x04;
	}
	if ( !name.empty() ) {
		flags |= 0x20;
	}
	t.body.push_back( flags );
	Put16( t.body, depth );
	if ( character ) {
		Put16( t.body, character );
	}
	if ( matrix ) {
		BitWriter w( t.body );
		WriteMatrix( w, *matrix );
	}
	if ( !name.empty() ) {
		PutString( t.body, name );
	}
	return t;
}

Tag RemoveObject2( uint16_t depth ) {
	Tag t;
	t.code = TAG_REMOVE_OBJECT2;
	Put16( t.body, depth );
	return t;
}

Tag FrameLabel( const std::string &label ) {
	Tag t;
	t.code = TAG_FRAME_LABEL;
	PutString( t.body, label );
	return t;
}

Tag Simple( uint16_t code ) {
	Tag t;
	t.code = code;
	return t;
}

Tag Sprite( uint16_t id, uint16_t frames, const std::vector<Tag> &tags ) {
	Tag t;
	t.code = TAG_DEFINE_SPRITE;
	Put16( t.body, id );
	Put16( t.body, frames );
	for ( const Tag &c : tags ) {
		WriteTag( t.body, c );
	}
	if ( tags.empty() || tags.back().code != TAG_END ) {
		WriteTag( t.body, Simple( TAG_END ) );
	}
	return t;
}

/* A dynamic text field in the movies' style: read-only, one line, the
 * given font, colour and alignment (0 left, 2 centre). */
Tag EditText( uint16_t id, const Rect &bounds, uint16_t font, uint16_t height, const uint8_t color[4], uint8_t align,
	const std::string &text ) {
	Tag t;
	t.code = TAG_DEFINE_EDIT_TEXT;
	Put16( t.body, id );
	{
		BitWriter w( t.body );
		WriteRect( w, bounds );
	}
	t.body.push_back( 0x8D );	// HasText, ReadOnly, HasTextColor, HasFont, as retail's
	t.body.push_back( 0x20 );	// HasLayout
	Put16( t.body, font );
	Put16( t.body, height );
	t.body.insert( t.body.end(), color, color + 4 );
	t.body.push_back( align );
	Put16( t.body, 0 );			// margins and indent
	Put16( t.body, 0 );
	Put16( t.body, 0 );
	Put16( t.body, 40 );		// leading, as retail's
	PutString( t.body, "" );	// no variable
	PutString( t.body, text );
	return t;
}

/* ==== shapes ============================================================== */

struct Point {
	double x, y;
};

/* Filled contours, one solid colour each, written as DefineShape. Solid
 * contours carry their fill on the right of the edges (clockwise in the
 * movies' y-down space, as retail's shapes do) and holes the reverse, so
 * overlaps never need even-odd rules. */
class ShapeBuilder {
public:
	int Fill( uint8_t r, uint8_t g, uint8_t b ) {
		fills.push_back( { r, g, b } );
		return static_cast<int>( fills.size() );
	}
	void Move( int fill, bool hole, double x, double y ) {
		contours.push_back( { { x, y }, {}, fill, hole } );
	}
	void Line( double x, double y ) { contours.back().segs.push_back( { false, { 0, 0 }, { x, y } } ); }
	void Curve( double cx, double cy, double x, double y ) { contours.back().segs.push_back( { true, { cx, cy }, { x, y } } ); }
	/* From the current point, assumed on the circle at angle a0, to a1
	 * (degrees, y down: 270 is the top), in quadratic pieces of at most 45. */
	void Arc( double cx, double cy, double r, double a0, double a1 ) {
		const int n = std::max( 1, static_cast<int>( std::ceil( std::fabs( a1 - a0 ) / 45.0 ) ) );
		const double step = ( a1 - a0 ) / n * PI / 180.0;
		double a = a0 * PI / 180.0;
		for ( int i = 0; i < n; i++ ) {
			const double m = a + step / 2, e = a + step, k = r / std::cos( step / 2 );
			Curve( cx + k * std::cos( m ), cy + k * std::sin( m ), cx + r * std::cos( e ), cy + r * std::sin( e ) );
			a = e;
		}
	}
	void Circle( int fill, bool hole, double cx, double cy, double r ) {
		Move( fill, hole, cx + r, cy );
		Arc( cx, cy, r, 0, 360 );
	}
	void Polygon( int fill, bool hole, const std::vector<Point> &pts ) {
		Move( fill, hole, pts[0].x, pts[0].y );
		for ( size_t i = 1; i < pts.size(); i++ ) {
			Line( pts[i].x, pts[i].y );
		}
	}
	void Box( int fill, bool hole, double x0, double y0, double x1, double y1 ) {
		Polygon( fill, hole, { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } } );
	}
	/* A rectangle with corners of radius r. */
	void RoundBox( int fill, bool hole, double x0, double y0, double x1, double y1, double r ) {
		r = std::min( { r, ( x1 - x0 ) / 2, ( y1 - y0 ) / 2 } );
		Move( fill, hole, x0 + r, y0 );
		Line( x1 - r, y0 );
		Arc( x1 - r, y0 + r, r, 270, 360 );
		Line( x1, y1 - r );
		Arc( x1 - r, y1 - r, r, 0, 90 );
		Line( x0 + r, y1 );
		Arc( x0 + r, y1 - r, r, 90, 180 );
		Line( x0, y0 + r );
		Arc( x0 + r, y0 + r, r, 180, 270 );
	}

	Tag Build( uint16_t id ) const;

private:
	struct Segment {
		bool curve;
		Point c, p;
	};
	struct Contour {
		Point start;
		std::vector<Segment> segs;
		int fill;
		bool hole;
	};
	std::vector<std::array<uint8_t, 3>> fills;
	std::vector<Contour> contours;
};

struct IPoint {
	int32_t x, y;
	bool operator==( const IPoint &o ) const { return x == o.x && y == o.y; }
};

IPoint Round( const Point &p ) {
	return { static_cast<int32_t>( std::lround( p.x ) ), static_cast<int32_t>( std::lround( p.y ) ) };
}

Tag ShapeBuilder::Build( uint16_t id ) const {
	struct ISeg {
		bool curve;
		IPoint c, p;
	};
	struct IContour {
		IPoint start;
		std::vector<ISeg> segs;
		int fill;
	};
	std::vector<IContour> out;
	Rect bounds = { INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN };
	const auto grow = [&bounds]( const IPoint &p ) {
		bounds.x0 = std::min( bounds.x0, p.x );
		bounds.x1 = std::max( bounds.x1, p.x );
		bounds.y0 = std::min( bounds.y0, p.y );
		bounds.y1 = std::max( bounds.y1, p.y );
	};
	for ( const Contour &c : contours ) {
		IContour ic;
		ic.start = Round( c.start );
		ic.fill = c.fill;
		grow( ic.start );
		for ( const Segment &s : c.segs ) {
			ISeg is = { s.curve, Round( s.c ), Round( s.p ) };
			if ( s.curve ) {
				grow( is.c );
			}
			grow( is.p );
			ic.segs.push_back( is );
		}
		if ( ic.segs.empty() ) {
			continue;
		}
		if ( !( ic.segs.back().p == ic.start ) ) {
			ic.segs.push_back( { false, { 0, 0 }, ic.start } );
		}
		// orientation from the polygon through every point, controls included
		double area = 0;
		IPoint prev = ic.start;
		for ( const ISeg &s : ic.segs ) {
			if ( s.curve ) {
				area += static_cast<double>( prev.x ) * s.c.y - static_cast<double>( s.c.x ) * prev.y;
				prev = s.c;
			}
			area += static_cast<double>( prev.x ) * s.p.y - static_cast<double>( s.p.x ) * prev.y;
			prev = s.p;
		}
		if ( ( area > 0 ) == c.hole ) {
			IContour rev;
			rev.fill = ic.fill;
			rev.start = ic.start;	// closed: the last point is the start
			for ( size_t i = ic.segs.size(); i-- > 0; ) {
				const IPoint to = i ? ic.segs[i - 1].p : ic.start;
				rev.segs.push_back( { ic.segs[i].curve, ic.segs[i].c, to } );
			}
			ic = rev;
		}
		out.push_back( ic );
	}
	Tag t;
	t.code = TAG_DEFINE_SHAPE;
	Put16( t.body, id );
	{
		BitWriter w( t.body );
		WriteRect( w, bounds );
	}
	t.body.push_back( static_cast<uint8_t>( fills.size() ) );
	for ( const auto &f : fills ) {
		t.body.push_back( 0x00 );	// solid
		t.body.insert( t.body.end(), f.begin(), f.end() );
	}
	t.body.push_back( 0 );			// no line styles
	const int fillBits = UnsignedBits( static_cast<uint32_t>( fills.size() ) );
	BitWriter w( t.body );
	w.U( static_cast<uint32_t>( fillBits ), 4 );
	w.U( 0, 4 );
	for ( const IContour &c : out ) {
		// style change: move to, fill 0 none, fill 1 this contour's
		w.U( 0, 1 );
		w.U( 0, 1 );	// new styles
		w.U( 0, 1 );	// line style
		w.U( 1, 1 );	// fill style 1
		w.U( 1, 1 );	// fill style 0
		w.U( 1, 1 );	// move to
		const int mb = std::max( SignedBits( c.start.x ), SignedBits( c.start.y ) );
		w.U( static_cast<uint32_t>( mb ), 5 );
		w.S( c.start.x, mb );
		w.S( c.start.y, mb );
		w.U( 0, fillBits );
		w.U( static_cast<uint32_t>( c.fill ), fillBits );
		IPoint at = c.start;
		for ( const ISeg &s : c.segs ) {
			if ( s.curve ) {
				const int32_t cdx = s.c.x - at.x, cdy = s.c.y - at.y, adx = s.p.x - s.c.x, ady = s.p.y - s.c.y;
				const int n = std::max( { 2, SignedBits( cdx ), SignedBits( cdy ), SignedBits( adx ), SignedBits( ady ) } );
				w.U( 1, 1 );
				w.U( 0, 1 );
				w.U( static_cast<uint32_t>( n - 2 ), 4 );
				w.S( cdx, n );
				w.S( cdy, n );
				w.S( adx, n );
				w.S( ady, n );
			} else {
				const int32_t dx = s.p.x - at.x, dy = s.p.y - at.y;
				if ( !dx && !dy ) {
					continue;
				}
				const int n = std::max( { 2, SignedBits( dx ), SignedBits( dy ) } );
				w.U( 1, 1 );
				w.U( 1, 1 );
				w.U( static_cast<uint32_t>( n - 2 ), 4 );
				w.U( 1, 1 );	// general line
				w.S( dx, n );
				w.S( dy, n );
			}
			at = s.p;
		}
	}
	w.U( 0, 6 );	// end of shape
	w.Flush();
	return t;
}

/* ==== ActionScript (AVM1) =================================================== */

enum Action : uint8_t {
	ACT_STOP = 0x07, ACT_SUBTRACT = 0x0B, ACT_MULTIPLY = 0x0C, ACT_NOT = 0x12, ACT_POP = 0x17,
	ACT_GET_VARIABLE = 0x1C, ACT_RETURN = 0x3E, ACT_INIT_ARRAY = 0x42, ACT_ADD2 = 0x47, ACT_LESS2 = 0x48,
	ACT_EQUALS2 = 0x49, ACT_OR = 0x11, ACT_GET_MEMBER = 0x4E, ACT_SET_MEMBER = 0x4F, ACT_CALL_METHOD = 0x52,
	ACT_STORE_REGISTER = 0x87, ACT_DEFINE_FUNCTION2 = 0x8E, ACT_PUSH = 0x96, ACT_JUMP = 0x99, ACT_IF = 0x9D,
};

struct Value {
	enum Kind { STRING, NUMBER, BOOLEAN, UNDEFINED, REGISTER } kind;
	std::string s;
	double n = 0;
};

Value Str( const std::string &s ) { return { Value::STRING, s, 0 }; }
Value Num( double n ) { return { Value::NUMBER, std::string(), n }; }
Value Undef() { return { Value::UNDEFINED, std::string(), 0 }; }
Value Bool( bool b ) { return { Value::BOOLEAN, std::string(), b ? 1.0 : 0.0 }; }
Value Reg( int r ) { return { Value::REGISTER, std::string(), static_cast<double>( r ) }; }

class Assembler {
public:
	void Op( uint8_t a ) { code.push_back( a ); }
	void Push( std::initializer_list<Value> values ) {
		std::vector<uint8_t> d;
		for ( const Value &v : values ) {
			switch ( v.kind ) {
			case Value::STRING:
				d.push_back( 0 );
				PutString( d, v.s );
				break;
			case Value::NUMBER:
				if ( v.n == std::floor( v.n ) && std::fabs( v.n ) < 1e9 ) {
					const int32_t i = static_cast<int32_t>( v.n );
					d.push_back( 7 );
					for ( int k = 0; k < 4; k++ ) {
						d.push_back( static_cast<uint8_t>( static_cast<uint32_t>( i ) >> ( 8 * k ) ) );
					}
				} else {
					uint64_t u;
					std::memcpy( &u, &v.n, 8 );
					d.push_back( 6 );	// a double: the high 32 bits first, each half little-endian
					for ( int k = 0; k < 4; k++ ) {
						d.push_back( static_cast<uint8_t>( u >> ( 32 + 8 * k ) ) );
					}
					for ( int k = 0; k < 4; k++ ) {
						d.push_back( static_cast<uint8_t>( u >> ( 8 * k ) ) );
					}
				}
				break;
			case Value::BOOLEAN:
				d.push_back( 5 );
				d.push_back( v.n != 0 );
				break;
			case Value::UNDEFINED:
				d.push_back( 3 );
				break;
			case Value::REGISTER:
				d.push_back( 4 );
				d.push_back( static_cast<uint8_t>( v.n ) );
				break;
			}
		}
		Record( ACT_PUSH, d );
	}
	void Store( int reg ) { Record( ACT_STORE_REGISTER, { static_cast<uint8_t>( reg ) } ); }
	/* register = top of stack, popped */
	void StorePop( int reg ) {
		Store( reg );
		Op( ACT_POP );
	}
	int Label() {
		labels.push_back( SIZE_MAX );
		return static_cast<int>( labels.size() ) - 1;
	}
	void Bind( int label ) { labels[label] = code.size(); }
	void If( int label ) { Branch( ACT_IF, label ); }
	void Jump( int label ) { Branch( ACT_JUMP, label ); }
	/* obj.name (obj already on the stack) */
	void Get( const std::string &name ) {
		Push( { Str( name ) } );
		Op( ACT_GET_MEMBER );
	}
	void Variable( const std::string &name ) {
		Push( { Str( name ) } );
		Op( ACT_GET_VARIABLE );
	}
	void ReturnUndefined() {
		Push( { Undef() } );
		Op( ACT_RETURN );
	}
	/* An anonymous function (pushed): this in r1, _global in r2. */
	void Function( int registers, const Assembler &body ) {
		std::vector<uint8_t> b = body.Resolved();
		std::vector<uint8_t> d;
		PutString( d, "" );
		Put16( d, 0 );		// no parameters
		d.push_back( static_cast<uint8_t>( registers ) );
		d.push_back( 0x29 );	// preload this; suppress arguments and super
		d.push_back( 0x01 );	// preload _global
		Put16( d, static_cast<uint32_t>( b.size() ) );
		Record( ACT_DEFINE_FUNCTION2, d );
		code.insert( code.end(), b.begin(), b.end() );
	}
	std::vector<uint8_t> Resolved() const {
		std::vector<uint8_t> c = code;
		for ( const Fixup &f : fixups ) {
			const int32_t offset = static_cast<int32_t>( labels[f.label] ) - static_cast<int32_t>( f.at + 2 );
			c[f.at] = static_cast<uint8_t>( offset );
			c[f.at + 1] = static_cast<uint8_t>( offset >> 8 );
		}
		return c;
	}

private:
	void Record( uint8_t a, const std::vector<uint8_t> &d ) {
		code.push_back( a );
		Put16( code, static_cast<uint32_t>( d.size() ) );
		code.insert( code.end(), d.begin(), d.end() );
	}
	void Branch( uint8_t a, int label ) {
		Record( a, { 0, 0 } );
		fixups.push_back( { code.size() - 2, label } );
	}
	struct Fixup {
		size_t at;
		int label;
	};
	std::vector<uint8_t> code;
	std::vector<size_t> labels;
	std::vector<Fixup> fixups;
};

Tag DoAction( const Assembler &a ) {
	Tag t;
	t.code = TAG_DO_ACTION;
	t.body = a.Resolved();
	t.body.push_back( 0 );
	return t;
}

Tag StopAction() {
	Assembler a;
	a.Op( ACT_STOP );
	return DoAction( a );
}

/* Where retail's prompt clips draw their disc (ui/library.gfx, frame "a"),
 * for placing a prompt over another movie's art (PatchUnderlays). */
const Rect PROMPT_DISC = { -460, 0, 40, 500 };

/* The glyph clip's children, one per kind of descriptor (see the header). */
const char *const glyphKinds[] = { "key", "disc", "cross", "circle", "square", "triangle", "lb", "rb", "lt", "rt",
	"mouse1", "mouse2", "mouse3" };

/* Key cap layout, in pixels: inner padding each side, the smallest width
 * (square), corner radius and the middle piece's width. */
constexpr double KEY_PAD = 4, KEY_MIN_WIDTH = 18, KEY_RADIUS = 3.5, KEY_MIDDLE = 1;

/*
 * The prompt clip's script, run in every frame it reaches and on every
 * frame (onEnterFrame): this.fnqaaTick shows retail's glyph for the
 * clip's frame, or the glyph _global.fnqaa_<label> describes.
 *
 *   var f = this._currentframe, d = _global["fnqaa_" + labels[f]];
 *   if (!(0 < d.length)) d = "";
 *   var k = f + "|" + d;
 *   if (pad.fnqaaK == k && alt.fnqaaK == k) return;   // the children keep it
 *   pad.fnqaaK = alt.fnqaaK = k;
 *   pad.gotoAndStop(f); pad._visible = d == ""; alt._visible = d != "";
 *   _parent.fnqaaUnder0..3._visible = d == "";   // PatchUnderlays
 *   _parent.fnqaaUnderA._visible = false;
 *   if (d == "") return;
 *   split d at the first ":" into kind and text;
 *   show alt[kind] alone (each kind's child: _visible); alt[kind].t.text = text;
 *   _parent.fnqaaUnderA._visible = kind is a pad's (not "key", "mouse1..3");
 *   if (kind == "key") size the cap (l, m, r) to the text, its right edge
 *   at the disc's; a caption on the left (buttonHelp_right) moves left by
 *   what the cap is wider than the disc, and back for any other glyph.
 */
Tag PromptScript( const std::vector<std::string> &frameLabels, bool captionRight, double glyphLeft, double glyphRight ) {
	enum { THIS = 1, GLOBAL = 2, PAD = 3, ALT = 4, FRAME = 5, DESC = 6, KEY = 7, PART = 8, TEXT = 9, WIDTH = 10, LEFT = 11, GLYPH = 12, REGS = 13 };
	Assembler f;
	f.Push( { Reg( THIS ) } );
	f.Get( "fnqaaPad" );
	f.StorePop( PAD );
	f.Push( { Reg( THIS ) } );
	f.Get( "fnqaaAlt" );
	f.StorePop( ALT );
	f.Push( { Reg( THIS ) } );
	f.Get( "_currentframe" );
	f.StorePop( FRAME );
	// d = _global["fnqaa_" + labels[f]]
	f.Push( { Reg( GLOBAL ), Str( "fnqaa_" ) } );
	for ( size_t i = frameLabels.size(); i-- > 0; ) {
		f.Push( { Str( frameLabels[i] ) } );
	}
	f.Push( { Str( "" ), Num( static_cast<double>( frameLabels.size() + 1 ) ) } );	// frames count from 1
	f.Op( ACT_INIT_ARRAY );
	f.Push( { Reg( FRAME ) } );
	f.Op( ACT_GET_MEMBER );
	f.Op( ACT_ADD2 );
	f.Op( ACT_GET_MEMBER );
	f.StorePop( DESC );
	const int haveDesc = f.Label();
	f.Push( { Num( 0 ), Reg( DESC ) } );
	f.Get( "length" );
	f.Op( ACT_LESS2 );
	f.If( haveDesc );
	f.Push( { Str( "" ) } );
	f.StorePop( DESC );
	f.Bind( haveDesc );
	// k = f + "|" + d
	f.Push( { Reg( FRAME ), Str( "|" ) } );
	f.Op( ACT_ADD2 );
	f.Push( { Reg( DESC ) } );
	f.Op( ACT_ADD2 );
	f.StorePop( KEY );
	const int change = f.Label();
	for ( int child : { PAD, ALT } ) {
		f.Push( { Reg( child ) } );
		f.Get( "fnqaaK" );
		f.Push( { Reg( KEY ) } );
		f.Op( ACT_EQUALS2 );
		f.Op( ACT_NOT );
		f.If( change );
	}
	f.ReturnUndefined();
	f.Bind( change );
	for ( int child : { PAD, ALT } ) {
		f.Push( { Reg( child ), Str( "fnqaaK" ), Reg( KEY ) } );
		f.Op( ACT_SET_MEMBER );
	}
	if ( !captionRight ) {
		// the caption back where retail has it (a key cap moves it below)
		const int known = f.Label();
		f.Push( { Reg( THIS ) } );
		f.Get( "fnqaaTextX" );
		f.Push( { Undef() } );
		f.Op( ACT_EQUALS2 );
		f.Op( ACT_NOT );
		f.If( known );
		f.Push( { Reg( THIS ), Str( "fnqaaTextX" ), Reg( THIS ) } );
		f.Get( "text" );
		f.Get( "_x" );
		f.Op( ACT_SET_MEMBER );
		f.Bind( known );
		f.Push( { Reg( THIS ) } );
		f.Get( "text" );
		f.Push( { Str( "_x" ), Reg( THIS ) } );
		f.Get( "fnqaaTextX" );
		f.Op( ACT_SET_MEMBER );
	}
	f.Push( { Reg( FRAME ), Num( 1 ), Reg( PAD ), Str( "gotoAndStop" ) } );
	f.Op( ACT_CALL_METHOD );
	f.Op( ACT_POP );
	f.Push( { Reg( PAD ), Str( "_visible" ), Reg( DESC ), Str( "" ) } );
	f.Op( ACT_EQUALS2 );
	f.Op( ACT_SET_MEMBER );
	f.Push( { Reg( ALT ), Str( "_visible" ), Reg( DESC ), Str( "" ) } );
	f.Op( ACT_EQUALS2 );
	f.Op( ACT_NOT );
	f.Op( ACT_SET_MEMBER );
	for ( int i = 0; i < 4; i++ ) {	// retail art drawn with the prompt (PatchUnderlays)
		f.Push( { Reg( THIS ) } );
		f.Get( "_parent" );
		f.Get( "fnqaaUnder" + std::to_string( i ) );
		f.Push( { Str( "_visible" ), Reg( DESC ), Str( "" ) } );
		f.Op( ACT_EQUALS2 );
		f.Op( ACT_SET_MEMBER );
	}
	f.Push( { Reg( THIS ) } );	// and the prompt over that art: hidden unless a pad's glyph
	f.Get( "_parent" );
	f.Get( "fnqaaUnderA" );
	f.Push( { Str( "_visible" ), Bool( false ) } );
	f.Op( ACT_SET_MEMBER );
	const int alternative = f.Label();
	f.Push( { Reg( DESC ), Str( "" ) } );
	f.Op( ACT_EQUALS2 );
	f.Op( ACT_NOT );
	f.If( alternative );
	f.ReturnUndefined();
	f.Bind( alternative );
	// part = d.indexOf(":")
	f.Push( { Str( ":" ), Num( 1 ), Reg( DESC ), Str( "indexOf" ) } );
	f.Op( ACT_CALL_METHOD );
	f.StorePop( PART );
	const int split = f.Label(), parsed = f.Label();
	f.Push( { Reg( PART ), Num( 0 ) } );
	f.Op( ACT_LESS2 );
	f.Op( ACT_NOT );
	f.If( split );
	f.Push( { Str( "" ) } );
	f.StorePop( TEXT );
	f.Push( { Reg( DESC ) } );
	f.StorePop( PART );
	f.Jump( parsed );
	f.Bind( split );
	f.Push( { Reg( PART ), Num( 1 ) } );
	f.Op( ACT_ADD2 );
	f.Push( { Num( 1 ), Reg( DESC ), Str( "substr" ) } );
	f.Op( ACT_CALL_METHOD );
	f.StorePop( TEXT );
	f.Push( { Reg( PART ), Num( 0 ), Num( 2 ), Reg( DESC ), Str( "substr" ) } );
	f.Op( ACT_CALL_METHOD );
	f.StorePop( PART );
	f.Bind( parsed );
	for ( const char *kind : glyphKinds ) {	// alt[kind]._visible = part == kind
		f.Push( { Reg( ALT ) } );
		f.Get( kind );
		f.Push( { Str( "_visible" ), Reg( PART ), Str( kind ) } );
		f.Op( ACT_EQUALS2 );
		f.Op( ACT_SET_MEMBER );
	}
	f.Push( { Reg( ALT ), Reg( PART ) } );
	f.Op( ACT_GET_MEMBER );
	f.StorePop( GLYPH );
	// _parent.fnqaaUnderA._visible = part is a pad's (not a key cap or a mouse)
	f.Push( { Reg( THIS ) } );
	f.Get( "_parent" );
	f.Get( "fnqaaUnderA" );
	f.Push( { Str( "_visible" ), Reg( PART ), Str( "key" ) } );
	f.Op( ACT_EQUALS2 );
	for ( const char *mouse : { "mouse1", "mouse2", "mouse3" } ) {
		f.Push( { Reg( PART ), Str( mouse ) } );
		f.Op( ACT_EQUALS2 );
		f.Op( ACT_OR );
	}
	f.Op( ACT_NOT );
	f.Op( ACT_SET_MEMBER );
	f.Push( { Reg( GLYPH ) } );
	f.Get( "t" );
	f.Push( { Str( "text" ), Reg( TEXT ) } );
	f.Op( ACT_SET_MEMBER );
	const int key = f.Label();
	f.Push( { Reg( PART ), Str( "key" ) } );
	f.Op( ACT_EQUALS2 );
	f.If( key );
	f.ReturnUndefined();
	f.Bind( key );
	// width = max(t.textWidth + 2 pad, min)
	f.Push( { Reg( GLYPH ) } );
	f.Get( "t" );
	f.Get( "textWidth" );
	f.Push( { Num( 2 * KEY_PAD ) } );
	f.Op( ACT_ADD2 );
	f.StorePop( WIDTH );
	const int wide = f.Label();
	f.Push( { Reg( WIDTH ), Num( KEY_MIN_WIDTH ) } );
	f.Op( ACT_LESS2 );
	f.Op( ACT_NOT );
	f.If( wide );
	f.Push( { Num( KEY_MIN_WIDTH ) } );
	f.StorePop( WIDTH );
	f.Bind( wide );
	// the cap ends where retail's disc does and grows left, away from a
	// caption on the right; a caption on the left moves left with it
	f.Push( { Num( glyphRight ), Reg( WIDTH ) } );
	f.Op( ACT_SUBTRACT );
	f.StorePop( LEFT );
	if ( !captionRight ) {
		const int fits = f.Label();
		f.Push( { Reg( WIDTH ), Num( glyphRight - glyphLeft ) } );
		f.Op( ACT_SUBTRACT );
		f.StorePop( PART );	// free by now: how much wider than the disc
		f.Push( { Num( 0 ), Reg( PART ) } );
		f.Op( ACT_LESS2 );
		f.Op( ACT_NOT );
		f.If( fits );
		f.Push( { Reg( THIS ) } );
		f.Get( "text" );
		f.Push( { Str( "_x" ), Reg( THIS ) } );
		f.Get( "fnqaaTextX" );
		f.Push( { Reg( PART ) } );
		f.Op( ACT_SUBTRACT );
		f.Op( ACT_SET_MEMBER );
		f.Bind( fits );
	}
	f.Push( { Reg( GLYPH ) } );
	f.Get( "l" );
	f.Push( { Str( "_x" ), Reg( LEFT ) } );
	f.Op( ACT_SET_MEMBER );
	f.Push( { Reg( GLYPH ) } );
	f.Get( "m" );
	f.Push( { Str( "_x" ), Reg( LEFT ), Num( KEY_RADIUS ) } );
	f.Op( ACT_ADD2 );
	f.Op( ACT_SET_MEMBER );
	f.Push( { Reg( GLYPH ) } );
	f.Get( "m" );
	f.Push( { Str( "_xscale" ), Reg( WIDTH ), Num( 2 * KEY_RADIUS ) } );
	f.Op( ACT_SUBTRACT );
	f.Push( { Num( 100 / KEY_MIDDLE ) } );
	f.Op( ACT_MULTIPLY );
	f.Op( ACT_SET_MEMBER );
	f.Push( { Reg( GLYPH ) } );
	f.Get( "r" );
	f.Push( { Str( "_x" ), Reg( LEFT ), Reg( WIDTH ) } );
	f.Op( ACT_ADD2 );
	f.Push( { Num( KEY_RADIUS ) } );
	f.Op( ACT_SUBTRACT );
	f.Op( ACT_SET_MEMBER );
	// t._x = left + (width - textWidth) / 2 - 2 (the field's gutter)
	f.Push( { Reg( GLYPH ) } );
	f.Get( "t" );
	f.Push( { Str( "_x" ), Reg( LEFT ), Reg( WIDTH ), Reg( GLYPH ) } );
	f.Get( "t" );
	f.Get( "textWidth" );
	f.Op( ACT_SUBTRACT );
	f.Push( { Num( 0.5 ) } );
	f.Op( ACT_MULTIPLY );
	f.Op( ACT_ADD2 );
	f.Push( { Num( 2 ) } );
	f.Op( ACT_SUBTRACT );
	f.Op( ACT_SET_MEMBER );

	// the frame: install this.fnqaaTick (and onEnterFrame) once, then run it
	Assembler a;
	const int call = a.Label();
	a.Variable( "this" );
	a.Get( "fnqaaTick" );
	a.If( call );
	a.Variable( "this" );
	a.Push( { Str( "fnqaaTick" ) } );
	a.Function( REGS, f );
	a.Op( ACT_SET_MEMBER );
	a.Variable( "this" );
	a.Push( { Str( "onEnterFrame" ) } );
	a.Variable( "this" );
	a.Get( "fnqaaTick" );
	a.Op( ACT_SET_MEMBER );
	a.Bind( call );
	a.Push( { Num( 0 ) } );
	a.Variable( "this" );
	a.Push( { Str( "fnqaaTick" ) } );
	a.Op( ACT_CALL_METHOD );
	a.Op( ACT_POP );
	return DoAction( a );
}

/* ==== the movie ============================================================= */

struct Character {
	uint16_t code;
	const std::vector<uint8_t> *body;
};

/* What a prompt clip shows on one of its labelled frames. */
struct Shown {
	uint16_t shape = 0, text = 0;
	Matrix shapeMatrix, textMatrix;
};

struct Prompt {
	size_t index = 0;				// in the movie's tags
	uint16_t id = 0, frames = 0;
	std::vector<std::vector<Tag>> frameTags;	// control tags per frame, ShowFrame excluded
	std::vector<std::string> labels;			// per frame, "" if none
	uint16_t captionDepth = 0;
	Matrix caption;
	std::map<std::string, Shown> shown;
};

bool ReadPrompt( const std::vector<Tag> &tags, size_t index, const std::map<uint16_t, Character> &chars, Prompt &p,
	std::string *why ) {
	const Tag &t = tags[index];
	p.index = index;
	p.id = U16( t.body, 0 );
	p.frames = U16( t.body, 2 );
	std::vector<Tag> inner;
	if ( t.body.size() < 4 || !ParseTags( t.body.data() + 4, t.body.size() - 4, inner ) ) {
		*why = "a prompt clip does not parse";
		return false;
	}
	struct Entry {
		uint16_t character;
		Matrix matrix;
	};
	std::map<uint16_t, Entry> list;
	p.frameTags.emplace_back();
	p.labels.emplace_back();
	for ( const Tag &c : inner ) {
		if ( c.code == TAG_END ) {
			break;
		}
		if ( c.code == TAG_SHOW_FRAME ) {
			const std::string &label = p.labels.back();
			if ( !label.empty() ) {
				Shown s;
				for ( const auto &e : list ) {
					if ( e.first == p.captionDepth ) {
						continue;
					}
					const auto ch = chars.find( e.second.character );
					if ( ch == chars.end() ) {
						continue;
					}
					if ( IsShapeTag( ch->second.code ) && !s.shape ) {
						s.shape = e.second.character;
						s.shapeMatrix = e.second.matrix;
					} else if ( ch->second.code == TAG_DEFINE_EDIT_TEXT && !s.text ) {
						s.text = e.second.character;
						s.textMatrix = e.second.matrix;
					}
				}
				p.shown[label] = s;
			}
			p.frameTags.emplace_back();
			p.labels.emplace_back();
			continue;
		}
		if ( c.code == TAG_FRAME_LABEL ) {
			p.labels.back() = std::string( c.body.begin(), std::find( c.body.begin(), c.body.end(), 0 ) );
		}
		if ( IsPlacementTag( c.code ) ) {
			Placement pl;
			if ( !ReadPlacement( c, pl ) ) {
				*why = "a placement in a prompt clip does not parse";
				return false;
			}
			if ( pl.remove ) {
				list.erase( pl.depth );
			} else {
				Entry &e = list[pl.depth];
				if ( !pl.move ) {
					e = Entry{ 0, Matrix() };
				}
				if ( pl.hasChar ) {
					e.character = pl.character;
				}
				if ( pl.hasMatrix ) {
					e.matrix = pl.matrix;
				}
			}
			if ( pl.name == "text" ) {
				p.captionDepth = pl.depth;
				p.caption = pl.matrix;
			}
		}
		p.frameTags.back().push_back( c );
	}
	// the frame after the last ShowFrame is empty
	p.frameTags.pop_back();
	p.labels.pop_back();
	if ( p.frameTags.size() != p.frames || !p.captionDepth ) {
		*why = "a prompt clip has no caption or its frames do not match";
		return false;
	}
	if ( !p.shown.count( "a" ) || !p.shown["a"].shape || !p.shown["a"].text ) {
		*why = "a prompt clip has no A frame";
		return false;
	}
	return true;
}

Rect Transformed( const Rect &r, const Matrix &m ) {
	const double xs[2] = { m.sx * r.x0 + m.tx, m.sx * r.x1 + m.tx }, ys[2] = { m.sy * r.y0 + m.ty, m.sy * r.y1 + m.ty };
	Rect o;
	o.x0 = static_cast<int32_t>( std::min( xs[0], xs[1] ) );
	o.x1 = static_cast<int32_t>( std::max( xs[0], xs[1] ) );
	o.y0 = static_cast<int32_t>( std::min( ys[0], ys[1] ) );
	o.y1 = static_cast<int32_t>( std::max( ys[0], ys[1] ) );
	return o;
}

class IdSource {
public:
	explicit IdSource( uint16_t last ) : next( last + 1 ) {}
	uint16_t operator()() { return next++; }
	bool Exhausted() const { return next == 0 || next > 0xFF00; }

private:
	uint16_t next;
};

const uint8_t BLACK[4] = { 0, 0, 0, 255 };

/* The alternative glyphs, one frame each (see the header), all in the
 * prompt clips' coordinates: the disc of retail's A frame is the box. */
bool BuildGlyphs( const Prompt &p, const std::map<uint16_t, Character> &chars, IdSource &ids, std::vector<Tag> &defs,
	uint16_t &spriteId ) {
	const Shown &a = p.shown.at( "a" );
	const Rect disc = Transformed( ShapeBounds( *chars.at( a.shape ).body ), a.shapeMatrix );
	EditTextInfo letter;
	if ( !ReadEditText( *chars.at( a.text ).body, letter ) ) {
		return false;
	}
	const double cx = ( disc.x0 + disc.x1 ) / 2.0, cy = ( disc.y0 + disc.y1 ) / 2.0, r = ( disc.x1 - disc.x0 ) / 2.0;
	const double u = r / 230.0;	// retail's disc is 230 twips across the radius
	const uint8_t symbol[3] = { 204, 204, 204 }, grey[3] = { 179, 179, 179 };

	// One child clip per kind, all placed for good and shown one at a time
	// (_visible): GFx keeps clips the script has moved when a timeline
	// jumps back, so frames per kind would leave pieces behind.
	std::vector<Tag> children;
	const auto frame = [&]( const std::string &kind, std::vector<Tag> place ) {
		const uint16_t id = ids();
		place.push_back( Simple( TAG_SHOW_FRAME ) );
		defs.push_back( Sprite( id, 1, place ) );
		children.push_back( PlaceObject2( static_cast<uint16_t>( children.size() + 1 ), id, nullptr, kind ) );
	};
	const Matrix identity;
	const auto shape = [&]( const ShapeBuilder &s ) {
		const uint16_t id = ids();
		defs.push_back( s.Build( id ) );
		return id;
	};
	const auto disc_ = [&]( uint8_t cr, uint8_t cg, uint8_t cb ) {
		ShapeBuilder s;
		s.Circle( s.Fill( cr, cg, cb ), false, cx, cy, r );
		return shape( s );
	};

	// a key cap: left end, a middle piece scaled to the label, right end
	{
		const double top = cy - 9 * 20 * u, bottom = cy + 9 * 20 * u, rad = KEY_RADIUS * 20;
		ShapeBuilder l, m, rr;
		l.RoundBox( l.Fill( grey[0], grey[1], grey[2] ), false, 0, top, 2 * rad + 20, bottom, rad );
		m.Box( m.Fill( grey[0], grey[1], grey[2] ), false, 0, top, KEY_MIDDLE * 20, bottom );	// the ends overlap it
		rr.RoundBox( rr.Fill( grey[0], grey[1], grey[2] ), false, -rad - 20, top, rad, bottom, rad );
		// clips, not shapes: ActionScript cannot address a shape
		const auto clip = [&]( const ShapeBuilder &piece ) {
			const uint16_t shapeId = shape( piece ), id = ids();
			defs.push_back( Sprite( id, 1, { PlaceObject2( 1, shapeId, &identity, std::string() ), Simple( TAG_SHOW_FRAME ) } ) );
			return id;
		};
		const uint16_t lid = clip( l ), mid = clip( m ), rid = clip( rr );
		const uint16_t height = static_cast<uint16_t>( std::lround( 240 * u ) );
		Rect bounds = { -40, 4000, -40, static_cast<int32_t>( height * 1.2 ) + 40 };
		const uint16_t tid = ids();
		defs.push_back( EditText( tid, bounds, letter.font, height, BLACK, 0, "" ) );
		const Matrix tm = Translate( 0, cy - height * 0.66 );
		frame( "key", { PlaceObject2( 1, lid, &identity, "l" ), PlaceObject2( 2, mid, &identity, "m" ),
			PlaceObject2( 3, rid, &identity, "r" ), PlaceObject2( 4, tid, &tm, "t" ) } );
	}

	// a neutral disc with a letter, as retail's A to Y
	{
		const uint16_t did = disc_( 68, 68, 68 );
		const double sx = a.textMatrix.sx, sy = a.textMatrix.sy;
		Rect bounds = { 0, static_cast<int32_t>( ( disc.x1 - disc.x0 ) / sx ) + 80, letter.bounds.y0, letter.bounds.y1 };
		const uint16_t tid = ids();
		defs.push_back( EditText( tid, bounds, letter.font, letter.height, letter.color, 2, "" ) );
		const Matrix tm = Translate( disc.x0 - 40 * sx, a.textMatrix.ty, sx, sy );
		frame( "disc", { PlaceObject2( 1, did, &identity, std::string() ), PlaceObject2( 4, tid, &tm, "t" ) } );
	}

	// PlayStation's face buttons: retail's discs with the symbols
	{
		ShapeBuilder s;
		const int f = s.Fill( symbol[0], symbol[1], symbol[2] );
		const double arm = 105 * u, half = 20 * u, k = std::sqrt( 0.5 );
		const Point plus[12] = { { half, -arm }, { half, -half }, { arm, -half }, { arm, half }, { half, half }, { half, arm },
			{ -half, arm }, { -half, half }, { -arm, half }, { -arm, -half }, { -half, -half }, { -half, -arm } };
		std::vector<Point> cross;
		for ( const Point &q : plus ) {
			cross.push_back( { cx + k * ( q.x - q.y ), cy + k * ( q.x + q.y ) } );
		}
		s.Polygon( f, false, cross );
		frame( "cross", { PlaceObject2( 1, disc_( 20, 70, 130 ), &identity, std::string() ),
			PlaceObject2( 2, shape( s ), &identity, std::string() ) } );
	}
	{
		ShapeBuilder s;
		const int f = s.Fill( symbol[0], symbol[1], symbol[2] );
		s.Circle( f, false, cx, cy, 98 * u );
		s.Circle( f, true, cx, cy, 60 * u );
		frame( "circle", { PlaceObject2( 1, disc_( 117, 10, 10 ), &identity, std::string() ),
			PlaceObject2( 2, shape( s ), &identity, std::string() ) } );
	}
	{
		ShapeBuilder s;
		const int f = s.Fill( symbol[0], symbol[1], symbol[2] );
		s.Box( f, false, cx - 82 * u, cy - 82 * u, cx + 82 * u, cy + 82 * u );
		s.Box( f, true, cx - 48 * u, cy - 48 * u, cx + 48 * u, cy + 48 * u );
		frame( "square", { PlaceObject2( 1, disc_( 110, 30, 85 ), &identity, std::string() ),
			PlaceObject2( 2, shape( s ), &identity, std::string() ) } );
	}
	{
		ShapeBuilder s;
		const int f = s.Fill( symbol[0], symbol[1], symbol[2] );
		const double ty = cy + 14 * u;
		const auto tri = [&]( double rad ) {
			std::vector<Point> pts;
			for ( int i = 0; i < 3; i++ ) {
				const double ang = ( 270 + 120 * i ) * PI / 180;
				pts.push_back( { cx + rad * std::cos( ang ), ty + rad * std::sin( ang ) } );
			}
			return pts;
		};
		s.Polygon( f, false, tri( 116 * u ) );
		s.Polygon( f, true, tri( 50 * u ) );
		frame( "triangle", { PlaceObject2( 1, disc_( 10, 100, 80 ), &identity, std::string() ),
			PlaceObject2( 2, shape( s ), &identity, std::string() ) } );
	}

	// retail's shoulder shapes with another label, centred
	for ( const char *label : { "lb", "rb", "lt", "rt" } ) {
		const auto it = p.shown.find( label );
		if ( it == p.shown.end() || !it->second.shape || !it->second.text ) {
			frame( label, {} );
			continue;
		}
		const Shown &s = it->second;
		EditTextInfo e;
		if ( !ReadEditText( *chars.at( s.text ).body, e ) ) {
			return false;
		}
		const Rect box = Transformed( ShapeBounds( *chars.at( s.shape ).body ), s.shapeMatrix );
		Rect bounds = { 0, box.x1 - box.x0 + 80, e.bounds.y0, e.bounds.y1 };
		const uint16_t tid = ids();
		defs.push_back( EditText( tid, bounds, e.font, e.height, e.color, 2, "" ) );
		const Matrix tm = Translate( box.x0 - 40, s.textMatrix.ty, 1, s.textMatrix.sy );
		frame( label, { PlaceObject2( 1, s.shape, &s.shapeMatrix, std::string() ), PlaceObject2( 4, tid, &tm, "t" ) } );
	}

	// a mouse: grey body, black dividers and the button marked
	{
		const double w = 140 * u, top = cy - 200 * u, bottom = cy + 200 * u, split = top + 170 * u, line = 8 * u, inset = 22 * u;
		ShapeBuilder body;
		body.RoundBox( body.Fill( grey[0], grey[1], grey[2] ), false, cx - w, top, cx + w, bottom, w );
		const uint16_t bodyId = shape( body );
		// a button: inside the body's top arc, inset from the edge and the dividers
		const auto button = [&]( ShapeBuilder &s, int f, bool right ) {
			const double sign = right ? 1 : -1, ir = w - inset, inner = line + 14 * u, low = split - line - 14 * u;
			const double end = std::asin( std::min( 1.0, inner / ir ) ) * 180 / PI;	// from the vertical
			s.Move( f, false, cx + sign * inner, low );
			s.Line( cx + sign * ir, low );
			s.Line( cx + sign * ir, top + w );
			s.Arc( cx, top + w, ir, right ? 360 : 180, right ? 270 + end : 270 - end );
			s.Line( cx + sign * inner, low );
		};
		for ( int marked = 1; marked <= 3; marked++ ) {
			ShapeBuilder s;
			const int f = s.Fill( 0, 0, 0 );
			s.Box( f, false, cx - w + 2 * u, split - line, cx + w - 2 * u, split + line );
			if ( marked == 3 ) {
				s.Box( f, false, cx - line, top + 12 * u, cx + line, top + 36 * u );
				s.RoundBox( f, false, cx - 22 * u, top + 44 * u, cx + 22 * u, split - 26 * u, 18 * u );
				s.Box( f, false, cx - line, split - 18 * u, cx + line, split - line );
			} else {
				s.Box( f, false, cx - line, top + 10 * u, cx + line, split - line );
				button( s, f, marked == 2 );
			}
			frame( "mouse" + std::to_string( marked ), { PlaceObject2( 1, bodyId, &identity, std::string() ),
				PlaceObject2( 2, shape( s ), &identity, std::string() ) } );
		}
	}

	spriteId = ids();
	children.push_back( Simple( TAG_SHOW_FRAME ) );
	defs.push_back( Sprite( spriteId, 1, children ) );
	return true;
}

/* The prompt clip rewritten: its glyph moves into a child clip with the
 * same frames, beside the glyph clip, and every frame runs the script. */
void RewritePrompt( const Prompt &p, uint16_t padId, uint16_t glyphsId, const std::map<uint16_t, Character> &chars,
	Tag &padSprite, Tag &prompt ) {
	std::vector<Tag> pad, outer;
	pad.push_back( StopAction() );
	const Shown &a = p.shown.at( "a" );
	const Rect disc = Transformed( ShapeBounds( *chars.at( a.shape ).body ), a.shapeMatrix );
	const bool captionRight = p.caption.tx > ( disc.x0 + disc.x1 ) / 2.0;
	const Tag script = PromptScript( p.labels, captionRight, disc.x0 / 20.0, disc.x1 / 20.0 );
	const Matrix identity;
	for ( size_t i = 0; i < p.frameTags.size(); i++ ) {
		for ( const Tag &t : p.frameTags[i] ) {
			Placement pl;
			if ( IsPlacementTag( t.code ) && ReadPlacement( t, pl ) && pl.depth != p.captionDepth ) {
				pad.push_back( t );
			} else {
				outer.push_back( t );
			}
		}
		if ( i == 0 ) {
			outer.push_back( PlaceObject2( 100, padId, &identity, "fnqaaPad" ) );
			outer.push_back( PlaceObject2( 101, glyphsId, &identity, "fnqaaAlt" ) );
		}
		outer.push_back( script );
		pad.push_back( Simple( TAG_SHOW_FRAME ) );
		outer.push_back( Simple( TAG_SHOW_FRAME ) );
	}
	padSprite = Sprite( padId, p.frames, pad );
	prompt = Sprite( p.id, p.frames, outer );
}

}	// namespace

const char *ButtonLabel( int button ) {
	return button >= 0 && button < BUTTON_COUNT ? buttonLabels[button] : "";
}

namespace {

bool EndsWithPath( const char *qpath, const char *name, bool anyFile ) {
	const size_t n = std::strlen( qpath ), m = std::strlen( name );
	if ( n < m ) {
		return false;
	}
	for ( size_t i = 0; i < m; i++ ) {
		const char c = qpath[n - m + i] == '\\' ? '/' : qpath[n - m + i];
		if ( std::tolower( static_cast<unsigned char>( c ) ) != name[i] ) {
			return false;
		}
	}
	if ( anyFile ) {
		return true;
	}
	return n == m || qpath[n - m - 1] == '/' || qpath[n - m - 1] == '\\';
}

/* A movie's tags and the characters they define, export and import. */
struct Movie {
	size_t start = 0;	// of the tags, after the header
	std::vector<Tag> tags;
	std::map<uint16_t, Character> chars;
	std::map<std::string, uint16_t> exports;
	std::map<uint16_t, std::string> imports;	// id -> exported name in its movie
	uint16_t last = 0;	// the largest character id
};

bool ReadMovie( const uint8_t *data, size_t size, Movie &m, std::string *why ) {
	if ( size < 12 || !( ( data[0] == 'G' && data[1] == 'F' && data[2] == 'X' ) || ( data[0] == 'F' && data[1] == 'W' && data[2] == 'S' ) ) ) {
		*why = "not an uncompressed movie";
		return false;
	}
	const std::vector<uint8_t> head( data, data + std::min<size_t>( size, 32 ) );
	BitReader hr( head, 8 );
	ReadRect( hr );
	m.start = hr.Align() + 4;	// frame rate, frame count
	if ( hr.overrun || m.start >= size || !ParseTags( data + m.start, size - m.start, m.tags ) ) {
		*why = "the movie's tags do not parse";
		return false;
	}
	for ( const Tag &t : m.tags ) {
		if ( idTags.count( t.code ) && t.body.size() >= 2 ) {
			const uint16_t id = U16( t.body, 0 );
			m.last = std::max( m.last, id );
			if ( !m.chars.count( id ) ) {
				m.chars[id] = { t.code, &t.body };
			}
		} else if ( t.code == TAG_EXPORT_ASSETS || t.code == TAG_IMPORT_ASSETS || t.code == TAG_IMPORT_ASSETS2 ) {
			size_t at = 0;
			if ( t.code != TAG_EXPORT_ASSETS ) {
				while ( at < t.body.size() && t.body[at] ) {
					at++;
				}
				at += t.code == TAG_IMPORT_ASSETS2 ? 3 : 1;
			}
			const uint16_t count = U16( t.body, at );
			at += 2;
			for ( uint16_t i = 0; i < count && at + 2 <= t.body.size(); i++ ) {
				const uint16_t id = U16( t.body, at );
				at += 2;
				std::string name;
				while ( at < t.body.size() && t.body[at] ) {
					name += static_cast<char>( t.body[at++] );
				}
				at++;
				m.last = std::max( m.last, id );
				if ( t.code == TAG_EXPORT_ASSETS ) {
					m.exports[name] = id;
				} else {
					m.imports[id] = name;
				}
			}
		}
	}
	return true;
}

/* The movie with tags inserted before and replacing some of its own. */
void WriteMovie( const uint8_t *data, const Movie &m, const std::map<size_t, std::vector<Tag>> &before,
	const std::map<size_t, Tag> &replaced, std::vector<uint8_t> &out ) {
	out.assign( data, data + m.start );
	for ( size_t i = 0; i < m.tags.size(); i++ ) {
		const auto b = before.find( i );
		if ( b != before.end() ) {
			for ( const Tag &t : b->second ) {
				WriteTag( out, t );
			}
		}
		const auto r = replaced.find( i );
		WriteTag( out, r != replaced.end() ? r->second : m.tags[i] );
	}
	const uint32_t length = static_cast<uint32_t>( out.size() );
	for ( int k = 0; k < 4; k++ ) {
		out[4 + k] = static_cast<uint8_t>( length >> ( 8 * k ) );
	}
}

bool IsPadLabel( const std::string &s ) {
	static const char *const labels[] = { "A", "B", "X", "Y", "RT", "LT", "RB", "LB" };
	for ( const char *l : labels ) {
		if ( s == l ) {
			return true;
		}
	}
	return false;
}

/* An edit text's initial text, "" if none. */
std::string InitialText( const std::vector<uint8_t> &b ) {
	BitReader r( b, 2 );
	ReadRect( r );
	size_t at = r.Align();
	if ( at + 2 > b.size() ) {
		return std::string();
	}
	const uint8_t f1 = b[at], f2 = b[at + 1];
	at += 2;
	if ( f1 & 0x01 ) {
		at += 4;
		if ( f2 & 0x80 ) {
			while ( at < b.size() && b[at] ) {
				at++;
			}
			at++;
		}
	}
	at += ( f1 & 0x04 ) ? 4 : 0;
	at += ( f1 & 0x02 ) ? 2 : 0;
	at += ( f2 & 0x20 ) ? 9 : 0;
	while ( at < b.size() && b[at] ) {
		at++;	// variable name
	}
	at++;
	std::string text;
	if ( f1 & 0x80 ) {
		while ( at < b.size() && b[at] ) {
			text += static_cast<char>( b[at++] );
		}
	}
	return text;
}

/*
 * Retail art drawn with a prompt: hud.gfx's respawn prompt is a one-frame
 * clip holding the prompt clip and, unnamed beside it, its own green disc
 * and "A" (which retail's RT pill mostly covers). Each such piece moves
 * into a clip of its own at its depth, named fnqaaUnder0.., which the
 * prompt's script hides while another glyph shows. Only one-frame clips
 * with exactly one prompt clip and a pad letter among the rest qualify.
 */
bool PatchUnderlays( const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string *why ) {
	Movie m;
	if ( !ReadMovie( data, size, m, why ) ) {
		return false;
	}
	std::set<uint16_t> prompts;
	for ( const auto &i : m.imports ) {
		if ( i.second == "buttonHelp" || i.second == "buttonHelp_right" ) {
			prompts.insert( i.first );
		}
	}
	if ( prompts.empty() ) {
		*why = "no prompt clips";
		return false;
	}
	IdSource ids( m.last );
	std::map<size_t, std::vector<Tag>> before;
	std::map<size_t, Tag> replaced;
	for ( size_t i = 0; i < m.tags.size(); i++ ) {
		const Tag &t = m.tags[i];
		if ( t.code != TAG_DEFINE_SPRITE || t.body.size() < 4 || U16( t.body, 2 ) != 1 ) {
			continue;
		}
		std::vector<Tag> inner;
		if ( !ParseTags( t.body.data() + 4, t.body.size() - 4, inner ) ) {
			continue;
		}
		int promptCount = 0;
		uint16_t promptChar = 0;
		bool plain = true, haveDisc = false;
		std::string letter;
		Rect disc;
		std::vector<size_t> art;
		for ( size_t k = 0; k < inner.size(); k++ ) {
			const Tag &c = inner[k];
			if ( !IsPlacementTag( c.code ) ) {
				continue;
			}
			Placement pl;
			if ( c.code != TAG_PLACE_OBJECT2 || !ReadPlacement( c, pl ) || !pl.hasChar || pl.move ) {
				plain = false;
				break;
			}
			if ( prompts.count( pl.character ) ) {
				promptCount++;
				promptChar = pl.character;
				continue;
			}
			if ( !pl.name.empty() ) {
				plain = false;
				break;
			}
			const auto ch = m.chars.find( pl.character );
			if ( ch != m.chars.end() && ch->second.code == TAG_DEFINE_EDIT_TEXT && IsPadLabel( InitialText( *ch->second.body ) ) ) {
				letter = InitialText( *ch->second.body );
			} else if ( ch != m.chars.end() && IsShapeTag( ch->second.code ) && !haveDisc ) {
				disc = Transformed( ShapeBounds( *ch->second.body ), pl.matrix );
				haveDisc = true;
			}
			art.push_back( k );
		}
		if ( !plain || promptCount != 1 || letter.empty() || !haveDisc || art.size() > 4 ) {
			continue;
		}
		std::vector<Tag> rewritten;
		int n = 0;
		for ( size_t k = 0; k < inner.size(); k++ ) {
			if ( inner[k].code == TAG_SHOW_FRAME || inner[k].code == TAG_END ) {
				continue;	// the one frame ends after the additions below
			}
			if ( std::find( art.begin(), art.end(), k ) == art.end() ) {
				rewritten.push_back( inner[k] );
				continue;
			}
			Tag piece = inner[k];			// the same placement at depth 1 of its own clip
			const uint16_t depth = U16( piece.body, 1 );
			piece.body[1] = 1;
			piece.body[2] = 0;
			const uint16_t id = ids();
			before[i].push_back( Sprite( id, 1, { piece, Simple( TAG_SHOW_FRAME ) } ) );
			rewritten.push_back( PlaceObject2( depth, id, nullptr, "fnqaaUnder" + std::to_string( n++ ) ) );
		}
		// a second prompt over the art, for its button, with no caption: it
		// shows the pad's own glyph there (the prompts' script decides when)
		const double scale = ( disc.x1 - disc.x0 ) / ( PROMPT_DISC.x1 - PROMPT_DISC.x0 );
		const Matrix over = Translate( disc.x1 - PROMPT_DISC.x1 * scale, disc.y0 - PROMPT_DISC.y0 * scale, scale, scale );
		rewritten.push_back( PlaceObject2( 100, promptChar, &over, "fnqaaUnderA" ) );
		std::string label = letter;
		for ( char &ch : label ) {
			ch = static_cast<char>( std::tolower( static_cast<unsigned char>( ch ) ) );
		}
		Assembler a;
		a.Push( { Str( label ), Num( 1 ) } );
		a.Variable( "this" );
		a.Get( "fnqaaUnderA" );
		a.Push( { Str( "gotoAndStop" ) } );
		a.Op( ACT_CALL_METHOD );
		a.Op( ACT_POP );
		a.Variable( "this" );
		a.Get( "fnqaaUnderA" );
		a.Get( "text" );
		a.Push( { Str( "text" ), Str( "" ) } );
		a.Op( ACT_SET_MEMBER );
		rewritten.push_back( DoAction( a ) );
		rewritten.push_back( Simple( TAG_SHOW_FRAME ) );
		replaced[i] = Sprite( U16( t.body, 0 ), 1, rewritten );
	}
	if ( replaced.empty() ) {
		*why = "no retail art beside a prompt";
		return false;
	}
	if ( ids.Exhausted() ) {
		*why = "no character ids left";
		return false;
	}
	WriteMovie( data, m, before, replaced, out );
	return true;
}

}	// namespace

bool IsLibraryMovie( const char *qpath ) {
	return EndsWithPath( qpath, "ui/library.gfx", false );
}

bool IsFrontEndMovie( const char *qpath ) {
	const size_t n = std::strlen( qpath );
	return n > 4 && EndsWithPath( qpath, ".gfx", true ) &&
		( !std::strncmp( qpath, "ui/", 3 ) || !std::strncmp( qpath, "ui\\", 3 ) || std::strstr( qpath, "/ui/" ) );
}

bool PatchMovie( const char *qpath, const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string *why ) {
	std::string scratch;
	if ( !why ) {
		why = &scratch;
	}
	return IsLibraryMovie( qpath ) ? PatchLibrary( data, size, out, why ) : PatchUnderlays( data, size, out, why );
}

bool PatchLibrary( const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string *why ) {
	std::string scratch;
	if ( !why ) {
		why = &scratch;
	}
	Movie m;
	if ( !ReadMovie( data, size, m, why ) ) {
		return false;
	}
	std::vector<Prompt> prompts;
	for ( const char *name : { "buttonHelp_right", "buttonHelp" } ) {
		const auto e = m.exports.find( name );
		if ( e == m.exports.end() ) {
			continue;
		}
		for ( size_t i = 0; i < m.tags.size(); i++ ) {
			if ( m.tags[i].code == TAG_DEFINE_SPRITE && U16( m.tags[i].body, 0 ) == e->second ) {
				Prompt p;
				if ( !ReadPrompt( m.tags, i, m.chars, p, why ) ) {
					return false;
				}
				prompts.push_back( std::move( p ) );
				break;
			}
		}
	}
	if ( prompts.empty() ) {
		*why = "no prompt clips";
		return false;
	}
	std::sort( prompts.begin(), prompts.end(), []( const Prompt &x, const Prompt &y ) { return x.index < y.index; } );

	IdSource ids( m.last );
	std::vector<Tag> glyphDefs;
	uint16_t glyphsId = 0;
	if ( !BuildGlyphs( prompts.front(), m.chars, ids, glyphDefs, glyphsId ) ) {
		*why = "the prompt clips' glyphs are not as expected";
		return false;
	}
	std::map<size_t, std::vector<Tag>> before;	// tag index -> tags inserted before it
	std::map<size_t, Tag> replaced;
	before[prompts.front().index] = glyphDefs;
	for ( const Prompt &p : prompts ) {
		Tag padSprite, prompt;
		RewritePrompt( p, ids(), glyphsId, m.chars, padSprite, prompt );
		before[p.index].push_back( padSprite );
		replaced[p.index] = prompt;
	}
	if ( ids.Exhausted() ) {
		*why = "no character ids left";
		return false;
	}
	WriteMovie( data, m, before, replaced, out );
	return true;
}

/* ==== descriptors =========================================================== */

void PadDescriptors( const PadStyle &pad, std::string out[BUTTON_COUNT] ) {
	for ( int i = 0; i < BUTTON_COUNT; i++ ) {
		out[i].clear();
	}
	const std::string &type = pad.type;
	const bool playstation = type.compare( 0, 2, "ps" ) == 0;
	const bool nintendo = type.find( "switch" ) != std::string::npos || type.find( "joycon" ) != std::string::npos;
	const int faceButtons[4] = { A, B, X, Y };
	const bool retailFaces = std::strncmp( pad.faces, "ABXY", 4 ) == 0;
	for ( int i = 0; i < 4; i++ ) {
		switch ( pad.faces[i] ) {
		case 'C': out[faceButtons[i]] = "cross"; break;
		case 'O': out[faceButtons[i]] = "circle"; break;
		case 'S': out[faceButtons[i]] = "square"; break;
		case 'T': out[faceButtons[i]] = "triangle"; break;
		case 'A': case 'B': case 'X': case 'Y':
			if ( !retailFaces || nintendo ) {
				out[faceButtons[i]] = std::string( "disc:" ) + pad.faces[i];
			}
			break;
		default:
			break;
		}
	}
	if ( playstation ) {
		out[LB] = "lb:L1";
		out[RB] = "rb:R1";
		out[LT] = "lt:L2";
		out[RT] = "rt:R2";
		out[BACK] = type == "ps5" ? "key:Create" : type == "ps4" ? "key:Share" : "key:Select";
		out[START] = type == "ps3" ? "key:Start" : "key:Options";
	} else if ( nintendo ) {
		out[LB] = "lb:L";
		out[RB] = "rb:R";
		out[LT] = "lt:ZL";
		out[RT] = "rt:ZR";
		out[BACK] = "key:-";
		out[START] = "key:+";
	}
}

std::string KeyCapLabel( const char *keyName ) {
	struct Name {
		const char *key, *label;
	};
	static const Name names[] = {
		{ "TAB", "Tab" }, { "ENTER", "Enter" }, { "ESCAPE", "Esc" }, { "SPACE", "Space" }, { "BACKSPACE", "Backspace" },
		{ "CAPSLOCK", "Caps Lock" }, { "PAUSE", "Pause" }, { "UPARROW", "Up" }, { "DOWNARROW", "Down" },
		{ "LEFTARROW", "Left" }, { "RIGHTARROW", "Right" }, { "ALT", "Alt" }, { "CTRL", "Ctrl" }, { "SHIFT", "Shift" },
		{ "INS", "Ins" }, { "DEL", "Del" }, { "PGDN", "Page Down" }, { "PGUP", "Page Up" }, { "HOME", "Home" },
		{ "END", "End" }, { "KP_HOME", "Num 7" }, { "KP_UPARROW", "Num 8" }, { "KP_PGUP", "Num 9" },
		{ "KP_LEFTARROW", "Num 4" }, { "KP_5", "Num 5" }, { "KP_RIGHTARROW", "Num 6" }, { "KP_END", "Num 1" },
		{ "KP_DOWNARROW", "Num 2" }, { "KP_PGDN", "Num 3" }, { "KP_ENTER", "Num Enter" }, { "KP_INS", "Num 0" },
		{ "KP_DEL", "Num ." }, { "KP_SLASH", "Num /" }, { "KP_MINUS", "Num -" }, { "KP_PLUS", "Num +" },
		{ "KP_NUMLOCK", "Num Lock" }, { "KP_STAR", "Num *" }, { "KP_EQUALS", "Num =" }, { "MOUSE1", "Mouse 1" },
		{ "MOUSE2", "Mouse 2" }, { "MOUSE3", "Mouse 3" }, { "MOUSE4", "Mouse 4" }, { "MOUSE5", "Mouse 5" },
		{ "MWHEELUP", "Wheel Up" }, { "MWHEELDOWN", "Wheel Down" }, { "SEMICOLON", ";" }, { "COMMAND", "Cmd" },
		{ "SUPER", "Win" }, { "MENU", "Menu" }, { "PRINT", "Print" }, { "SCROLLOCK", "Scroll Lock" },
	};
	if ( !keyName || !*keyName ) {
		return std::string();
	}
	for ( const Name &n : names ) {
		if ( !std::strcmp( keyName, n.key ) ) {
			return n.label;
		}
	}
	std::string s = keyName;
	if ( s.size() == 1 ) {
		s[0] = static_cast<char>( std::toupper( static_cast<unsigned char>( s[0] ) ) );
		return s;
	}
	// F1 .. F15 and anything else: as the engine names it, capitalised
	for ( size_t i = 1; i < s.size(); i++ ) {
		if ( s[i - 1] != '_' && std::isalpha( static_cast<unsigned char>( s[i] ) ) ) {
			s[i] = static_cast<char>( std::tolower( static_cast<unsigned char>( s[i] ) ) );
		} else if ( s[i] == '_' ) {
			s[i] = ' ';
		}
	}
	return s;
}

std::string KeyDescriptor( const char *keyName ) {
	if ( !keyName || !*keyName ) {
		return std::string();
	}
	if ( !std::strcmp( keyName, "MOUSE1" ) ) {
		return "mouse1";
	}
	if ( !std::strcmp( keyName, "MOUSE2" ) ) {
		return "mouse2";
	}
	if ( !std::strcmp( keyName, "MOUSE3" ) ) {
		return "mouse3";
	}
	return "key:" + KeyCapLabel( keyName );
}

}
