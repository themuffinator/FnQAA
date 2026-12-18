/*
===========================================================================
FnQAA: PowerPC static analysis, subset selection, source subsetting and
module glue generation for fnqaa-setup.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_ppc_analyse.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace qaa_setup {

namespace {

struct HelperPattern {
	const char *name;
	uint8_t bytes[8];
	size_t patLen;
	uint32_t size;
};

constexpr HelperPattern kHelpers[] = {
	{ "restgprlr_14", { 0xe9, 0xc1, 0xff, 0x68 }, 4, 18 * 4 + 12 },
	{ "savegprlr_14", { 0xf9, 0xc1, 0xff, 0x68 }, 4, 18 * 4 + 8 },
	{ "restfpr_14",   { 0xc9, 0xcc, 0xff, 0x70 }, 4, 18 * 4 + 4 },
	{ "savefpr_14",   { 0xd9, 0xcc, 0xff, 0x70 }, 4, 18 * 4 + 4 },
	{ "restvmx_14",   { 0x39, 0x60, 0xfe, 0xe0, 0x7d, 0xcb, 0x60, 0xce }, 8, 18 * 8 + 4 },
	{ "savevmx_14",   { 0x39, 0x60, 0xfe, 0xe0, 0x7d, 0xcb, 0x61, 0xce }, 8, 18 * 8 + 4 },
	{ "restvmx_64",   { 0x39, 0x60, 0xfc, 0x00, 0x10, 0x0b, 0x60, 0xcb }, 8, 64 * 8 + 4 },
	{ "savevmx_64",   { 0x39, 0x60, 0xfc, 0x00, 0x10, 0x0b, 0x61, 0xcb }, 8, 64 * 8 + 4 },
};

std::string Hex8( uint32_t v ) {
	char buf[16];
	std::snprintf( buf, sizeof( buf ), "%08X", v );
	return buf;
}

std::string Hex3( uint32_t v ) {
	char buf[16];
	std::snprintf( buf, sizeof( buf ), "%03X", v );
	return buf;
}

std::string HexMin( uint32_t v ) {
	char buf[16];
	std::snprintf( buf, sizeof( buf ), "%X", v );
	return buf;
}

std::string CStringLiteral( const std::string &s ) {
	std::string out = "\"";
	for ( char c : s ) {
		if ( c == '\\' ) {
			out += "\\\\";
		} else if ( c == '"' ) {
			out += "\\\"";
		} else {
			out += c;
		}
	}
	out += '"';
	return out;
}

bool WriteBytesIfChanged( const std::filesystem::path &path, const void *data, size_t size, std::string &error ) {
	{
		std::ifstream in( path, std::ios::binary | std::ios::ate );
		if ( in && static_cast<size_t>( in.tellg() ) == size ) {
			std::vector<uint8_t> existing( size );
			in.seekg( 0, std::ios::beg );
			if ( size == 0 || in.read( reinterpret_cast<char *>( existing.data() ), static_cast<std::streamsize>( size ) ) ) {
				if ( size == 0 || std::memcmp( existing.data(), data, size ) == 0 ) {
					return true;
				}
			}
		}
	}
	std::ofstream out( path, std::ios::binary | std::ios::trunc );
	if ( !out ) {
		error = "could not write file: " + path.u8string();
		return false;
	}
	if ( size > 0 ) {
		out.write( reinterpret_cast<const char *>( data ), static_cast<std::streamsize>( size ) );
	}
	if ( !out ) {
		error = "failed writing file: " + path.u8string();
		return false;
	}
	return true;
}

bool WriteTextIfChanged( const std::filesystem::path &path, const std::string &text, std::string &error ) {
	return WriteBytesIfChanged( path, text.data(), text.size(), error );
}

bool WriteByteIncIfChanged( const std::filesystem::path &path, const uint8_t *data, size_t size, std::string &error ) {
	std::string text;
	text.reserve( size * 4 + size / 32 + 4 );
	char num[8];
	for ( size_t i = 0; i < size; i += 32 ) {
		size_t end = std::min( size, i + 32 );
		for ( size_t j = i; j < end; j++ ) {
			if ( j > i ) {
				text += ',';
			}
			int n = std::snprintf( num, sizeof( num ), "%u", static_cast<unsigned>( data[j] ) );
			text.append( num, static_cast<size_t>( n ) );
		}
		text += ",\n";
	}
	return WriteTextIfChanged( path, text, error );
}

bool IsIdentChar( char c ) {
	return std::isalnum( static_cast<unsigned char>( c ) ) || c == '_';
}

bool IsUpperHex( char c ) {
	return ( c >= '0' && c <= '9' ) || ( c >= 'A' && c <= 'F' );
}

} // namespace

/* ---- ModuleAnalysis --------------------------------------------------- */

ModuleAnalysis::ModuleAnalysis( const ModuleImage &img,
	std::unordered_map<uint32_t, SwitchOverride> switchOverrides,
	std::vector<uint32_t> extraFunctions )
	: img_( img )
	, switchOverrides_( std::move( switchOverrides ) )
	, extraFunctions_( std::move( extraFunctions ) ) {}

void ModuleAnalysis::Run() {
	FindHelpers();
	FindFixedRegions();
	FindSwitches();
	FindReferences();
	Partition( {} );
	FixBranches();
	Check();
	RunSehDispatch();
}

void ModuleAnalysis::FindHelpers() {
	helpers.clear();
	for ( const HelperPattern &hp : kHelpers ) {
		std::vector<uint32_t> hits;
		for ( const PeSection &s : img_.codeSections ) {
			if ( s.va < img_.base ) {
				continue;
			}
			size_t lo = static_cast<size_t>( s.va - img_.base );
			size_t hi = std::min( img_.data.size(), lo + static_cast<size_t>( s.vsize ) );
			if ( lo >= hi || hi - lo < hp.patLen ) {
				continue;
			}
			for ( size_t i = lo; i + hp.patLen <= hi; i++ ) {
				if ( std::memcmp( img_.data.data() + i, hp.bytes, hp.patLen ) == 0 ) {
					if ( ( i % 4 ) == 0 ) {
						hits.push_back( img_.base + static_cast<uint32_t>( i ) );
					}
				}
			}
		}
		if ( hits.size() == 1 ) {
			helpers[hp.name] = std::make_pair( hits[0], hp.size );
		} else if ( hits.size() > 1 ) {
			std::string msg = std::string( "helper " ) + hp.name + " matches " + std::to_string( hits.size() ) + " times: ";
			for ( size_t i = 0; i < hits.size(); i++ ) {
				if ( i > 0 ) {
					msg += ", ";
				}
				msg += Hex8( hits[i] );
			}
			problems.push_back( std::move( msg ) );
		} else {
			notes.push_back( std::string( "helper " ) + hp.name + " not present" );
		}
	}
}

void ModuleAnalysis::FindFixedRegions() {
	thunks.clear();
	fixed.clear();
	seh.clear();
	exportWord.reset();

	for ( const ModuleImport &imp : img_.imports ) {
		if ( imp.thunk != 0 ) {
			thunks[imp.thunk] = &imp;
		}
	}
	sehHandler = img_.ThunkOf( "__C_specific_handler" );

	for ( const auto &kv : thunks ) {
		fixed.push_back( { kv.first, 16, "thunk" } );
	}
	for ( const auto &kv : helpers ) {
		fixed.push_back( { kv.second.first, kv.second.second, "helper" } );
	}
	for ( const PdataEntry &pd : img_.pdata ) {
		if ( sehHandler != 0 && img_.U32( pd.begin - 8 ) == sehHandler ) {
			uint32_t scope = img_.U32( pd.begin - 4 );
			uint32_t n = std::min<uint32_t>( img_.U32( scope ), 64u );
			SehFunctionRecord rec;
			rec.function = pd.begin;
			rec.scopeTable = scope;
			rec.scopes.reserve( n );
			for ( uint32_t i = 0; i < n; i++ ) {
				uint32_t base = scope + 4 + 16 * i;
				rec.scopes.push_back( {
					img_.U32( base ),
					img_.U32( base + 4 ),
					img_.U32( base + 8 ),
					img_.U32( base + 12 ),
				} );
			}
			seh.push_back( std::move( rec ) );
			fixed.push_back( { pd.begin - 8, 8, "seh" } );
		}
	}
	if ( img_.exportTable && img_.InCode( img_.exportTable->first ) ) {
		fixed.push_back( { img_.exportTable->first, img_.exportTable->second, "exports" } );
		exportWord = img_.U32( img_.exportTable->first );
	}

	std::sort( fixed.begin(), fixed.end(), []( const FixedRegion &a, const FixedRegion &b ) {
		if ( a.start != b.start ) {
			return a.start < b.start;
		}
		if ( a.size != b.size ) {
			return a.size < b.size;
		}
		return a.kind < b.kind;
	} );
}

bool ModuleAnalysis::LooksLikeTableJump( uint32_t a ) const {
	std::optional<uint32_t> src;
	uint32_t k = 1;
	for ( k = 1; k < 5; k++ ) {
		uint32_t w = img_.U32( a - 4 * k );
		if ( ppc::IsMtctr( w ) ) {
			src = ppc::Rt( w );
			break;
		}
	}
	if ( !src ) {
		return false;
	}
	uint32_t wantMask = 1u << *src;
	for ( uint32_t j = k + 1; j < k + 12; j++ ) {
		uint32_t w = img_.U32( a - 4 * j );
		uint32_t op = ppc::Opcd( w );
		uint32_t rtBit = 1u << ppc::Rt( w );
		if ( op == 31u ) {
			uint32_t xo = ppc::Xo10( w );
			if ( ( xo == 23u || xo == 279u || xo == 87u || xo == 343u ) && ( wantMask & rtBit ) ) {
				return true;
			}
			if ( xo == 266u && ( wantMask & rtBit ) ) {
				wantMask |= ( 1u << ppc::Ra( w ) ) | ( 1u << ppc::Rb( w ) );
			}
		} else if ( ( op == 32u || op == 34u || op == 40u || op == 42u ) && ( wantMask & rtBit ) ) {
			return false;
		}
		if ( ppc::IsTerminator( w ) ) {
			return false;
		}
	}
	return false;
}

std::optional<uint32_t> ModuleAnalysis::Load( uint32_t op, uint32_t ea ) const {
	uint32_t sz = ( op == 32u ) ? 4u : ( ( op == 40u || op == 42u ) ? 2u : 1u );
	if ( !img_.Stored( ea, sz ) ) {
		return std::nullopt;
	}
	if ( op == 32u ) {
		return img_.U32( ea );
	}
	if ( op == 34u ) {
		return static_cast<uint32_t>( img_.U8( ea ) );
	}
	if ( op == 40u ) {
		return static_cast<uint32_t>( img_.U16( ea ) );
	}
	return static_cast<uint32_t>( ppc::Sext( img_.U16( ea ), 16 ) );
}

std::optional<uint32_t> ModuleAnalysis::Emulate( uint32_t start, uint32_t end,
	std::optional<uint32_t> regs[32], std::optional<uint32_t> skip ) const {
	std::optional<uint32_t> ctr;
	for ( uint32_t a = start; a < end; a += 4 ) {
		if ( skip && a == *skip ) {
			continue;
		}
		uint32_t w = img_.U32( a );
		uint32_t op = ppc::Opcd( w );
		uint32_t d = ppc::Rt( w );
		uint32_t s = ppc::Ra( w );
		uint32_t b = ppc::Rb( w );

		if ( op == 14u || op == 15u ) {
			uint32_t imm = static_cast<uint32_t>( ppc::Simm( w ) ) << ( op == 15u ? 16 : 0 );
			std::optional<uint32_t> base = ( s == 0 ) ? std::optional<uint32_t>( 0u ) : regs[s];
			regs[d] = base ? std::optional<uint32_t>( *base + imm ) : std::nullopt;
		} else if ( op == 24u || op == 25u ) {
			std::optional<uint32_t> v = regs[d];
			uint32_t imm = ppc::Uimm( w ) << ( op == 25u ? 16 : 0 );
			regs[s] = v ? std::optional<uint32_t>( *v | imm ) : std::nullopt;
		} else if ( op == 21u ) {
			std::optional<uint32_t> v = regs[d];
			unsigned sh = ( w >> 11 ) & 31u;
			unsigned mb = ( w >> 6 ) & 31u;
			unsigned me = ( w >> 1 ) & 31u;
			regs[s] = v ? std::optional<uint32_t>( ppc::Rotl32( *v, sh ) & ppc::Mask32( mb, me ) ) : std::nullopt;
		} else if ( op == 32u || op == 34u || op == 40u || op == 42u ) {
			std::optional<uint32_t> base = ( s == 0 ) ? std::optional<uint32_t>( 0u ) : regs[s];
			if ( !base ) {
				regs[d] = std::nullopt;
			} else {
				uint32_t ea = *base + static_cast<uint32_t>( ppc::Simm( w ) );
				regs[d] = Load( op, ea );
			}
		} else if ( op == 31u ) {
			uint32_t xo = ppc::Xo10( w );
			if ( xo == 467u ) {
				if ( ppc::IsMtctr( w ) ) {
					ctr = regs[d];
				}
			} else if ( xo == 266u ) {
				regs[d] = ( regs[s] && regs[b] ) ? std::optional<uint32_t>( *regs[s] + *regs[b] ) : std::nullopt;
			} else if ( xo == 40u ) {
				regs[d] = ( regs[s] && regs[b] ) ? std::optional<uint32_t>( *regs[b] - *regs[s] ) : std::nullopt;
			} else if ( xo == 444u ) {
				regs[s] = ( regs[d] && regs[b] ) ? std::optional<uint32_t>( *regs[d] | *regs[b] ) : std::nullopt;
			} else if ( xo == 23u || xo == 87u || xo == 279u || xo == 343u ) {
				std::optional<uint32_t> x = ( s == 0 ) ? std::optional<uint32_t>( 0u ) : regs[s];
				std::optional<uint32_t> y = regs[b];
				if ( !x || !y ) {
					regs[d] = std::nullopt;
				} else {
					uint32_t lop = ( xo == 23u ) ? 32u : ( xo == 87u ) ? 34u : ( xo == 279u ) ? 40u : 42u;
					regs[d] = Load( lop, *x + *y );
				}
			} else if ( xo == 954u || xo == 922u ) {
				std::optional<uint32_t> v = regs[d];
				regs[s] = v ? std::optional<uint32_t>( static_cast<uint32_t>( ppc::Sext( *v, xo == 954u ? 8 : 16 ) ) ) : std::nullopt;
			} else {
				regs[d] = std::nullopt;
				regs[s] = std::nullopt;
			}
		} else if ( ppc::IsB( w ) || ppc::IsBc( w ) || op == 19u ) {
			return std::nullopt;
		} else if ( op == 48u || op == 50u || op == 59u || op == 63u || op == 4u ) {
			/* FP / VMX write no GPR */
		} else if ( op == 49u || op == 51u ) {
			regs[s] = std::nullopt;
		} else {
			if ( op != 36u && op != 37u && op != 38u && op != 39u && op != 44u && op != 45u &&
				op != 52u && op != 53u && op != 54u && op != 55u && op != 62u && op != 10u && op != 11u ) {
				regs[d] = std::nullopt;
				regs[s] = std::nullopt;
			}
		}
	}
	return ctr;
}

bool ModuleAnalysis::DecodeSwitchOverride( uint32_t bctr, const SwitchOverride &ov, SwitchTable &out, std::string &err ) const {
	out = {};
	out.base = bctr;
	out.cmp = ov.start;
	out.reg = ov.indexReg;
	out.defaultTarget = bctr + 4;
	out.labels.reserve( ov.count );
	for ( uint32_t i = 0; i < ov.count; i++ ) {
		std::optional<uint32_t> regs[32];
		regs[ov.indexReg] = i;
		auto ctr = Emulate( ov.start, bctr, regs );
		if ( !ctr || !img_.InCode( *ctr ) || ( *ctr & 3u ) != 0 ) {
			err = "override: case " + std::to_string( i ) + " is not computable";
			return false;
		}
		out.labels.push_back( *ctr );
	}
	return true;
}

bool ModuleAnalysis::DecodeSwitch( uint32_t bctr, SwitchTable &out, std::string &err ) const {
	auto ovIt = switchOverrides_.find( bctr );
	if ( ovIt != switchOverrides_.end() ) {
		return DecodeSwitchOverride( bctr, ovIt->second, out, err );
	}

	bool foundMt = false;
	for ( uint32_t k = 1; k < 5; k++ ) {
		if ( ppc::IsMtctr( img_.U32( bctr - 4 * k ) ) ) {
			foundMt = true;
			break;
		}
	}
	if ( !foundMt ) {
		err = "no mtctr before it";
		return false;
	}

	std::optional<uint32_t> br;
	for ( uint32_t k = 1; k < 24; k++ ) {
		uint32_t a = bctr - 4 * k;
		uint32_t w = img_.U32( a );
		if ( ppc::IsB( w ) || ppc::IsBclr( w ) || ppc::IsBcctr( w ) ) {
			err = "a branch at " + Hex8( a ) + " precedes the bounds check";
			return false;
		}
		if ( ppc::IsBc( w ) && !ppc::Lk( w ) ) {
			br = a;
			break;
		}
	}
	if ( !br ) {
		err = "no bounds check";
		return false;
	}

	uint32_t bw = img_.U32( *br );
	uint32_t bo = ppc::BcBo( bw );
	uint32_t bi = ppc::BcBi( bw );
	uint32_t crf = bi >> 2;
	uint32_t bit = bi & 3u;
	bool inclusive = false;
	if ( ( bo & 0x1Cu ) == 0x0Cu && bit == 1u ) {
		inclusive = true;
	} else if ( ( bo & 0x1Cu ) == 0x04u && bit == 0u ) {
		inclusive = false;
	} else {
		err = "bounds branch at " + Hex8( *br ) + " is not bgt/bge";
		return false;
	}
	uint32_t defaultTarget = ppc::BcTarget( bw, *br );

	std::optional<uint32_t> cmp;
	for ( uint32_t k = 1; k < 9; k++ ) {
		uint32_t a = *br - 4 * k;
		uint32_t cw = img_.U32( a );
		if ( ppc::IsCmplwi( cw ) && ppc::CmpCrf( cw ) == crf ) {
			cmp = a;
			break;
		}
		if ( ppc::IsB( cw ) || ppc::IsBc( cw ) || ppc::IsBclr( cw ) || ppc::IsBcctr( cw ) ) {
			break;
		}
	}
	if ( !cmp ) {
		err = "no cmplwi for the bounds branch at " + Hex8( *br );
		return false;
	}

	uint32_t cw = img_.U32( *cmp );
	uint32_t indexReg = ppc::Ra( cw );
	uint32_t bound = ppc::Uimm( cw );
	uint32_t count = inclusive ? ( bound + 1u ) : bound;
	if ( count == 0 || count > 4096u ) {
		err = "implausible case count " + std::to_string( count );
		return false;
	}

	std::optional<std::pair<uint32_t, int32_t>> seed;
	for ( uint32_t k = 1; k < 9; k++ ) {
		uint32_t a = *cmp - 4 * k;
		uint32_t pw = img_.U32( a );
		uint32_t op = ppc::Opcd( pw );
		if ( ppc::IsB( pw ) || ppc::IsBc( pw ) || op == 19u ) {
			break;
		}
		if ( op == 14u && ppc::Rt( pw ) == indexReg && ppc::Ra( pw ) != 0 && ppc::Ra( pw ) != indexReg ) {
			seed = std::make_pair( ppc::Ra( pw ), ppc::Simm( pw ) );
			break;
		}
		if ( ( ppc::Rt( pw ) == indexReg || ppc::Ra( pw ) == indexReg ) &&
			op != 36u && op != 37u && op != 38u && op != 39u && op != 44u && op != 45u && op != 10u && op != 11u ) {
			break;
		}
	}

	out = {};
	out.base = bctr;
	out.cmp = *cmp;
	out.reg = indexReg;
	out.defaultTarget = defaultTarget;
	out.labels.reserve( count );

	for ( uint32_t i = 0; i < count; i++ ) {
		std::optional<uint32_t> regs[32];
		regs[indexReg] = i;
		if ( seed ) {
			regs[seed->first] = i - static_cast<uint32_t>( seed->second );
		}
		auto ctr = Emulate( *cmp + 4, bctr, regs, *br );
		if ( !ctr ) {
			err = "dispatch target is not computable";
			return false;
		}
		if ( !regs[indexReg] || *regs[indexReg] != i ) {
			err = "index register r" + std::to_string( indexReg ) + " is overwritten";
			return false;
		}
		if ( !img_.InCode( *ctr ) || ( *ctr & 3u ) != 0 ) {
			err = "case " + std::to_string( i ) + " lands outside code at " + Hex8( *ctr );
			return false;
		}
		out.labels.push_back( *ctr );
	}
	return true;
}

void ModuleAnalysis::FindSwitches() {
	switches.clear();
	indirectJumps.clear();
	dispatch.clear();

	for ( const PeSection &s : img_.codeSections ) {
		for ( uint32_t a = s.va; a + 4 <= s.va + s.vsize; a += 4 ) {
			if ( img_.U32( a ) != ppc::kBctr ) {
				continue;
			}
			bool inThunk = false;
			for ( const auto &kv : thunks ) {
				if ( a >= kv.first && a < kv.first + 16 ) {
					inThunk = true;
					break;
				}
			}
			if ( inThunk ) {
				continue;
			}
			SwitchTable sw;
			std::string err;
			if ( !DecodeSwitch( a, sw, err ) ) {
				if ( LooksLikeTableJump( a ) ) {
					problems.push_back( "bctr at " + Hex8( a ) + " looks like a jump table but " + err );
				} else {
					indirectJumps.push_back( a );
				}
				continue;
			}
			for ( uint32_t x = sw.cmp; x <= a; x += 4 ) {
				dispatch.insert( x );
			}
			switches[a] = std::move( sw );
		}
	}
}

void ModuleAnalysis::FindReferences() {
	std::unordered_set<uint32_t> blTargets;
	std::unordered_set<uint32_t> codeRefs;
	std::unordered_set<uint32_t> dataRefs;
	std::unordered_set<uint32_t> labels;

	for ( const auto &kv : switches ) {
		for ( uint32_t t : kv.second.labels ) {
			labels.insert( t );
		}
	}

	struct LisState {
		bool valid = false;
		uint32_t addr = 0;
		uint32_t hi = 0;
	};
	LisState lis[32] {};

	for ( const PeSection &s : img_.codeSections ) {
		for ( uint32_t a = s.va; a + 4 <= s.va + s.vsize; a += 4 ) {
			uint32_t w = img_.U32( a );
			if ( ppc::IsB( w ) && ppc::Lk( w ) ) {
				blTargets.insert( ppc::BTarget( w, a ) );
			}
			uint32_t op = ppc::Opcd( w );
			if ( op == 15u && ppc::Ra( w ) == 0 ) {
				lis[ppc::Rt( w )] = { true, a, static_cast<uint32_t>( ppc::Simm( w ) ) << 16 };
			} else if ( op == 14u && lis[ppc::Ra( w )].valid ) {
				const LisState &ls = lis[ppc::Ra( w )];
				if ( a >= ls.addr && a - ls.addr <= 32u && dispatch.find( a ) == dispatch.end() ) {
					uint32_t t = ls.hi + static_cast<uint32_t>( ppc::Simm( w ) );
					if ( img_.InCode( t ) && ( t & 3u ) == 0 ) {
						codeRefs.insert( t );
					}
				}
			}
			if ( ppc::IsTerminator( w ) ) {
				for ( LisState &ls : lis ) {
					ls.valid = false;
				}
			}
		}
	}

	for ( const PeSection &s : img_.sections ) {
		if ( s.IsCode() || s.name == ".pdata" ) {
			continue;
		}
		uint32_t end = s.va + std::min( s.vsize, s.rsize );
		for ( uint32_t a = s.va; a + 4 <= end; a += 4 ) {
			if ( !img_.Stored( a, 4 ) ) {
				break;
			}
			uint32_t v = img_.U32( a );
			if ( img_.InCode( v ) && ( v & 3u ) == 0 ) {
				dataRefs.insert( v );
			}
		}
	}

	refs.clear();
	refs.insert( blTargets.begin(), blTargets.end() );
	refs.insert( codeRefs.begin(), codeRefs.end() );
	refs.insert( dataRefs.begin(), dataRefs.end() );
	for ( const auto &kv : img_.exports ) {
		refs.insert( kv.second );
	}
	if ( img_.entry != 0 ) {
		refs.insert( img_.entry );
	}
	for ( uint32_t l : labels ) {
		refs.erase( l );
	}
}

std::vector<std::pair<uint32_t, uint32_t>> ModuleAnalysis::GapSegments() const {
	std::vector<std::pair<uint32_t, uint32_t>> occ;
	occ.reserve( img_.pdata.size() + fixed.size() );
	for ( const PdataEntry &pd : img_.pdata ) {
		occ.emplace_back( pd.begin, pd.begin + pd.length );
	}
	for ( const FixedRegion &fr : fixed ) {
		occ.emplace_back( fr.start, fr.start + fr.size );
	}
	std::sort( occ.begin(), occ.end() );

	std::vector<std::pair<uint32_t, uint32_t>> segs;
	for ( const PeSection &s : img_.codeSections ) {
		uint32_t cur = s.va;
		uint32_t end = s.va + s.vsize;
		for ( const auto &be : occ ) {
			if ( be.second <= cur || be.first >= end ) {
				continue;
			}
			if ( be.first > cur ) {
				segs.emplace_back( cur, be.first );
			}
			cur = std::max( cur, be.second );
		}
		if ( cur < end ) {
			segs.emplace_back( cur, end );
		}
	}

	std::vector<std::pair<uint32_t, uint32_t>> out;
	for ( auto [a, e] : segs ) {
		while ( a < e && img_.U32( a ) == 0 ) {
			a += 4;
		}
		while ( e > a && img_.U32( e - 4 ) == 0 ) {
			e -= 4;
		}
		if ( a < e ) {
			out.emplace_back( a, e );
		}
	}
	return out;
}

std::vector<std::pair<uint32_t, uint32_t>> ModuleAnalysis::SplitSegment( uint32_t a, uint32_t e,
	const std::unordered_set<uint32_t> &starts ) const {
	std::vector<std::pair<uint32_t, uint32_t>> funcs;
	uint32_t cur = a;
	uint32_t reach = a;
	uint32_t x = a;
	while ( x < e ) {
		uint32_t w = img_.U32( x );
		if ( w == 0 ) {
			if ( x > cur ) {
				funcs.emplace_back( cur, x - cur );
			}
			while ( x < e && img_.U32( x ) == 0 ) {
				x += 4;
			}
			cur = reach = x;
			continue;
		}
		if ( ppc::IsB( w ) && !ppc::Lk( w ) ) {
			uint32_t t = ppc::BTarget( w, x );
			if ( t >= cur && t < e && t > x ) {
				reach = std::max( reach, t );
			}
		} else if ( ppc::IsBc( w ) && !ppc::Lk( w ) ) {
			uint32_t t = ppc::BcTarget( w, x );
			if ( t >= cur && t < e && t > x ) {
				reach = std::max( reach, t );
			}
		}
		auto swIt = switches.find( x );
		if ( swIt != switches.end() ) {
			for ( uint32_t t : swIt->second.labels ) {
				if ( t > x ) {
					reach = std::max( reach, t );
				}
			}
		}
		uint32_t n = x + 4;
		if ( n < e && ( starts.find( n ) != starts.end() || ( ppc::IsTerminator( w ) && n > reach ) ) ) {
			funcs.emplace_back( cur, n - cur );
			cur = reach = n;
		}
		x = n;
	}
	if ( x > cur ) {
		funcs.emplace_back( cur, x - cur );
	}
	return funcs;
}

void ModuleAnalysis::Partition( const std::unordered_set<uint32_t> &extraForced ) {
	forced = extraForced;
	for ( uint32_t a : extraFunctions_ ) {
		forced.insert( a );
	}
	gapFunctions.clear();
	for ( auto [a, e] : GapSegments() ) {
		std::unordered_set<uint32_t> starts;
		for ( uint32_t x : refs ) {
			if ( x >= a && x < e ) {
				starts.insert( x );
			}
		}
		for ( uint32_t x : forced ) {
			if ( x >= a && x < e ) {
				starts.insert( x );
			}
		}
		starts.insert( a );
		auto part = SplitSegment( a, e, starts );
		gapFunctions.insert( gapFunctions.end(), part.begin(), part.end() );
	}
}

std::vector<FuncRecord> ModuleAnalysis::AllFunctions() const {
	std::vector<FuncRecord> fns;
	fns.reserve( img_.pdata.size() + gapFunctions.size() + chunks.size() );
	for ( const PdataEntry &pd : img_.pdata ) {
		fns.push_back( { pd.begin, pd.length, "pdata" } );
	}
	for ( auto [b, n] : gapFunctions ) {
		fns.push_back( { b, n, "gap" } );
	}
	for ( auto [b, n] : chunks ) {
		fns.push_back( { b, n, "chunk" } );
	}
	std::sort( fns.begin(), fns.end(), []( const FuncRecord &a, const FuncRecord &b ) {
		if ( a.begin != b.begin ) {
			return a.begin < b.begin;
		}
		if ( a.size != b.size ) {
			return a.size < b.size;
		}
		return a.kind < b.kind;
	} );
	return fns;
}

std::unordered_set<uint32_t> ModuleAnalysis::SymbolStarts() const {
	std::unordered_set<uint32_t> s;
	for ( const FuncRecord &f : AllFunctions() ) {
		s.insert( f.begin );
	}
	for ( const auto &kv : thunks ) {
		s.insert( kv.first );
	}
	for ( const auto &kv : helpers ) {
		const std::string &name = kv.first;
		uint32_t a = kv.second.first;
		uint32_t n = ( name.size() >= 3 && name.compare( name.size() - 3, 3, "_14" ) == 0 ) ? 18u : 64u;
		uint32_t step = ( name.find( "vmx" ) != std::string::npos ) ? 8u : 4u;
		for ( uint32_t i = 0; i < n; i++ ) {
			s.insert( a + i * step );
		}
	}
	return s;
}

void ModuleAnalysis::FixBranches() {
	std::set<std::pair<uint32_t, uint32_t>> chunkSet;
	for ( const SehFunctionRecord &s : seh ) {
		for ( const SehScopeRecord &sc : s.scopes ) {
			uint32_t h = sc.handler;
			if ( h < 0x10000u ) {
				continue;
			}
			for ( const PdataEntry &pd : img_.pdata ) {
				if ( h >= pd.begin && h < pd.begin + pd.length ) {
					if ( h != pd.begin ) {
						chunkSet.emplace( h, pd.begin + pd.length - h );
					}
					break;
				}
			}
		}
	}
	chunks.assign( chunkSet.begin(), chunkSet.end() );

	for ( int iter = 0; iter < 16; iter++ ) {
		auto starts = SymbolStarts();
		auto fns = AllFunctions();
		std::unordered_set<uint32_t> newGap;
		std::set<std::pair<uint32_t, uint32_t>> newChunks;

		for ( const FuncRecord &fn : fns ) {
			for ( uint32_t x = fn.begin; x < fn.begin + fn.size; x += 4 ) {
				uint32_t w = img_.U32( x );
				std::optional<uint32_t> t;
				if ( ppc::IsB( w ) ) {
					uint32_t bt = ppc::BTarget( w, x );
					if ( !ppc::Lk( w ) && bt >= fn.begin && bt < fn.begin + fn.size ) {
						continue;
					}
					t = bt;
				} else if ( ppc::IsBc( w ) && !ppc::Lk( w ) ) {
					uint32_t bt = ppc::BcTarget( w, x );
					if ( bt >= fn.begin && bt < fn.begin + fn.size ) {
						continue;
					}
					t = bt;
				}
				if ( !t || starts.find( *t ) != starts.end() ) {
					continue;
				}
				if ( !img_.InCode( *t ) ) {
					problems.push_back( "branch at " + Hex8( x ) + " leaves the code sections (" + Hex8( *t ) + ")" );
					continue;
				}
				const FuncRecord *owner = nullptr;
				for ( const FuncRecord &cand : fns ) {
					if ( *t >= cand.begin && *t < cand.begin + cand.size ) {
						owner = &cand;
						break;
					}
				}
				if ( owner && ( owner->kind == "pdata" || owner->kind == "chunk" ) ) {
					newChunks.emplace( *t, owner->begin + owner->size - *t );
				} else {
					newGap.insert( *t );
				}
			}
		}

		if ( newGap.empty() && newChunks.empty() ) {
			return;
		}
		chunkSet.insert( newChunks.begin(), newChunks.end() );
		chunks.assign( chunkSet.begin(), chunkSet.end() );
		if ( !newGap.empty() ) {
			std::unordered_set<uint32_t> merged = forced;
			merged.insert( newGap.begin(), newGap.end() );
			Partition( merged );
		}
	}
	problems.push_back( "branch fix-up did not converge" );
}

void ModuleAnalysis::Check() {
	auto fns = AllFunctions();
	std::unordered_set<uint32_t> skipWords = { 0u };
	if ( sehHandler != 0 ) {
		skipWords.insert( sehHandler );
	}
	if ( exportWord ) {
		skipWords.insert( *exportWord );
	}
	for ( const FuncRecord &fn : fns ) {
		uint32_t w = img_.U32( fn.begin );
		if ( skipWords.find( w ) != skipWords.end() ) {
			problems.push_back( "function " + Hex8( fn.begin ) + " starts with a skipped word " + Hex8( w ) );
		}
	}
	for ( const auto &kv : switches ) {
		uint32_t a = kv.first;
		const SwitchTable &sw = kv.second;
		std::vector<const FuncRecord *> owners;
		for ( const FuncRecord &fn : fns ) {
			if ( a >= fn.begin && a < fn.begin + fn.size ) {
				owners.push_back( &fn );
			}
		}
		if ( owners.empty() ) {
			problems.push_back( "switch at " + Hex8( a ) + " is in no function" );
			continue;
		}
		for ( const FuncRecord *f : owners ) {
			if ( f->kind == "chunk" ) {
				continue;
			}
			size_t bad = 0;
			for ( uint32_t t : sw.labels ) {
				if ( t < f->begin || t >= f->begin + f->size ) {
					bad++;
				}
			}
			if ( bad > 0 ) {
				problems.push_back( "switch at " + Hex8( a ) + ": " + std::to_string( bad ) +
					" labels outside function " + Hex8( f->begin ) );
			}
		}
	}

	std::vector<std::pair<uint32_t, uint32_t>> covered;
	covered.reserve( fns.size() + fixed.size() );
	for ( const FuncRecord &f : fns ) {
		covered.emplace_back( f.begin, f.begin + f.size );
	}
	for ( const FixedRegion &fr : fixed ) {
		covered.emplace_back( fr.start, fr.start + fr.size );
	}
	std::sort( covered.begin(), covered.end() );

	for ( const PeSection &s : img_.codeSections ) {
		uint32_t cur = s.va;
		uint32_t secEnd = s.va + s.vsize;
		for ( auto [b, e] : covered ) {
			if ( e <= cur || b >= secEnd ) {
				continue;
			}
			uint32_t limit = std::min( b, secEnd );
			if ( limit > cur ) {
				for ( uint32_t x = cur; x < limit; x += 4 ) {
					if ( img_.U32( x ) != 0 ) {
						problems.push_back( "uncovered code word at " + Hex8( x ) );
						break;
					}
				}
			}
			cur = std::max( cur, std::min( e, secEnd ) );
		}
	}
}

bool ModuleAnalysis::DecodePrologue( uint32_t f, std::vector<UnwindSaveRecord> &saves ) const {
	saves.clear();
	uint32_t n = 16;
	auto pit = img_.prolog.find( f );
	if ( pit != img_.prolog.end() && pit->second != 0 ) {
		n = pit->second;
	}

	std::unordered_map<uint32_t, std::pair<std::string, uint32_t>> helperMap;
	for ( const auto &kv : helpers ) {
		const std::string &name = kv.first;
		uint32_t a = kv.second.first;
		uint32_t count = ( name.size() >= 3 && name.compare( name.size() - 3, 3, "_14" ) == 0 ) ? 18u : 64u;
		uint32_t step = ( name.find( "vmx" ) != std::string::npos ) ? 8u : 4u;
		for ( uint32_t i = 0; i < count; i++ ) {
			helperMap[a + i * step] = std::make_pair( name, i );
		}
	}

	std::optional<int32_t> frame = 0;
	std::optional<int32_t> r12;
	for ( uint32_t k = 0; k < n; k++ ) {
		uint32_t x = f + 4 * k;
		uint32_t w = img_.U32( x );
		uint32_t op = ppc::Opcd( w );
		if ( ppc::IsB( w ) && ppc::Lk( w ) ) {
			uint32_t t = ppc::BTarget( w, x );
			auto hit = helperMap.find( t );
			if ( hit == helperMap.end() ) {
				return false;
			}
			const std::string &hname = hit->second.first;
			uint32_t idx = hit->second.second;
			if ( hname == "savegprlr_14" ) {
				for ( uint32_t r = 14 + idx; r < 32; r++ ) {
					saves.push_back( { false, r, -*frame - 8 * static_cast<int32_t>( 32 - r ) - 8 } );
				}
			} else if ( hname == "savefpr_14" ) {
				if ( !r12 ) {
					return false;
				}
				for ( uint32_t r = 14 + idx; r < 32; r++ ) {
					saves.push_back( { true, r, *r12 - 8 * static_cast<int32_t>( 32 - r ) } );
				}
			} else {
				return false;
			}
		} else if ( op == 62u && ( w & 3u ) == 0 && ppc::Ra( w ) == 1u ) {
			saves.push_back( { false, ppc::Rt( w ), -*frame + ppc::Sext( w & 0xFFFCu, 16 ) } );
		} else if ( op == 54u && ppc::Ra( w ) == 1u ) {
			saves.push_back( { true, ppc::Rt( w ), -*frame + ppc::Simm( w ) } );
		} else if ( op == 37u && ppc::Rt( w ) == 1u && ppc::Ra( w ) == 1u ) {
			*frame -= ppc::Simm( w );
		} else if ( op == 14u && ppc::Rt( w ) == 12u && ppc::Ra( w ) == 1u ) {
			r12 = -*frame + ppc::Simm( w );
		} else if ( op == 31u && ppc::Xo10( w ) == 183u && ppc::Rt( w ) == 1u ) {
			frame.reset();
			break;
		}
	}
	return true;
}

void ModuleAnalysis::RunSehDispatch() {
	sehSites.clear();
	unwind.clear();

	uint32_t raiseThunk = img_.ThunkOf( "RtlRaiseException" );
	std::unordered_map<uint32_t, const SehFunctionRecord *> exceptFns;
	for ( const SehFunctionRecord &s : seh ) {
		for ( const SehScopeRecord &sc : s.scopes ) {
			if ( sc.target != 0 ) {
				exceptFns[s.function] = &s;
				break;
			}
		}
	}
	if ( raiseThunk == 0 || exceptFns.empty() ) {
		return;
	}

	std::vector<std::pair<uint32_t, uint32_t>> fns;
	fns.reserve( img_.pdata.size() + gapFunctions.size() );
	for ( const PdataEntry &pd : img_.pdata ) {
		fns.emplace_back( pd.begin, pd.length );
	}
	for ( auto [b, n] : gapFunctions ) {
		fns.emplace_back( b, n );
	}
	std::sort( fns.begin(), fns.end() );

	std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> calls;
	std::unordered_map<uint32_t, uint32_t> fnEnd;
	for ( auto [b, n] : fns ) {
		fnEnd[b] = b + n;
		for ( uint32_t x = b; x < b + n; x += 4 ) {
			uint32_t w = img_.U32( x );
			if ( ppc::IsB( w ) && ppc::Lk( w ) ) {
				calls[b].emplace_back( x, ppc::BTarget( w, x ) );
			}
		}
	}

	std::unordered_set<uint32_t> canRaise;
	for ( const auto &kv : calls ) {
		for ( auto [site, t] : kv.second ) {
			(void)site;
			if ( t == raiseThunk ) {
				canRaise.insert( kv.first );
				break;
			}
		}
	}
	bool changed = true;
	while ( changed ) {
		changed = false;
		for ( const auto &kv : calls ) {
			if ( canRaise.find( kv.first ) != canRaise.end() ) {
				continue;
			}
			for ( auto [site, t] : kv.second ) {
				(void)site;
				if ( canRaise.find( t ) != canRaise.end() ) {
					canRaise.insert( kv.first );
					changed = true;
					break;
				}
			}
		}
	}

	auto raising = [&]( uint32_t t ) -> bool {
		return t == raiseThunk || canRaise.find( t ) != canRaise.end();
	};
	auto innermostExcept = [&]( uint32_t f, uint32_t site ) -> uint32_t {
		auto it = exceptFns.find( f );
		if ( it == exceptFns.end() ) {
			return 0;
		}
		for ( const SehScopeRecord &sc : it->second->scopes ) {
			if ( sc.target != 0 && site >= sc.begin && site < sc.end ) {
				return sc.target;
			}
		}
		return 0;
	};

	std::unordered_set<uint32_t> between;
	std::vector<uint32_t> work;
	for ( const auto &kv : exceptFns ) {
		auto cit = calls.find( kv.first );
		if ( cit == calls.end() ) {
			continue;
		}
		for ( auto [site, t] : cit->second ) {
			if ( raising( t ) && innermostExcept( kv.first, site ) != 0 && t != raiseThunk ) {
				work.push_back( t );
			}
		}
	}
	while ( !work.empty() ) {
		uint32_t f = work.back();
		work.pop_back();
		if ( !between.insert( f ).second ) {
			continue;
		}
		auto cit = calls.find( f );
		if ( cit != calls.end() ) {
			for ( auto [site, t] : cit->second ) {
				(void)site;
				if ( canRaise.find( t ) != canRaise.end() ) {
					work.push_back( t );
				}
			}
		}
	}

	std::unordered_set<uint32_t> allSeh = between;
	for ( const auto &kv : exceptFns ) {
		allSeh.insert( kv.first );
	}
	for ( uint32_t f : allSeh ) {
		auto cit = calls.find( f );
		if ( cit == calls.end() ) {
			continue;
		}
		for ( auto [site, t] : cit->second ) {
			if ( raising( t ) ) {
				sehSites[site] = innermostExcept( f, site );
			}
		}
	}

	for ( uint32_t f : between ) {
		std::vector<UnwindSaveRecord> saves;
		if ( !DecodePrologue( f, saves ) ) {
			problems.push_back( "SEH: cannot decode the prologue of " + Hex8( f ) + ", which an exception may unwind" );
		} else {
			unwind[f] = { f, fnEnd[f], std::move( saves ) };
		}
	}
}

std::string ModuleAnalysis::ConfigToml( const std::string &xexRel, const std::string &outRel,
	const std::string &switchRel ) const {
	auto slash = []( std::string s ) {
		std::replace( s.begin(), s.end(), '\\', '/' );
		return s;
	};
	std::string baseName = std::filesystem::u8path( img_.path ).filename().u8string();
	std::ostringstream o;
	o << "# Generated by fnqaa-setup from " << baseName << ". Build output.\n";
	o << "[main]\n";
	o << "file_path = \"" << slash( xexRel ) << "\"\n";
	o << "out_directory_path = \"" << slash( outRel ) << "\"\n";
	o << "switch_table_file_path = \"" << slash( switchRel ) << "\"\n";
	for ( const HelperPattern &hp : kHelpers ) {
		auto it = helpers.find( hp.name );
		if ( it != helpers.end() ) {
			o << hp.name << "_address = 0x" << Hex8( it->second.first ) << "\n";
		}
	}
	o << "functions = [\n";
	for ( const FuncRecord &fn : AllFunctions() ) {
		if ( fn.kind != "pdata" ) {
			o << "    { address = 0x" << Hex8( fn.begin ) << ", size = 0x" << HexMin( fn.size )
			  << " }, # " << fn.kind << "\n";
		}
	}
	o << "]\n";
	o << "invalid_instructions = [\n";
	o << "    { data = 0x00000000, size = 4 }, # padding\n";
	if ( !seh.empty() && sehHandler != 0 ) {
		o << "    { data = 0x" << Hex8( sehHandler ) << ", size = 8 }, # __C_specific_handler, scope table\n";
	}
	if ( exportWord && img_.exportTable ) {
		o << "    { data = 0x" << Hex8( *exportWord ) << ", size = " << img_.exportTable->second
		  << " }, # XEX export table\n";
	}
	o << "]\n";
	for ( const auto &kv : sehSites ) {
		o << "\n[[seh_site]]\n";
		o << "address = 0x" << Hex8( kv.first ) << "\n";
		o << "target = 0x" << Hex8( kv.second ) << "\n";
	}
	return o.str();
}

std::string ModuleAnalysis::SwitchToml() const {
	std::ostringstream o;
	o << "# Generated by fnqaa-setup. Build output.\n";
	for ( const auto &kv : switches ) {
		const SwitchTable &sw = kv.second;
		o << "[[switch]]\n";
		o << "base = 0x" << Hex8( kv.first ) << "\n";
		o << "r = " << sw.reg << "\n";
		o << "default = 0x" << Hex8( sw.defaultTarget ) << "\n";
		o << "labels = [\n";
		for ( uint32_t t : sw.labels ) {
			o << "    0x" << Hex8( t ) << ",\n";
		}
		o << "]\n\n";
	}
	return o.str();
}

/* ---- Minimal JSON parser for data/recomp/ui.json ---------------------- */

namespace {

struct JsonVal {
	enum Type { Null, Bool, Int, Str, Array, Object } type = Null;
	int64_t num = 0;
	std::string str;
	std::vector<JsonVal> arr;
	std::vector<std::pair<std::string, JsonVal>> obj;

	const JsonVal *Find( const std::string &key ) const {
		if ( type != Object ) {
			return nullptr;
		}
		for ( const auto &kv : obj ) {
			if ( kv.first == key ) {
				return &kv.second;
			}
		}
		return nullptr;
	}
};

class JsonParser {
public:
	explicit JsonParser( const std::string &s ) : s_( s ), p_( 0 ) {}

	bool Parse( JsonVal &out, std::string &err ) {
		SkipWs();
		if ( !ParseValue( out, err ) ) {
			return false;
		}
		SkipWs();
		if ( p_ != s_.size() ) {
			err = "trailing characters in JSON";
			return false;
		}
		return true;
	}

private:
	void SkipWs() {
		while ( p_ < s_.size() && std::isspace( static_cast<unsigned char>( s_[p_] ) ) ) {
			p_++;
		}
	}

	bool ParseString( std::string &out, std::string &err ) {
		if ( p_ >= s_.size() || s_[p_] != '"' ) {
			err = "expected '\"'";
			return false;
		}
		p_++;
		out.clear();
		while ( p_ < s_.size() ) {
			char c = s_[p_++];
			if ( c == '"' ) {
				return true;
			}
			if ( c == '\\' ) {
				if ( p_ >= s_.size() ) {
					err = "unterminated escape in JSON string";
					return false;
				}
				char e = s_[p_++];
				switch ( e ) {
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case '/': out += '/'; break;
				case 'n': out += '\n'; break;
				case 'r': out += '\r'; break;
				case 't': out += '\t'; break;
				default: out += e; break;
				}
			} else {
				out += c;
			}
		}
		err = "unterminated JSON string";
		return false;
	}

	bool ParseValue( JsonVal &out, std::string &err ) {
		SkipWs();
		if ( p_ >= s_.size() ) {
			err = "unexpected end of JSON";
			return false;
		}
		char c = s_[p_];
		if ( c == '"' ) {
			out.type = JsonVal::Str;
			return ParseString( out.str, err );
		}
		if ( c == '[' ) {
			p_++;
			out.type = JsonVal::Array;
			SkipWs();
			if ( p_ < s_.size() && s_[p_] == ']' ) {
				p_++;
				return true;
			}
			while ( true ) {
				JsonVal elem;
				if ( !ParseValue( elem, err ) ) {
					return false;
				}
				out.arr.push_back( std::move( elem ) );
				SkipWs();
				if ( p_ < s_.size() && s_[p_] == ',' ) {
					p_++;
					continue;
				}
				if ( p_ < s_.size() && s_[p_] == ']' ) {
					p_++;
					return true;
				}
				err = "expected ',' or ']' in JSON array";
				return false;
			}
		}
		if ( c == '{' ) {
			p_++;
			out.type = JsonVal::Object;
			SkipWs();
			if ( p_ < s_.size() && s_[p_] == '}' ) {
				p_++;
				return true;
			}
			while ( true ) {
				SkipWs();
				std::string key;
				if ( !ParseString( key, err ) ) {
					return false;
				}
				SkipWs();
				if ( p_ >= s_.size() || s_[p_] != ':' ) {
					err = "expected ':' in JSON object";
					return false;
				}
				p_++;
				JsonVal val;
				if ( !ParseValue( val, err ) ) {
					return false;
				}
				out.obj.emplace_back( std::move( key ), std::move( val ) );
				SkipWs();
				if ( p_ < s_.size() && s_[p_] == ',' ) {
					p_++;
					continue;
				}
				if ( p_ < s_.size() && s_[p_] == '}' ) {
					p_++;
					return true;
				}
				err = "expected ',' or '}' in JSON object";
				return false;
			}
		}
		if ( c == '-' || std::isdigit( static_cast<unsigned char>( c ) ) ) {
			size_t start = p_;
			if ( s_[p_] == '-' ) {
				p_++;
			}
			while ( p_ < s_.size() && std::isdigit( static_cast<unsigned char>( s_[p_] ) ) ) {
				p_++;
			}
			out.type = JsonVal::Int;
			out.num = std::strtoll( s_.substr( start, p_ - start ).c_str(), nullptr, 10 );
			return true;
		}
		if ( s_.compare( p_, 4, "true" ) == 0 ) {
			p_ += 4;
			out.type = JsonVal::Bool;
			out.num = 1;
			return true;
		}
		if ( s_.compare( p_, 5, "false" ) == 0 ) {
			p_ += 5;
			out.type = JsonVal::Bool;
			out.num = 0;
			return true;
		}
		if ( s_.compare( p_, 4, "null" ) == 0 ) {
			p_ += 4;
			out.type = JsonVal::Null;
			return true;
		}
		err = "unexpected token in JSON";
		return false;
	}

	const std::string &s_;
	size_t p_;
};

bool ParseHexU32( const std::string &s, uint32_t &out ) {
	if ( s.empty() ) {
		return false;
	}
	char *end = nullptr;
	unsigned long v = std::strtoul( s.c_str(), &end, 16 );
	if ( !end || *end != '\0' ) {
		return false;
	}
	out = static_cast<uint32_t>( v );
	return true;
}

bool ReadRanges( const JsonVal &root, const char *key, std::vector<std::pair<uint32_t, uint32_t>> &out, std::string &err ) {
	const JsonVal *v = root.Find( key );
	if ( !v ) {
		return true;
	}
	if ( v->type != JsonVal::Array ) {
		err = std::string( key ) + " must be an array";
		return false;
	}
	for ( const JsonVal &pair : v->arr ) {
		if ( pair.type != JsonVal::Array || pair.arr.size() != 2 ||
			pair.arr[0].type != JsonVal::Str || pair.arr[1].type != JsonVal::Str ) {
			err = std::string( key ) + " entries must be [hex, hex]";
			return false;
		}
		uint32_t a = 0, b = 0;
		if ( !ParseHexU32( pair.arr[0].str, a ) || !ParseHexU32( pair.arr[1].str, b ) ) {
			err = std::string( "invalid hex range in " ) + key;
			return false;
		}
		out.emplace_back( a, b );
	}
	return true;
}

bool ReadAddrKeys( const JsonVal &root, const char *key, std::unordered_set<uint32_t> &out, std::string &err ) {
	const JsonVal *v = root.Find( key );
	if ( !v ) {
		return true;
	}
	if ( v->type != JsonVal::Object ) {
		err = std::string( key ) + " must be an object";
		return false;
	}
	for ( const auto &kv : v->obj ) {
		uint32_t a = 0;
		if ( !ParseHexU32( kv.first, a ) ) {
			err = std::string( "invalid hex address in " ) + key;
			return false;
		}
		out.insert( a );
	}
	return true;
}

} // namespace

bool LoadSubsetConfig( const std::filesystem::path &jsonPath, SubsetConfig &out, std::string &error ) {
	out = {};
	std::ifstream f( jsonPath );
	if ( !f ) {
		error = "could not open subset config: " + jsonPath.u8string();
		return false;
	}
	std::ostringstream ss;
	ss << f.rdbuf();
	std::string text = ss.str();

	JsonVal root;
	JsonParser parser( text );
	if ( !parser.Parse( root, error ) || root.type != JsonVal::Object ) {
		if ( error.empty() ) {
			error = "subset config root must be a JSON object";
		}
		return false;
	}
	if ( !ReadRanges( root, "roots", out.roots, error ) ||
		!ReadRanges( root, "libraries", out.libraries, error ) ||
		!ReadRanges( root, "root_tables", out.rootTables, error ) ||
		!ReadAddrKeys( root, "recompile", out.recompile, error ) ||
		!ReadAddrKeys( root, "hooks", out.hooks, error ) ) {
		return false;
	}
	if ( const JsonVal *sws = root.Find( "switches" ) ) {
		if ( sws->type != JsonVal::Object ) {
			error = "switches must be an object";
			return false;
		}
		for ( const auto &kv : sws->obj ) {
			uint32_t bctr = 0;
			if ( !ParseHexU32( kv.first, bctr ) || kv.second.type != JsonVal::Object ) {
				error = "invalid switch override entry";
				return false;
			}
			const JsonVal *idx = kv.second.Find( "index" );
			const JsonVal *cnt = kv.second.Find( "count" );
			const JsonVal *st = kv.second.Find( "start" );
			uint32_t startAddr = 0;
			if ( !idx || idx->type != JsonVal::Int || !cnt || cnt->type != JsonVal::Int ||
				!st || st->type != JsonVal::Str || !ParseHexU32( st->str, startAddr ) ) {
				error = "invalid switch override fields for " + kv.first;
				return false;
			}
			out.switches[bctr] = { static_cast<uint32_t>( idx->num ), static_cast<uint32_t>( cnt->num ), startAddr };
		}
	}
	return true;
}

/* ---- Function selection (tools/recomp/select_funcs.py) ---------------- */

std::optional<uint32_t> SelectionResult::Owner( uint32_t va ) const {
	auto it = std::upper_bound( sortedFuncs.begin(), sortedFuncs.end(), va,
		[]( uint32_t addr, const std::pair<uint32_t, uint32_t> &fn ) { return addr < fn.first; } );
	if ( it == sortedFuncs.begin() ) {
		return std::nullopt;
	}
	--it;
	if ( va < it->first + it->second ) {
		return it->first;
	}
	return std::nullopt;
}

uint64_t SelectionResult::IncludeBytes() const {
	uint64_t total = 0;
	for ( auto [b, n] : sortedFuncs ) {
		if ( include.find( b ) != include.end() ) {
			total += n;
		}
	}
	return total;
}

SelectionResult SelectSubsetFunctions( const ModuleImage &img,
	const std::vector<FuncRecord> &allFunctions, const SubsetConfig &cfg ) {
	SelectionResult res;
	res.sortedFuncs.reserve( allFunctions.size() );
	std::unordered_map<uint32_t, uint32_t> sizeMap;
	for ( const FuncRecord &fn : allFunctions ) {
		res.sortedFuncs.emplace_back( fn.begin, fn.size );
		sizeMap[fn.begin] = fn.size;
	}
	std::sort( res.sortedFuncs.begin(), res.sortedFuncs.end() );

	std::vector<std::pair<uint32_t, uint32_t>> dataRanges;
	for ( const PeSection &sc : img.sections ) {
		if ( !sc.IsCode() && sc.name != ".pdata" ) {
			dataRanges.emplace_back( sc.va, sc.va + std::min( sc.vsize, sc.rsize ) );
		}
	}

	auto inRanges = []( uint32_t va, const std::vector<std::pair<uint32_t, uint32_t>> &rs ) {
		for ( auto [a, b] : rs ) {
			if ( va >= a && va < b ) {
				return true;
			}
		}
		return false;
	};
	auto inData = [&]( uint32_t va ) { return inRanges( va, dataRanges ); };
	auto recompiled = [&]( uint32_t f ) {
		if ( cfg.hooks.find( f ) != cfg.hooks.end() ) {
			return false;
		}
		return cfg.recompile.find( f ) != cfg.recompile.end() ||
			inRanges( f, cfg.roots ) || inRanges( f, cfg.libraries );
	};

	struct FuncRefs {
		std::vector<uint32_t> fns;
		std::vector<uint32_t> data;
	};
	std::unordered_map<uint32_t, FuncRefs> refs;
	refs.reserve( res.sortedFuncs.size() );
	std::unordered_set<uint32_t> labels;

	for ( auto [f, sz] : res.sortedFuncs ) {
		std::unordered_set<uint32_t> fset;
		std::unordered_set<uint32_t> dset;
		struct LisEntry {
			bool valid = false;
			uint32_t imm = 0;
			uint32_t va = 0;
		};
		LisEntry lis[32] {};

		for ( uint32_t va = f; va < f + sz; va += 4 ) {
			uint32_t w = img.U32( va );
			uint32_t op = w >> 26;
			if ( op == 18u && ( w & 2u ) == 0 ) {
				uint32_t off = w & 0x3FFFFFCu;
				int32_t soff = ( off & 0x2000000u ) ? static_cast<int32_t>( off - 0x4000000u ) : static_cast<int32_t>( off );
				uint32_t t = va + static_cast<uint32_t>( soff );
				if ( auto o = res.Owner( t ); o && *o != f ) {
					fset.insert( *o );
				}
				continue;
			}
			if ( op == 16u && ( w & 2u ) == 0 ) {
				uint32_t off = w & 0xFFFCu;
				int32_t soff = ( off & 0x8000u ) ? static_cast<int32_t>( off - 0x10000u ) : static_cast<int32_t>( off );
				uint32_t t = va + static_cast<uint32_t>( soff );
				if ( auto o = res.Owner( t ); o && *o != f ) {
					fset.insert( *o );
				}
				continue;
			}
			uint32_t rt = ( w >> 21 ) & 31u;
			uint32_t ra = ( w >> 16 ) & 31u;
			uint32_t imm = w & 0xFFFFu;
			if ( op == 15u && ra == 0 ) {
				lis[rt] = { true, imm, va };
				continue;
			}
			if ( lis[ra].valid && ( op == 14u || op == 24u || op == 32u || op == 34u || op == 36u || op == 38u ||
				op == 40u || op == 42u || op == 44u || op == 48u || op == 50u || op == 52u || op == 54u ||
				op == 58u || op == 62u ) ) {
				if ( va >= lis[ra].va && va - lis[ra].va <= 64u ) {
					uint32_t t = 0;
					if ( op == 24u ) {
						t = ( lis[ra].imm << 16 ) | imm;
					} else {
						int32_t simm = ( imm & 0x8000u ) ? static_cast<int32_t>( imm ) - 0x10000 : static_cast<int32_t>( imm );
						t = ( lis[ra].imm << 16 ) + static_cast<uint32_t>( simm );
					}
					if ( sizeMap.find( t ) != sizeMap.end() ) {
						fset.insert( t );
					} else if ( inData( t ) ) {
						dset.insert( t );
					}
				}
			}
		}

		FuncRefs fr;
		fr.fns.assign( fset.begin(), fset.end() );
		fr.data.assign( dset.begin(), dset.end() );
		for ( uint32_t d : fr.data ) {
			labels.insert( d );
		}
		refs[f] = std::move( fr );
	}

	std::unordered_map<uint32_t, std::vector<uint32_t>> tables;
	auto tableFunctions = [&]( uint32_t a ) -> const std::vector<uint32_t> & {
		auto it = tables.find( a );
		if ( it != tables.end() ) {
			return it->second;
		}
		std::vector<uint32_t> out;
		for ( uint32_t i = 0; i < 1024u; i++ ) {
			uint32_t va = a + 4 * i;
			if ( i > 0 && labels.find( va ) != labels.end() ) {
				break;
			}
			if ( !inData( va ) || !img.Stored( va, 4 ) ) {
				break;
			}
			uint32_t v = img.U32( va );
			if ( sizeMap.find( v ) != sizeMap.end() ) {
				out.push_back( v );
			}
		}
		return tables.emplace( a, std::move( out ) ).first->second;
	};

	std::vector<uint32_t> work;
	for ( auto [f, sz] : res.sortedFuncs ) {
		(void)sz;
		if ( recompiled( f ) && inRanges( f, cfg.roots ) ) {
			work.push_back( f );
		}
	}
	for ( uint32_t f : cfg.recompile ) {
		if ( sizeMap.find( f ) != sizeMap.end() ) {
			work.push_back( f );
		}
	}
	for ( auto [a, b] : cfg.rootTables ) {
		for ( uint32_t va = a; va < b; va += 4 ) {
			uint32_t v = img.U32( va );
			if ( sizeMap.find( v ) != sizeMap.end() && recompiled( v ) ) {
				work.push_back( v );
			}
		}
	}

	std::unordered_set<uint32_t> seen( work.begin(), work.end() );
	while ( !work.empty() ) {
		uint32_t f = work.back();
		work.pop_back();
		res.include.insert( f );

		const FuncRefs &fr = refs[f];
		std::vector<uint32_t> targets = fr.fns;
		for ( uint32_t d : fr.data ) {
			const auto &tf = tableFunctions( d );
			targets.insert( targets.end(), tf.begin(), tf.end() );
		}
		for ( uint32_t g : targets ) {
			if ( !seen.insert( g ).second ) {
				continue;
			}
			if ( recompiled( g ) ) {
				work.push_back( g );
			} else {
				res.hooks.insert( g );
			}
		}
	}
	return res;
}

/* ---- Source subsetting (tools/recomp/subset.py) ----------------------- */

namespace {

/* Match: __attribute__((alias("__imp__<name>"))) PPC_WEAK_FUNC(<name>); */
bool MatchFuncStart( const std::string &line, std::string &outName ) {
	const std::string prefix = "__attribute__((alias(\"__imp__";
	if ( line.compare( 0, prefix.size(), prefix ) != 0 ) {
		return false;
	}
	size_t q = line.find( "\"))) PPC_WEAK_FUNC(", prefix.size() );
	if ( q == std::string::npos ) {
		return false;
	}
	size_t nameStart = q + 19;
	size_t nameEnd = line.find( ");", nameStart );
	if ( nameEnd == std::string::npos || nameEnd + 2 != line.size() ) {
		return false;
	}
	outName = line.substr( nameStart, nameEnd - nameStart );
	return !outName.empty();
}

/* Match: { 0x<HEX>, <name> }, */
bool MatchMappingLine( const std::string &line, uint32_t &outAddr, std::string &outName ) {
	size_t i = 0;
	while ( i < line.size() && std::isspace( static_cast<unsigned char>( line[i] ) ) ) {
		i++;
	}
	if ( line.compare( i, 4, "{ 0x" ) != 0 ) {
		return false;
	}
	size_t hexStart = i + 4;
	size_t hexEnd = hexStart;
	while ( hexEnd < line.size() && IsUpperHex( line[hexEnd] ) ) {
		hexEnd++;
	}
	if ( hexEnd == hexStart || line.compare( hexEnd, 2, ", " ) != 0 ) {
		return false;
	}
	size_t nameStart = hexEnd + 2;
	size_t nameEnd = nameStart;
	while ( nameEnd < line.size() && IsIdentChar( line[nameEnd] ) ) {
		nameEnd++;
	}
	if ( nameEnd == nameStart || line.compare( nameEnd, 3, " }," ) != 0 ) {
		return false;
	}
	outAddr = static_cast<uint32_t>( std::strtoul( line.substr( hexStart, hexEnd - hexStart ).c_str(), nullptr, 16 ) );
	outName = line.substr( nameStart, nameEnd - nameStart );
	return true;
}

void ScanSubCalls( const std::string &text, std::unordered_set<uint32_t> &called ) {
	size_t pos = 0;
	while ( ( pos = text.find( "sub_", pos ) ) != std::string::npos ) {
		if ( pos + 12 <= text.size() &&
			( pos == 0 || !IsIdentChar( text[pos - 1] ) ) &&
			( pos + 12 == text.size() || !IsIdentChar( text[pos + 12] ) ) ) {
			bool allHex = true;
			for ( size_t k = 0; k < 8; k++ ) {
				if ( !IsUpperHex( text[pos + 4 + k] ) ) {
					allHex = false;
					break;
				}
			}
			if ( allHex ) {
				uint32_t addr = static_cast<uint32_t>( std::strtoul( text.substr( pos + 4, 8 ).c_str(), nullptr, 16 ) );
				called.insert( addr );
			}
		}
		pos += 4;
	}
}

} // namespace

bool SubsetGeneratedSources( const std::filesystem::path &srcDir, const std::filesystem::path &outDir,
	const std::unordered_set<uint32_t> &keep, SubsetOutput &out, std::string &error, size_t chunkBytes ) {
	out = {};
	std::error_code ec;
	std::filesystem::create_directories( outDir, ec );
	if ( ec ) {
		error = "could not create subset output directory: " + outDir.u8string();
		return false;
	}

	/* Remove stale ppc_recomp.*.cpp files in outDir. */
	for ( const auto &ent : std::filesystem::directory_iterator( outDir, ec ) ) {
		std::string fn = ent.path().filename().u8string();
		if ( fn.compare( 0, 11, "ppc_recomp." ) == 0 && fn.size() > 15 &&
			fn.compare( fn.size() - 4, 4, ".cpp" ) == 0 ) {
			std::filesystem::remove( ent.path(), ec );
		}
	}

	/* Collect ppc_recomp.<k>.cpp sorted numerically by k. */
	std::vector<std::pair<int, std::filesystem::path>> srcFiles;
	for ( const auto &ent : std::filesystem::directory_iterator( srcDir, ec ) ) {
		std::string fn = ent.path().filename().u8string();
		if ( fn.compare( 0, 11, "ppc_recomp." ) == 0 && fn.size() > 15 &&
			fn.compare( fn.size() - 4, 4, ".cpp" ) == 0 ) {
			std::string numStr = fn.substr( 11, fn.size() - 15 );
			int idx = std::atoi( numStr.c_str() );
			srcFiles.emplace_back( idx, ent.path() );
		}
	}
	std::sort( srcFiles.begin(), srcFiles.end() );

	std::unordered_set<uint32_t> called;
	std::string chunkBuf;
	chunkBuf.reserve( chunkBytes + ( 256u << 10 ) );
	int chunkNum = 0;

	auto flush = [&]() -> bool {
		if ( chunkBuf.empty() ) {
			return true;
		}
		std::filesystem::path p = outDir / ( "ppc_recomp." + std::to_string( chunkNum ) + ".cpp" );
		std::string full = "#include \"ppc_recomp_shared.h\"\n\n" + chunkBuf;
		if ( !WriteTextIfChanged( p, full, error ) ) {
			return false;
		}
		chunkNum++;
		chunkBuf.clear();
		return true;
	};

	auto processFunc = [&]( const std::string &name, const std::string &text ) -> bool {
		if ( name.compare( 0, 4, "sub_" ) == 0 && name.size() == 12 ) {
			uint32_t a = static_cast<uint32_t>( std::strtoul( name.c_str() + 4, nullptr, 16 ) );
			if ( keep.find( a ) == keep.end() ) {
				return true;
			}
			out.kept.insert( a );
		}
		ScanSubCalls( text, called );
		size_t pos = 0;
		while ( pos < text.size() ) {
			size_t nl = text.find( '\n', pos );
			std::string l = ( nl == std::string::npos ) ? text.substr( pos ) : text.substr( pos, nl - pos );
			if ( l.find( "// ERROR" ) != std::string::npos ) {
				size_t a = 0;
				while ( a < l.size() && std::isspace( static_cast<unsigned char>( l[a] ) ) ) {
					a++;
				}
				size_t b = l.size();
				while ( b > a && std::isspace( static_cast<unsigned char>( l[b - 1] ) ) ) {
					b--;
				}
				out.errors.push_back( name + ": " + l.substr( a, b - a ) );
			}
			if ( nl == std::string::npos ) {
				break;
			}
			pos = nl + 1;
		}
		chunkBuf += text;
		if ( chunkBuf.size() >= chunkBytes ) {
			return flush();
		}
		return true;
	};

	for ( const auto &[idx, fpath] : srcFiles ) {
		(void)idx;
		std::ifstream in( fpath );
		if ( !in ) {
			error = "could not open generated file: " + fpath.u8string();
			return false;
		}
		std::string curName;
		std::string curBuf;
		std::string line;
		while ( std::getline( in, line ) ) {
			if ( !line.empty() && line.back() == '\r' ) {
				line.pop_back();
			}
			std::string nextName;
			if ( MatchFuncStart( line, nextName ) ) {
				if ( !curName.empty() ) {
					if ( !processFunc( curName, curBuf ) ) {
						return false;
					}
				}
				curName = std::move( nextName );
				curBuf = line + "\n";
			} else if ( !curName.empty() ) {
				curBuf += line;
				curBuf += '\n';
			}
		}
		if ( !curName.empty() ) {
			if ( !processFunc( curName, curBuf ) ) {
				return false;
			}
		}
	}
	if ( !flush() ) {
		return false;
	}

	/* Filter ppc_func_mapping.cpp */
	{
		std::ifstream in( srcDir / "ppc_func_mapping.cpp" );
		if ( !in ) {
			error = "could not open ppc_func_mapping.cpp in " + srcDir.u8string();
			return false;
		}
		std::string filtered;
		std::string line;
		while ( std::getline( in, line ) ) {
			if ( !line.empty() && line.back() == '\r' ) {
				line.pop_back();
			}
			uint32_t addr = 0;
			std::string fname;
			if ( MatchMappingLine( line, addr, fname ) &&
				fname.compare( 0, 4, "sub_" ) == 0 &&
				out.kept.find( addr ) == out.kept.end() ) {
				continue;
			}
			filtered += line;
			filtered += '\n';
		}
		if ( !WriteTextIfChanged( outDir / "ppc_func_mapping.cpp", filtered, error ) ) {
			return false;
		}
	}

	/* Copy shared headers */
	for ( const char *h : { "ppc_recomp_shared.h", "ppc_config.h", "ppc_context.h" } ) {
		std::filesystem::path sp = srcDir / h;
		if ( !std::filesystem::exists( sp ) ) {
			continue;
		}
		std::ifstream in( sp, std::ios::binary );
		if ( !in ) {
			error = "could not open " + sp.u8string();
			return false;
		}
		std::ostringstream ss;
		ss << in.rdbuf();
		if ( !WriteTextIfChanged( outDir / h, ss.str(), error ) ) {
			return false;
		}
	}

	for ( uint32_t a : called ) {
		if ( out.kept.find( a ) == out.kept.end() ) {
			out.calledHooks.push_back( a );
		}
	}
	std::sort( out.calledHooks.begin(), out.calledHooks.end() );
	return true;
}

/* ---- Module glue generation (tools/recomp/glue.py) -------------------- */

bool WriteModuleGlue( const std::filesystem::path &outDir, const std::string &modName,
	const ModuleImage &img, const ModuleAnalysis &analysis, const std::string &recompilerId,
	const std::vector<uint32_t> &hooks, bool runEntry, bool writeIncFiles,
	std::filesystem::path &outGlueCpp, std::string &error ) {
	std::error_code ec;
	std::filesystem::create_directories( outDir, ec );
	if ( ec ) {
		error = "could not create glue directory: " + outDir.u8string();
		return false;
	}

	const uint8_t zeroByte = 0;
	const uint8_t *hdrData = img.rawHeader.empty() ? &zeroByte : img.rawHeader.data();
	const size_t hdrFileSize = img.rawHeader.empty() ? 1u : img.rawHeader.size();

	if ( !WriteBytesIfChanged( outDir / "image.bin", img.data.data(), img.data.size(), error ) ||
		!WriteBytesIfChanged( outDir / "xex_header.bin", hdrData, hdrFileSize, error ) ) {
		return false;
	}
	if ( writeIncFiles ) {
		if ( !WriteByteIncIfChanged( outDir / "image.bin.inc", img.data.data(), img.data.size(), error ) ||
			!WriteByteIncIfChanged( outDir / "xex_header.bin.inc", hdrData, hdrFileSize, error ) ) {
			return false;
		}
	}

	uint32_t nexp = 0;
	for ( const auto &kv : img.exports ) {
		nexp = std::max( nexp, kv.first );
	}

	std::ostringstream o;
	o << "// Generated by fnqaa-setup for " << img.originalName << ". Build output: never commit.\n";
	o << "#include \"ppc_recomp_shared.h\"\n";
	o << "#include \"qaa_module_abi.h\"\n\n";
	o << "#ifdef _WIN32\n";
	o << "#define QAA_MODULE_EXPORT extern \"C\" __declspec(dllexport)\n";
	o << "#else\n";
	o << "#define QAA_MODULE_EXPORT extern \"C\" __attribute__((visibility(\"default\")))\n";
	o << "#endif\n\n";
	o << "qaa::GuestFunc *const *const *qaa_module_func_pages;\n";
	o << "void (*qaa_module_indirect_miss)(PPCContext &ctx, uint8_t *base, uint32_t target);\n";
	o << "void (*qaa_module_trap)(PPCContext &ctx, uint8_t *base, uint32_t address);\n";
	o << "static void (*qaa_kernel_call)(uint32_t library, uint32_t ordinal, PPCContext &ctx, uint8_t *base);\n\n";
	o << "// Import thunks: the recompiled code calls these for each kernel import.\n";

	for ( const ModuleImport &imp : img.imports ) {
		if ( imp.thunk != 0 ) {
			int libId = ( imp.library == "xboxkrnl.exe" ) ? 0 : ( imp.library == "xam.xex" ? 1 : 2 );
			o << "PPC_FUNC(__imp__" << imp.name << ") { qaa_kernel_call(" << libId
			  << ", 0x" << Hex3( imp.ordinal ) << ", ctx, base); }\n";
		}
	}

	if ( !hooks.empty() ) {
		std::vector<uint32_t> sortedHooks = hooks;
		std::sort( sortedHooks.begin(), sortedHooks.end() );
		o << "\n// Functions the host provides (docs/RECOMP.md, \"Subset modules\").\n";
		for ( uint32_t a : sortedHooks ) {
			std::string h = Hex8( a );
			o << "PPC_FUNC(sub_" << h << ") { qaa_module_indirect_miss(ctx, base, 0x" << h << "); }\n";
		}
	}

	auto emitEmbedded = [&]( const char *var, const char *fname ) {
		o << "\nalignas(16) static const unsigned char " << var << "[] = {\n";
		o << "#if defined(__has_embed)\n";
		o << "#embed \"" << fname << "\"\n";
		o << "#else\n";
		o << "#include \"" << fname << ".inc\"\n";
		o << "#endif\n";
		o << "};\n";
	};
	emitEmbedded( "qaa_image", "image.bin" );
	emitEmbedded( "qaa_xex_header", "xex_header.bin" );

	o << "\nstatic const qaa::ModuleImport qaa_imports[] = {\n";
	for ( const ModuleImport &imp : img.imports ) {
		o << "\t{ " << CStringLiteral( imp.library ) << ", 0x" << Hex3( imp.ordinal ) << ", "
		  << ( imp.isVariable ? "qaa::IMPORT_VARIABLE" : "qaa::IMPORT_FUNCTION" )
		  << ", 0x" << Hex8( imp.slot ) << ", 0x" << Hex8( imp.thunk ) << ", "
		  << CStringLiteral( imp.name ) << " },\n";
	}
	if ( img.imports.empty() ) {
		o << "\t{ nullptr, 0, 0, 0, 0, nullptr },\n";
	}
	o << "};\n\nstatic const uint32_t qaa_exports[] = {\n";
	for ( uint32_t ord = 1; ord <= nexp; ord++ ) {
		auto it = img.exports.find( ord );
		uint32_t val = ( it != img.exports.end() ) ? it->second : 0u;
		o << "\t0x" << Hex8( val ) << ",\n";
	}
	if ( nexp == 0 ) {
		o << "\t0,\n";
	}
	o << "};\n";

	/* Guest exception dispatch tables */
	std::unordered_map<uint32_t, uint32_t> pdataLen;
	for ( const PdataEntry &pd : img.pdata ) {
		pdataLen[pd.begin] = pd.length;
	}
	std::vector<const SehFunctionRecord *> sortedSeh;
	sortedSeh.reserve( analysis.seh.size() );
	for ( const SehFunctionRecord &s : analysis.seh ) {
		sortedSeh.push_back( &s );
	}
	std::sort( sortedSeh.begin(), sortedSeh.end(), []( const SehFunctionRecord *a, const SehFunctionRecord *b ) {
		return a->function < b->function;
	} );

	std::vector<std::string> scopeRows;
	std::vector<std::string> funcRows;
	for ( const SehFunctionRecord *s : sortedSeh ) {
		uint32_t len = 0;
		auto it = pdataLen.find( s->function );
		if ( it != pdataLen.end() ) {
			len = it->second;
		}
		std::ostringstream fr;
		fr << "\t{ 0x" << Hex8( s->function ) << ", 0x" << Hex8( s->function + len )
		   << ", " << scopeRows.size() << "u, " << s->scopes.size() << "u },";
		funcRows.push_back( fr.str() );
		for ( const SehScopeRecord &sc : s->scopes ) {
			std::ostringstream sr;
			sr << "\t{ 0x" << Hex8( sc.begin ) << ", 0x" << Hex8( sc.end )
			   << ", 0x" << Hex8( sc.handler ) << ", 0x" << Hex8( sc.target ) << " },";
			scopeRows.push_back( sr.str() );
		}
	}

	std::vector<std::string> siteRows;
	for ( const auto &kv : analysis.sehSites ) {
		siteRows.push_back( "\t{ 0x" + Hex8( kv.first ) + ", 0x" + Hex8( kv.second ) + " }," );
	}

	std::vector<std::string> unwindRows;
	std::vector<std::string> saveRows;
	for ( const auto &kv : analysis.unwind ) {
		const UnwindFunctionRecord &u = kv.second;
		std::ostringstream ur;
		ur << "\t{ 0x" << Hex8( u.function ) << ", 0x" << Hex8( u.end )
		   << ", " << saveRows.size() << "u, " << u.saves.size() << "u },";
		unwindRows.push_back( ur.str() );
		for ( const UnwindSaveRecord &sv : u.saves ) {
			std::ostringstream svr;
			svr << "\t{ " << ( sv.isFpr ? "qaa::UNWIND_FPR" : "qaa::UNWIND_GPR" )
				<< ", " << sv.reg << "u, " << sv.offset << " },";
			saveRows.push_back( svr.str() );
		}
	}

	auto emitTable = [&]( const char *ctype, const char *tname, const std::vector<std::string> &rows, const char *empty ) {
		o << "\nstatic const " << ctype << " " << tname << "[] = {\n";
		if ( rows.empty() ) {
			o << "\t" << empty << ",\n";
		} else {
			for ( const std::string &r : rows ) {
				o << r << "\n";
			}
		}
		o << "};\n";
	};
	emitTable( "qaa::SehScope", "qaa_seh_scopes", scopeRows, "{ 0, 0, 0, 0 }" );
	emitTable( "qaa::SehFunction", "qaa_seh_functions", funcRows, "{ 0, 0, 0, 0 }" );
	emitTable( "qaa::SehSite", "qaa_seh_sites", siteRows, "{ 0, 0 }" );
	emitTable( "qaa::UnwindFunction", "qaa_unwind_functions", unwindRows, "{ 0, 0, 0, 0 }" );
	emitTable( "qaa::UnwindSave", "qaa_unwind_saves", saveRows, "{ 0, 0, 0 }" );

	o << "\nuint32_t (*qaa_module_seh_resume)(PPCContext &ctx, uint8_t *base, uint32_t site);\n\n";
	o << "static void qaa_bind(const qaa::ModuleHost *host) {\n";
	o << "\tqaa_module_seh_resume = host->seh_resume;\n";
	o << "\tqaa_module_func_pages = host->func_pages;\n";
	o << "\tqaa_module_indirect_miss = host->indirect_miss;\n";
	o << "\tqaa_module_trap = host->trap;\n";
	o << "\tqaa_kernel_call = host->kernel_call;\n";
	o << "}\n\n";
	/*
	 * File-scope constant descriptor: PpcConfigFlags() is constexpr, so
	 * qaa_module_desc lives in constant static data with no runtime guard
	 * (__cxa_guard_acquire) or dynamic initializer (.init_array/.CRT$XCU).
	 */
	o << "static const qaa::ModuleDesc qaa_module_desc = {\n";
	o << "\tQAA_MODULE_ABI_VERSION,\n";
	o << "\t(uint32_t)sizeof(PPCContext),\n";
	o << "\tqaa::PpcConfigFlags(),\n";
	o << "\t" << CStringLiteral( modName ) << ",\n";
	o << "\t" << CStringLiteral( img.originalName ) << ",\n";
	o << "\t" << CStringLiteral( recompilerId ) << ",\n";
	o << "\t0x" << Hex8( img.base ) << ",\n";
	o << "\t0x" << Hex8( img.size ) << ",\n";
	o << "\t0x" << Hex8( runEntry ? img.entry : 0u ) << ",\n";
	o << "\t(uint32_t)sizeof(qaa_image),\n";
	o << "\tqaa_image,\n";
	o << "\treinterpret_cast<const qaa::FuncMapping *>(PPCFuncMappings),\n";
	o << "\tqaa_imports,\n";
	o << "\t" << img.imports.size() << "u,\n";
	o << "\tqaa_exports,\n";
	o << "\t" << nexp << "u,\n";
	o << "\tqaa_bind,\n";
	o << "\t" << ( img.rawHeader.empty() ? "nullptr" : "qaa_xex_header" ) << ",\n";
	o << "\t" << ( img.rawHeader.empty() ? 0u : img.rawHeader.size() ) << "u,\n";
	o << "\tqaa_seh_functions,\n";
	o << "\t" << funcRows.size() << "u,\n";
	o << "\tqaa_seh_scopes,\n";
	o << "\tqaa_seh_sites,\n";
	o << "\t" << siteRows.size() << "u,\n";
	o << "\tqaa_unwind_functions,\n";
	o << "\t" << unwindRows.size() << "u,\n";
	o << "\tqaa_unwind_saves,\n";
	o << "};\n\n";
	o << "QAA_MODULE_EXPORT const qaa::ModuleDesc *qaa_module_describe(void) {\n";
	o << "\treturn &qaa_module_desc;\n";
	o << "}\n";

	outGlueCpp = outDir / "qaa_module_glue.cpp";
	return WriteTextIfChanged( outGlueCpp, o.str(), error );
}

} // namespace qaa_setup
