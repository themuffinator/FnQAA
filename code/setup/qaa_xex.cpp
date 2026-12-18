/*
===========================================================================
FnQAA: Xbox 360 XEX2 image decoder and PE/import/export parser.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_xex.h"
#include "qaa_aes.h"

#include "../qaa/qaa_lzx.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace qaa_setup {

namespace {

constexpr uint8_t kRetailKey[16] = {
	0x20, 0xB1, 0x85, 0xA5, 0x9D, 0x28, 0xFD, 0xC3,
	0x40, 0x58, 0x3F, 0xBB, 0x08, 0x96, 0xBF, 0x91,
};
constexpr uint8_t kDevkitKey[16] = {};

uint16_t RdBE16( const uint8_t *p ) {
	return static_cast<uint16_t>( ( static_cast<uint16_t>( p[0] ) << 8 ) | p[1] );
}

uint32_t RdBE32( const uint8_t *p ) {
	return ( static_cast<uint32_t>( p[0] ) << 24 ) |
		( static_cast<uint32_t>( p[1] ) << 16 ) |
		( static_cast<uint32_t>( p[2] ) << 8 ) |
		static_cast<uint32_t>( p[3] );
}

uint16_t RdLE16( const uint8_t *p ) {
	return static_cast<uint16_t>( p[0] | ( static_cast<uint16_t>( p[1] ) << 8 ) );
}

uint32_t RdLE32( const uint8_t *p ) {
	return static_cast<uint32_t>( p[0] ) |
		( static_cast<uint32_t>( p[1] ) << 8 ) |
		( static_cast<uint32_t>( p[2] ) << 16 ) |
		( static_cast<uint32_t>( p[3] ) << 24 );
}

bool ReadWholeFile( const std::filesystem::path &path, std::vector<uint8_t> &out, std::string &error ) {
	std::ifstream f( path, std::ios::binary | std::ios::ate );
	if ( !f ) {
		error = "could not open file: " + path.u8string();
		return false;
	}
	std::streamoff sz = f.tellg();
	if ( sz < 0 ) {
		error = "could not determine file size: " + path.u8string();
		return false;
	}
	out.resize( static_cast<size_t>( sz ) );
	f.seekg( 0, std::ios::beg );
	if ( sz > 0 && !f.read( reinterpret_cast<char *>( out.data() ), sz ) ) {
		error = "failed reading file: " + path.u8string();
		return false;
	}
	return true;
}

bool DecompressXex( const uint8_t *data, size_t dataSize, uint16_t comp,
	const std::vector<uint8_t> &info, uint32_t imageSize, std::vector<uint8_t> &out, std::string &error ) {
	out.clear();
	if ( comp == 0 ) {
		size_t n = std::min<size_t>( dataSize, imageSize );
		out.assign( data, data + n );
		return true;
	}
	if ( comp == 1 ) {
		size_t p = 0;
		for ( size_t i = 8; i + 8 <= info.size(); i += 8 ) {
			uint32_t dsize = RdBE32( info.data() + i );
			uint32_t zsize = RdBE32( info.data() + i + 4 );
			if ( p + dsize > dataSize ) {
				error = "XEX basic compression block exceeds payload";
				return false;
			}
			out.insert( out.end(), data + p, data + p + dsize );
			out.insert( out.end(), zsize, 0 );
			p += dsize;
		}
		return true;
	}
	if ( comp == 2 ) {
		if ( info.size() < 16 ) {
			error = "truncated XEX normal compression info";
			return false;
		}
		uint32_t window = RdBE32( info.data() + 8 );
		uint32_t blockSize = RdBE32( info.data() + 12 );
		std::vector<uint8_t> stream;
		stream.reserve( dataSize );

		size_t p = 0;
		while ( blockSize != 0 ) {
			if ( blockSize < 24 || p + blockSize > dataSize ) {
				error = "corrupt XEX LZX block size";
				return false;
			}
			size_t nxt = p + blockSize;
			uint32_t nextSize = RdBE32( data + p );
			size_t q = p + 24;
			while ( q + 2 <= nxt ) {
				uint16_t csize = RdBE16( data + q );
				q += 2;
				if ( csize == 0 ) {
					break;
				}
				if ( q + csize > nxt ) {
					error = "XEX LZX chunk exceeds block bounds";
					return false;
				}
				stream.insert( stream.end(), data + q, data + q + csize );
				q += csize;
			}
			p = nxt;
			blockSize = nextSize;
		}

		unsigned bits = 0;
		uint32_t tmp = window;
		while ( tmp > 1 ) {
			tmp >>= 1;
			bits++;
		}
		out.resize( imageSize );
		int err = qaa_lzx_decode_raw( stream.data(), stream.size(), out.data(), out.size(), bits );
		if ( err != 0 ) {
			error = std::string( "XEX LZX decode failed: " ) + qaa_lzx_error( err );
			out.clear();
			return false;
		}
		return true;
	}
	error = "unsupported XEX compression type " + std::to_string( comp );
	return false;
}

std::string Hex3Upper( uint32_t v ) {
	char buf[16];
	std::snprintf( buf, sizeof( buf ), "%03X", v );
	return buf;
}

} // namespace

bool XexFile::LoadFromMemory( std::vector<uint8_t> bytes, std::string &error ) {
	raw = std::move( bytes );
	headers.clear();
	if ( raw.size() < 0x18 || std::memcmp( raw.data(), "XEX2", 4 ) != 0 ) {
		error = "not an XEX2 image";
		return false;
	}
	flags = RdBE32( raw.data() + 4 );
	peOffset = RdBE32( raw.data() + 8 );
	secOffset = RdBE32( raw.data() + 16 );
	uint32_t n = RdBE32( raw.data() + 20 );
	if ( 0x18ull + static_cast<uint64_t>( n ) * 8 > raw.size() ) {
		error = "XEX2 optional header table exceeds file size";
		return false;
	}
	for ( uint32_t i = 0; i < n; i++ ) {
		uint32_t key = RdBE32( raw.data() + 0x18 + i * 8 );
		uint32_t val = RdBE32( raw.data() + 0x18 + i * 8 + 4 );
		headers[key] = val;
	}
	if ( static_cast<uint64_t>( secOffset ) + 0x164 > raw.size() || peOffset > raw.size() ) {
		error = "XEX2 security info or PE offset exceeds file size";
		return false;
	}
	imageSize = RdBE32( raw.data() + secOffset + 4 );
	imageFlags = RdBE32( raw.data() + secOffset + 0x10C );
	loadAddress = RdBE32( raw.data() + secOffset + 0x110 );
	std::memcpy( encKey, raw.data() + secOffset + 0x150, 16 );
	exportTable = RdBE32( raw.data() + secOffset + 0x160 );
	return true;
}

bool XexFile::LoadFromFile( const std::filesystem::path &path, std::string &error ) {
	std::vector<uint8_t> bytes;
	if ( !ReadWholeFile( path, bytes, error ) ) {
		return false;
	}
	return LoadFromMemory( std::move( bytes ), error );
}

std::optional<uint32_t> XexFile::Value( uint32_t key ) const {
	auto it = headers.find( key );
	if ( it == headers.end() ) {
		return std::nullopt;
	}
	return it->second;
}

std::optional<std::vector<uint8_t>> XexFile::Blob( uint32_t key ) const {
	auto it = headers.find( key );
	if ( it == headers.end() ) {
		return std::nullopt;
	}
	uint32_t val = it->second;
	uint32_t low = key & 0xFFu;
	if ( low == 0x00u || low == 0x01u ) {
		std::vector<uint8_t> b( 4 );
		b[0] = static_cast<uint8_t>( val >> 24 );
		b[1] = static_cast<uint8_t>( val >> 16 );
		b[2] = static_cast<uint8_t>( val >> 8 );
		b[3] = static_cast<uint8_t>( val );
		return b;
	}
	if ( low == 0xFFu ) {
		if ( static_cast<uint64_t>( val ) + 4 > raw.size() ) {
			return std::nullopt;
		}
		uint32_t sz = RdBE32( raw.data() + val );
		if ( static_cast<uint64_t>( val ) + sz > raw.size() ) {
			return std::nullopt;
		}
		return std::vector<uint8_t>( raw.begin() + val, raw.begin() + val + sz );
	}
	uint64_t sz = static_cast<uint64_t>( low ) * 4;
	if ( static_cast<uint64_t>( val ) + sz > raw.size() ) {
		return std::nullopt;
	}
	return std::vector<uint8_t>( raw.begin() + val, raw.begin() + val + sz );
}

bool XexFile::DecodeImage( std::vector<uint8_t> &outImage, std::string &error ) const {
	auto info = Blob( 0x000003FFu );
	if ( !info || info->size() < 8 ) {
		error = "XEX2 file format info header missing";
		return false;
	}
	uint16_t enc = RdBE16( info->data() + 4 );
	uint16_t comp = RdBE16( info->data() + 6 );
	const uint8_t *payload = raw.data() + peOffset;
	size_t payloadSize = raw.size() - peOffset;

	if ( enc == 1 ) {
		const uint8_t *keys[2] = { kRetailKey, kDevkitKey };
		std::vector<uint8_t> dec( payloadSize );
		for ( const uint8_t *masterKey : keys ) {
			qaaAes128DecKey_t ecb;
			uint8_t session[16];
			QAA_Aes128InitDecrypt( &ecb, masterKey );
			QAA_Aes128DecryptBlock( &ecb, encKey, session );
			QAA_Aes128CbcDecryptZeroIv( session, payload, dec.data(), payloadSize );

			std::string decompErr;
			if ( DecompressXex( dec.data(), dec.size(), comp, *info, imageSize, outImage, decompErr ) &&
				outImage.size() >= 2 && outImage[0] == 'M' && outImage[1] == 'Z' ) {
				return true;
			}
		}
		error = "could not decrypt XEX2 image (no MZ header)";
		return false;
	}

	if ( !DecompressXex( payload, payloadSize, comp, *info, imageSize, outImage, error ) ) {
		return false;
	}
	return true;
}

std::vector<XexImportLib> XexFile::ImportLibraries() const {
	std::vector<XexImportLib> libs;
	auto b = Blob( 0x000103FFu );
	if ( !b || b->size() < 12 ) {
		return libs;
	}
	uint32_t strSize = RdBE32( b->data() + 4 );
	uint32_t count = RdBE32( b->data() + 8 );
	if ( 12ull + strSize > b->size() ) {
		return libs;
	}

	/* Split string table on NULs and drop empty strings (4-byte padding). */
	std::vector<std::string> names;
	size_t s = 12;
	size_t sEnd = 12 + strSize;
	while ( s < sEnd ) {
		while ( s < sEnd && ( *b )[s] == 0 ) {
			s++;
		}
		size_t start = s;
		while ( s < sEnd && ( *b )[s] != 0 ) {
			s++;
		}
		if ( s > start ) {
			names.emplace_back( reinterpret_cast<const char *>( b->data() + start ), s - start );
		}
	}

	size_t p = sEnd;
	for ( uint32_t i = 0; i < count; i++ ) {
		if ( p + 0x28 > b->size() ) {
			break;
		}
		uint32_t lsize = RdBE32( b->data() + p );
		uint32_t ver = RdBE32( b->data() + p + 0x1C );
		uint16_t nameIdx = RdBE16( b->data() + p + 0x24 );
		uint16_t n = RdBE16( b->data() + p + 0x26 );
		if ( p + 0x28 + static_cast<size_t>( n ) * 4 > b->size() || nameIdx >= names.size() ) {
			break;
		}
		XexImportLib lib;
		lib.name = names[nameIdx];
		lib.version = ver;
		lib.records.reserve( n );
		for ( uint16_t k = 0; k < n; k++ ) {
			lib.records.push_back( RdBE32( b->data() + p + 0x28 + static_cast<size_t>( k ) * 4 ) );
		}
		libs.push_back( std::move( lib ) );
		if ( lsize == 0 ) {
			break;
		}
		p += lsize;
	}
	return libs;
}

bool LoadExportNameTable( const std::filesystem::path &tablePath,
	std::unordered_map<uint32_t, ExportNameInfo> &out, std::string &error ) {
	out.clear();
	std::ifstream f( tablePath );
	if ( !f ) {
		error = "could not open export table: " + tablePath.u8string();
		return false;
	}
	std::string line;
	while ( std::getline( f, line ) ) {
		size_t pos = line.find( "XE_EXPORT(" );
		if ( pos == std::string::npos ) {
			continue;
		}
		size_t open = pos + 10;
		size_t close = line.find( ')', open );
		if ( close == std::string::npos ) {
			continue;
		}
		std::string inner = line.substr( open, close - open );
		std::vector<std::string> fields;
		size_t start = 0;
		while ( start <= inner.size() ) {
			size_t comma = inner.find( ',', start );
			std::string tok = ( comma == std::string::npos ) ? inner.substr( start ) : inner.substr( start, comma - start );
			size_t a = 0;
			while ( a < tok.size() && std::isspace( static_cast<unsigned char>( tok[a] ) ) ) {
				a++;
			}
			size_t b = tok.size();
			while ( b > a && std::isspace( static_cast<unsigned char>( tok[b - 1] ) ) ) {
				b--;
			}
			fields.push_back( tok.substr( a, b - a ) );
			if ( comma == std::string::npos ) {
				break;
			}
			start = comma + 1;
		}
		if ( fields.size() < 4 ) {
			continue;
		}
		if ( fields[1].size() < 3 || ( fields[1][0] != '0' || ( fields[1][1] != 'x' && fields[1][1] != 'X' ) ) ) {
			continue;
		}
		uint32_t ord = static_cast<uint32_t>( std::strtoul( fields[1].c_str(), nullptr, 16 ) );
		ExportNameInfo info;
		info.name = fields[2];
		info.isVariable = ( fields[3] == "kVariable" );
		out[ord] = std::move( info );
	}
	return true;
}

bool ModuleImage::Stored( uint32_t va, uint32_t n ) const {
	if ( va < base ) {
		return false;
	}
	uint64_t off = static_cast<uint64_t>( va - base );
	return off + n <= data.size();
}

uint32_t ModuleImage::U32( uint32_t va ) const {
	if ( !Stored( va, 4 ) ) {
		return 0;
	}
	return RdBE32( data.data() + ( va - base ) );
}

uint16_t ModuleImage::U16( uint32_t va ) const {
	if ( !Stored( va, 2 ) ) {
		return 0;
	}
	return RdBE16( data.data() + ( va - base ) );
}

uint8_t ModuleImage::U8( uint32_t va ) const {
	if ( !Stored( va, 1 ) ) {
		return 0;
	}
	return data[va - base];
}

bool ModuleImage::InCode( uint32_t va ) const {
	for ( const PeSection &s : codeSections ) {
		if ( va >= s.va && va < s.va + s.vsize ) {
			return true;
		}
	}
	return false;
}

const PeSection *ModuleImage::FindSection( const std::string &name ) const {
	for ( const PeSection &s : sections ) {
		if ( s.name == name ) {
			return &s;
		}
	}
	return nullptr;
}

uint32_t ModuleImage::ThunkOf( const std::string &importName ) const {
	for ( const ModuleImport &imp : imports ) {
		if ( imp.name == importName ) {
			return imp.thunk;
		}
	}
	return 0;
}

bool ModuleImage::LoadXex( const std::filesystem::path &xexPath,
	const std::filesystem::path &kernelTablePath, std::string &error ) {
	path = xexPath.u8string();
	XexFile xex;
	if ( !xex.LoadFromFile( xexPath, error ) ) {
		return false;
	}
	rawHeader.assign( xex.raw.begin(), xex.raw.begin() + xex.peOffset );
	if ( !xex.DecodeImage( data, error ) ) {
		return false;
	}

	base = xex.loadAddress;
	if ( auto imgBase = xex.Value( 0x00010201u ) ) {
		base = *imgBase;
	}
	size = xex.imageSize;
	entry = xex.Value( 0x00010100u ).value_or( 0 );

	/* Original PE name */
	originalName = xexPath.filename().u8string();
	if ( auto peName = xex.Blob( 0x000183FFu ); peName && peName->size() > 4 ) {
		size_t end = 4;
		while ( end < peName->size() && ( *peName )[end] != 0 ) {
			end++;
		}
		if ( end > 4 ) {
			originalName.assign( reinterpret_cast<const char *>( peName->data() + 4 ), end - 4 );
		}
	}

	/* Parse PE headers and sections */
	if ( data.size() < 0x40 || data[0] != 'M' || data[1] != 'Z' ) {
		error = "decoded image has no MZ header";
		return false;
	}
	uint32_t lf = RdLE32( data.data() + 0x3C );
	if ( static_cast<uint64_t>( lf ) + 24 > data.size() ) {
		error = "PE header offset out of bounds";
		return false;
	}
	uint16_t nsec = RdLE16( data.data() + lf + 6 );
	uint16_t opt = RdLE16( data.data() + lf + 20 );
	size_t sOff = static_cast<size_t>( lf ) + 24 + opt;
	if ( sOff + static_cast<size_t>( nsec ) * 40 > data.size() ) {
		error = "PE section table out of bounds";
		return false;
	}

	sections.clear();
	codeSections.clear();
	for ( uint16_t i = 0; i < nsec; i++ ) {
		const uint8_t *p = data.data() + sOff + static_cast<size_t>( i ) * 40;
		size_t nameLen = 8;
		while ( nameLen > 0 && p[nameLen - 1] == 0 ) {
			nameLen--;
		}
		PeSection sec;
		sec.name.assign( reinterpret_cast<const char *>( p ), nameLen );
		sec.vsize = RdLE32( p + 8 );
		sec.va = base + RdLE32( p + 12 );
		sec.rsize = RdLE32( p + 16 );
		sec.flags = RdLE32( p + 36 );
		if ( sec.IsCode() ) {
			codeSections.push_back( sec );
		}
		sections.push_back( std::move( sec ) );
	}

	/* Parse .pdata */
	pdata.clear();
	prolog.clear();
	if ( const PeSection *pd = FindSection( ".pdata" ) ) {
		uint32_t count = pd->vsize / 8;
		for ( uint32_t i = 0; i < count; i++ ) {
			uint32_t addr = pd->va + 8 * i;
			if ( !Stored( addr, 8 ) ) {
				break;
			}
			uint32_t begin = U32( addr );
			uint32_t info = U32( addr + 4 );
			if ( begin == 0 ) {
				continue;
			}
			PdataEntry e;
			e.begin = begin;
			e.length = ( ( info >> 8 ) & 0x3FFFFFu ) * 4;
			e.exceptionFlag = ( info >> 31 ) != 0;
			pdata.push_back( e );
			prolog[begin] = info & 0xFFu;
		}
		std::sort( pdata.begin(), pdata.end(), []( const PdataEntry &a, const PdataEntry &b ) {
			if ( a.begin != b.begin ) {
				return a.begin < b.begin;
			}
			if ( a.length != b.length ) {
				return a.length < b.length;
			}
			return a.exceptionFlag < b.exceptionFlag;
		} );
	}

	/* Parse imports */
	std::unordered_map<uint32_t, ExportNameInfo> krnlNames;
	std::unordered_map<uint32_t, ExportNameInfo> xamNames;
	if ( !kernelTablePath.empty() ) {
		if ( !LoadExportNameTable( kernelTablePath, krnlNames, error ) ) {
			return false;
		}
		std::filesystem::path xamPath = kernelTablePath.parent_path() / "xam_table.inc";
		if ( std::filesystem::exists( xamPath ) ) {
			std::string xamErr;
			LoadExportNameTable( xamPath, xamNames, xamErr );
		}
	}

	imports.clear();
	for ( const XexImportLib &lib : xex.ImportLibraries() ) {
		std::unordered_map<uint32_t, size_t> byOrd;
		for ( uint32_t rec : lib.records ) {
			uint32_t w = U32( rec );
			uint32_t kind = w >> 24;
			uint32_t ordinal = w & 0xFFFFu;
			auto it = byOrd.find( ordinal );
			size_t idx = 0;
			if ( it == byOrd.end() ) {
				ModuleImport imp;
				imp.library = lib.name;
				imp.ordinal = ordinal;
				if ( lib.name == "xboxkrnl.exe" ) {
					auto ni = krnlNames.find( ordinal );
					if ( ni != krnlNames.end() ) {
						imp.name = ni->second.name;
						imp.isVariable = ni->second.isVariable;
					}
				} else if ( lib.name == "xam.xex" ) {
					auto ni = xamNames.find( ordinal );
					if ( ni != xamNames.end() ) {
						imp.name = ni->second.name;
						imp.isVariable = ni->second.isVariable;
					}
				}
				idx = imports.size();
				byOrd[ordinal] = idx;
				imports.push_back( std::move( imp ) );
			} else {
				idx = it->second;
			}
			if ( kind == 0 ) {
				imports[idx].slot = rec;
			} else {
				imports[idx].thunk = rec;
			}
		}
	}
	for ( ModuleImport &imp : imports ) {
		if ( imp.name.empty() ) {
			size_t dot = imp.library.find( '.' );
			std::string stem = ( dot == std::string::npos ) ? imp.library : imp.library.substr( 0, dot );
			imp.name = stem + "_" + Hex3Upper( imp.ordinal );
			imp.isVariable = ( imp.thunk == 0 );
		}
	}

	/* Parse XEX export table */
	exports.clear();
	exportTable.reset();
	if ( xex.exportTable != 0 ) {
		uint32_t addr = xex.exportTable;
		uint32_t imgHi = U32( addr + 32 ) << 16;
		uint32_t count = U32( addr + 36 );
		uint32_t ordBase = U32( addr + 40 );
		if ( count <= 0x1000u ) {
			for ( uint32_t i = 0; i < count; i++ ) {
				uint32_t off = U32( addr + 44 + 4 * i );
				if ( off != 0 ) {
					exports[ordBase + i] = imgHi + off;
				}
			}
			exportTable = std::make_pair( addr, 44u + 4u * count );
		}
	}

	return true;
}

} // namespace qaa_setup
