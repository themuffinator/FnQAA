/*
===========================================================================
FnQAA: Unit tests for native fnqaa-setup components on synthetic data.

Covers:
  - AES-128 ECB and CBC zero-IV decryption (FIPS-197 vectors)
  - SHA-256 hashing (FIPS-180-4 vectors)
  - ZIP reading/extraction (STORE & DEFLATE), CRC-32, path-traversal guards
  - QAA STFS & XBLA zip discovery and atomic unpacking
  - PowerPC static analysis (jump tables, boundaries, chunks, SEH, decoder)
  - Subset JSON config parsing and generated C++ subsetting

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_aes.h"
#include "qaa_package_find.h"
#include "qaa_ppc_analyse.h"
#include "qaa_zip.h"

#include <zlib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#define CHECK( expr )                                                                            \
	do {                                                                                         \
		if ( !( expr ) ) {                                                                       \
			std::fprintf( stderr, "CHECK FAILED (%s:%d): %s\n", __FILE__, __LINE__, #expr );     \
			std::exit( 1 );                                                                      \
		}                                                                                        \
	} while ( 0 )

namespace {

using namespace qaa_setup;

std::vector<uint8_t> HexBytes( const char *hex ) {
	std::vector<uint8_t> out;
	auto val = []( char c ) -> uint8_t {
		if ( c >= '0' && c <= '9' ) return static_cast<uint8_t>( c - '0' );
		if ( c >= 'a' && c <= 'f' ) return static_cast<uint8_t>( c - 'a' + 10 );
		if ( c >= 'A' && c <= 'F' ) return static_cast<uint8_t>( c - 'A' + 10 );
		return 0;
	};
	for ( size_t i = 0; hex[i] && hex[i + 1]; i += 2 ) {
		out.push_back( static_cast<uint8_t>( ( val( hex[i] ) << 4 ) | val( hex[i + 1] ) ) );
	}
	return out;
}

void TestAes128() {
	/* FIPS-197 Appendix B */
	{
		auto key = HexBytes( "2b7e151628aed2a6abf7158809cf4f3c" );
		auto pt  = HexBytes( "3243f6a8885a308d313198a2e0370734" );
		auto ct  = HexBytes( "3925841d02dc09fbdc118597196a0b32" );
		qaaAes128DecKey_t ctx;
		QAA_Aes128InitDecrypt( &ctx, key.data() );
		uint8_t out[16];
		QAA_Aes128DecryptBlock( &ctx, ct.data(), out );
		CHECK( std::memcmp( out, pt.data(), 16 ) == 0 );
	}
	/* FIPS-197 Appendix C.1 */
	{
		auto key = HexBytes( "000102030405060708090a0b0c0d0e0f" );
		auto pt  = HexBytes( "00112233445566778899aabbccddeeff" );
		auto ct  = HexBytes( "69c4e0d86a7b0430d8cdb78070b4c55a" );
		qaaAes128DecKey_t ctx;
		QAA_Aes128InitDecrypt( &ctx, key.data() );
		uint8_t out[16];
		QAA_Aes128DecryptBlock( &ctx, ct.data(), out );
		CHECK( std::memcmp( out, pt.data(), 16 ) == 0 );
	}
	/* CBC zero-IV with 2 blocks + 3 trailing bytes (in-place) */
	{
		auto key = HexBytes( "000102030405060708090a0b0c0d0e0f" );
		auto pt0 = HexBytes( "00112233445566778899aabbccddeeff" );
		auto ct0 = HexBytes( "69c4e0d86a7b0430d8cdb78070b4c55a" );
		/* Second block ciphertext == ct0 -> plaintext = pt0 ^ ct0 */
		std::vector<uint8_t> buf;
		buf.insert( buf.end(), ct0.begin(), ct0.end() );
		buf.insert( buf.end(), ct0.begin(), ct0.end() );
		buf.push_back( 0xAA );
		buf.push_back( 0xBB );
		buf.push_back( 0xCC );

		QAA_Aes128CbcDecryptZeroIv( key.data(), buf.data(), buf.data(), buf.size() );
		CHECK( std::memcmp( buf.data(), pt0.data(), 16 ) == 0 );
		for ( int i = 0; i < 16; i++ ) {
			CHECK( buf[16 + i] == ( pt0[i] ^ ct0[i] ) );
		}
		CHECK( buf[32] == 0xAA && buf[33] == 0xBB && buf[34] == 0xCC );
	}
}

std::string Sha256Str( const std::string &s ) {
	qaaSha256_t ctx;
	uint8_t digest[32];
	char hex[65];
	QAA_Sha256Init( &ctx );
	QAA_Sha256Update( &ctx, s.data(), s.size() );
	QAA_Sha256Final( &ctx, digest );
	QAA_Sha256Hex( digest, hex );
	return hex;
}

void TestSha256() {
	CHECK( Sha256Str( "" ) ==
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" );
	CHECK( Sha256Str( "abc" ) ==
		"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" );
	CHECK( Sha256Str( "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq" ) ==
		"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" );
	/* Multi-chunk streaming test */
	qaaSha256_t ctx;
	QAA_Sha256Init( &ctx );
	std::string chunk( 1000, 'a' );
	for ( int i = 0; i < 1000; i++ ) {
		QAA_Sha256Update( &ctx, chunk.data(), chunk.size() );
	}
	uint8_t digest[32];
	char hex[65];
	QAA_Sha256Final( &ctx, digest );
	QAA_Sha256Hex( digest, hex );
	CHECK( std::string( hex ) ==
		"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" );
}

/* Minimal synthetic ZIP writer for unit testing STORE and DEFLATE. */
struct SyntheticZipItem {
	std::string name;
	std::vector<uint8_t> data;
	bool deflate = false;
};

void AppendLE16( std::vector<uint8_t> &v, uint16_t x ) {
	v.push_back( static_cast<uint8_t>( x & 0xFF ) );
	v.push_back( static_cast<uint8_t>( x >> 8 ) );
}

void AppendLE32( std::vector<uint8_t> &v, uint32_t x ) {
	v.push_back( static_cast<uint8_t>( x & 0xFF ) );
	v.push_back( static_cast<uint8_t>( ( x >> 8 ) & 0xFF ) );
	v.push_back( static_cast<uint8_t>( ( x >> 16 ) & 0xFF ) );
	v.push_back( static_cast<uint8_t>( x >> 24 ) );
}

void WriteSyntheticZip( const std::filesystem::path &path, const std::vector<SyntheticZipItem> &items ) {
	std::vector<uint8_t> out;
	std::vector<uint8_t> cd;

	for ( const auto &it : items ) {
		uint32_t crc = static_cast<uint32_t>( crc32( 0L, it.data.data(), static_cast<uInt>( it.data.size() ) ) );
		std::vector<uint8_t> payload = it.data;
		uint16_t method = 0;

		if ( it.deflate ) {
			method = 8;
			z_stream zs {};
			CHECK( deflateInit2( &zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY ) == Z_OK );
			payload.resize( deflateBound( &zs, static_cast<uLong>( it.data.size() ) ) + 16 );
			zs.next_in = const_cast<Bytef *>( it.data.data() );
			zs.avail_in = static_cast<uInt>( it.data.size() );
			zs.next_out = payload.data();
			zs.avail_out = static_cast<uInt>( payload.size() );
			CHECK( deflate( &zs, Z_FINISH ) == Z_STREAM_END );
			payload.resize( zs.total_out );
			deflateEnd( &zs );
		}

		uint32_t lhOffset = static_cast<uint32_t>( out.size() );
		/* Local file header */
		AppendLE32( out, 0x04034B50u );
		AppendLE16( out, 20 );
		AppendLE16( out, 0 );
		AppendLE16( out, method );
		AppendLE16( out, 0 );
		AppendLE16( out, 0 );
		AppendLE32( out, crc );
		AppendLE32( out, static_cast<uint32_t>( payload.size() ) );
		AppendLE32( out, static_cast<uint32_t>( it.data.size() ) );
		AppendLE16( out, static_cast<uint16_t>( it.name.size() ) );
		AppendLE16( out, 0 );
		out.insert( out.end(), it.name.begin(), it.name.end() );
		out.insert( out.end(), payload.begin(), payload.end() );

		/* Central directory header */
		AppendLE32( cd, 0x02014B50u );
		AppendLE16( cd, 20 );
		AppendLE16( cd, 20 );
		AppendLE16( cd, 0 );
		AppendLE16( cd, method );
		AppendLE16( cd, 0 );
		AppendLE16( cd, 0 );
		AppendLE32( cd, crc );
		AppendLE32( cd, static_cast<uint32_t>( payload.size() ) );
		AppendLE32( cd, static_cast<uint32_t>( it.data.size() ) );
		AppendLE16( cd, static_cast<uint16_t>( it.name.size() ) );
		AppendLE16( cd, 0 );
		AppendLE16( cd, 0 );
		AppendLE16( cd, 0 );
		AppendLE16( cd, 0 );
		AppendLE32( cd, 0 );
		AppendLE32( cd, lhOffset );
		cd.insert( cd.end(), it.name.begin(), it.name.end() );
	}

	uint32_t cdOffset = static_cast<uint32_t>( out.size() );
	out.insert( out.end(), cd.begin(), cd.end() );
	/* EOCD */
	AppendLE32( out, 0x06054B50u );
	AppendLE16( out, 0 );
	AppendLE16( out, 0 );
	AppendLE16( out, static_cast<uint16_t>( items.size() ) );
	AppendLE16( out, static_cast<uint16_t>( items.size() ) );
	AppendLE32( out, static_cast<uint32_t>( cd.size() ) );
	AppendLE32( out, cdOffset );
	AppendLE16( out, 0 );

	std::filesystem::create_directories( path.parent_path() );
	std::ofstream f( path, std::ios::binary | std::ios::trunc );
	f.write( reinterpret_cast<const char *>( out.data() ), static_cast<std::streamsize>( out.size() ) );
	CHECK( f.good() );
}

void TestZipAndDiscovery( const std::filesystem::path &tmpRoot ) {
	/* Path traversal guard */
	std::filesystem::path rel;
	CHECK( ZipArchive::SafeRelativePath( "foo/bar.txt", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "../evil.txt", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "a/../../evil.txt", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "/abs/path", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "\\abs\\path", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "C:/evil", rel ) );
	CHECK( !ZipArchive::SafeRelativePath( "a/b:stream", rel ) );

	/* STORE + DEFLATE roundtrip */
	std::string text1 = "Hello FnQAA stored entry!";
	std::string text2( 4096, 'Z' );
	for ( size_t i = 0; i < text2.size(); i += 17 ) {
		text2[i] = static_cast<char>( 'A' + ( i % 26 ) );
	}
	std::filesystem::path zpath = tmpRoot / "roundtrip.zip";
	WriteSyntheticZip( zpath, {
		{ "dir/stored.txt", std::vector<uint8_t>( text1.begin(), text1.end() ), false },
		{ "dir/deflated.txt", std::vector<uint8_t>( text2.begin(), text2.end() ), true },
	} );

	ZipArchive zip;
	std::string err;
	CHECK( zip.Open( zpath, err ) );
	CHECK( zip.Entries().size() == 2 );
	std::vector<uint8_t> mem;
	CHECK( zip.ExtractToMemory( zip.Entries()[0], mem, err ) );
	CHECK( std::string( mem.begin(), mem.end() ) == text1 );
	CHECK( zip.ExtractToMemory( zip.Entries()[1], mem, err ) );
	CHECK( std::string( mem.begin(), mem.end() ) == text2 );

	std::filesystem::path extDir = tmpRoot / "extracted";
	CHECK( zip.ExtractAll( extDir, err ) );
	CHECK( std::filesystem::is_regular_file( extDir / "dir" / "stored.txt" ) );
	CHECK( std::filesystem::is_regular_file( extDir / "dir" / "deflated.txt" ) );

	/* Package discovery (mirrors tests/release_scripts_tests.py) */
	auto makeStfsHead = []( uint32_t contentType, uint32_t titleId ) {
		std::vector<uint8_t> h( 0x1000, 0 );
		std::memcpy( h.data(), "LIVE", 4 );
		h[0x344] = static_cast<uint8_t>( contentType >> 24 );
		h[0x345] = static_cast<uint8_t>( contentType >> 16 );
		h[0x346] = static_cast<uint8_t>( contentType >> 8 );
		h[0x347] = static_cast<uint8_t>( contentType );
		h[0x360] = static_cast<uint8_t>( titleId >> 24 );
		h[0x361] = static_cast<uint8_t>( titleId >> 16 );
		h[0x362] = static_cast<uint8_t>( titleId >> 8 );
		h[0x363] = static_cast<uint8_t>( titleId );
		return h;
	};
	auto writeBytes = []( const std::filesystem::path &p, const std::vector<uint8_t> &b ) {
		std::filesystem::create_directories( p.parent_path() );
		std::ofstream f( p, std::ios::binary | std::ios::trunc );
		f.write( reinterpret_cast<const char *>( b.data() ), static_cast<std::streamsize>( b.size() ) );
	};

	auto validHead = makeStfsHead( 0x000D0000u, 0x584108C8u );
	auto saveHead  = makeStfsHead( 0x00000001u, 0x584108C8u );
	auto otherHead = makeStfsHead( 0x000D0000u, 0x12345678u );

	/* Skip saves & other titles */
	std::filesystem::path dSkip = tmpRoot / "disc_skip";
	writeBytes( dSkip / "Content" / "E0000ABCDEF00000" / "584108C8" / "00000001" / "save", saveHead );
	writeBytes( dSkip / "other", otherHead );
	CHECK( FindQaaPackage( { dSkip } ).kind == PackageKind::None );

	/* Direct, 584108C8/000D0000, and Content/<profile>/584108C8/000D0000 layouts */
	const std::vector<std::filesystem::path> layouts = {
		std::filesystem::path( "584108C8" ) / "000D0000" / "PKGFILE",
		std::filesystem::path( "Content" ) / "0000000000000000" / "584108C8" / "000D0000" / "PKGFILE",
		std::filesystem::path( "PKGFILE" ),
	};
	for ( size_t i = 0; i < layouts.size(); i++ ) {
		std::filesystem::path root = tmpRoot / ( "disc_ok_" + std::to_string( i ) );
		std::filesystem::path target = root / layouts[i];
		writeBytes( target, validHead );
		FoundPackage fp = FindQaaPackage( { root } );
		CHECK( fp.kind == PackageKind::Package );
		CHECK( fp.path == target );
	}

	/* XBLA zip discovery & atomic unpack */
	std::filesystem::path dZip = tmpRoot / "disc_zip";
	std::filesystem::path xblaZip = dZip / "Quake Arena Arcade (World) (XBLA).zip";
	WriteSyntheticZip( xblaZip, { { "584108C8/000D0000/PKGFILE", validHead, true } } );
	FoundPackage fz = FindQaaPackage( { dZip } );
	CHECK( fz.kind == PackageKind::Zip );
	CHECK( fz.path == xblaZip );

	std::filesystem::path unpacked;
	CHECK( UnpackPackageZip( xblaZip, tmpRoot / "rel", unpacked, err ) );
	CHECK( IsQaaPackage( unpacked ) );
	CHECK( unpacked == tmpRoot / "rel" / "584108C8" / "000D0000" / "PKGFILE" );
	/* Second call is an idempotent no-op */
	std::filesystem::path unpacked2;
	CHECK( UnpackPackageZip( xblaZip, tmpRoot / "rel", unpacked2, err ) );
	CHECK( unpacked2 == unpacked );
}

/* ---- Synthetic PowerPC analysis tests (port of tools/recomp/tests/test_analyse.py) ---- */

constexpr uint32_t kBase = 0x82000000u;
constexpr uint32_t kRdata = kBase + 0x1000u;
constexpr uint32_t kText = kBase + 0x2000u;

uint32_t Lis( uint32_t rd, uint32_t imm ) { return ( 15u << 26 ) | ( rd << 21 ) | ( imm & 0xFFFFu ); }
uint32_t Addi( uint32_t rd, uint32_t ra, int32_t imm ) {
	return ( 14u << 26 ) | ( rd << 21 ) | ( ra << 16 ) | ( static_cast<uint32_t>( imm ) & 0xFFFFu );
}
uint32_t Li( uint32_t rd, int32_t imm ) { return Addi( rd, 0, imm ); }
uint32_t Rlwinm( uint32_t ra, uint32_t rs, uint32_t sh, uint32_t mb, uint32_t me ) {
	return ( 21u << 26 ) | ( rs << 21 ) | ( ra << 16 ) | ( sh << 11 ) | ( mb << 6 ) | ( me << 1 );
}
uint32_t Slwi( uint32_t ra, uint32_t rs, uint32_t n ) { return Rlwinm( ra, rs, n, 0, 31 - n ); }
uint32_t X31( uint32_t rd, uint32_t ra, uint32_t rb, uint32_t xo ) {
	return ( 31u << 26 ) | ( rd << 21 ) | ( ra << 16 ) | ( rb << 11 ) | ( xo << 1 );
}
uint32_t Lwzx( uint32_t rd, uint32_t ra, uint32_t rb ) { return X31( rd, ra, rb, 23 ); }
uint32_t Lhzx( uint32_t rd, uint32_t ra, uint32_t rb ) { return X31( rd, ra, rb, 279 ); }
uint32_t Lbzx( uint32_t rd, uint32_t ra, uint32_t rb ) { return X31( rd, ra, rb, 87 ); }
uint32_t Add( uint32_t rd, uint32_t ra, uint32_t rb ) { return X31( rd, ra, rb, 266 ); }
uint32_t Lwz( uint32_t rd, uint32_t ra, int32_t d ) {
	return ( 32u << 26 ) | ( rd << 21 ) | ( ra << 16 ) | ( static_cast<uint32_t>( d ) & 0xFFFFu );
}
uint32_t Mtctr( uint32_t rs ) { return 0x7C0903A6u | ( rs << 21 ); }
uint32_t Cmplwi( uint32_t crf, uint32_t ra, uint32_t imm ) {
	return ( 10u << 26 ) | ( crf << 23 ) | ( ra << 16 ) | ( imm & 0xFFFFu );
}
uint32_t Std( uint32_t rs, int32_t d ) {
	return ( 62u << 26 ) | ( rs << 21 ) | ( 1u << 16 ) | ( static_cast<uint32_t>( d ) & 0xFFFCu );
}
uint32_t Stwu( int32_t d ) {
	return ( 37u << 26 ) | ( 1u << 21 ) | ( 1u << 16 ) | ( static_cast<uint32_t>( d ) & 0xFFFFu );
}

struct MiniAsm {
	uint32_t at = kText;
	std::vector<uint32_t> words;

	uint32_t Pc() const { return at + 4u * static_cast<uint32_t>( words.size() ); }
	void Emit( std::initializer_list<uint32_t> ws ) { words.insert( words.end(), ws.begin(), ws.end() ); }
	void Bgt( uint32_t crf, uint32_t target ) {
		uint32_t off = ( target - Pc() ) & 0xFFFCu;
		words.push_back( ( 16u << 26 ) | ( 12u << 21 ) | ( ( 4u * crf + 1u ) << 16 ) | off );
	}
	void B( uint32_t target, bool link = false ) {
		uint32_t off = ( target - Pc() ) & 0x03FFFFFCu;
		words.push_back( ( 18u << 26 ) | off | ( link ? 1u : 0u ) );
	}
};

std::vector<uint8_t> Be32Words( const std::vector<uint32_t> &vs ) {
	std::vector<uint8_t> b;
	for ( uint32_t v : vs ) {
		b.push_back( static_cast<uint8_t>( v >> 24 ) );
		b.push_back( static_cast<uint8_t>( v >> 16 ) );
		b.push_back( static_cast<uint8_t>( v >> 8 ) );
		b.push_back( static_cast<uint8_t>( v ) );
	}
	return b;
}

ModuleImage MakeSyntheticImage( const std::vector<uint32_t> &textWords,
	const std::vector<uint8_t> &rdata = {},
	const std::vector<PdataEntry> &pdata = {} ) {
	ModuleImage img;
	img.path = "synthetic";
	img.originalName = "synthetic.dll";
	img.base = kBase;
	img.size = 0x8000u;
	img.data.assign( 0x4000u, 0 );
	img.data[0] = 'M';
	img.data[1] = 'Z';
	if ( !rdata.empty() ) {
		std::memcpy( img.data.data() + ( kRdata - kBase ), rdata.data(), rdata.size() );
	}
	for ( size_t i = 0; i < textWords.size(); i++ ) {
		size_t off = ( kText - kBase ) + 4 * i;
		uint32_t w = textWords[i];
		img.data[off + 0] = static_cast<uint8_t>( w >> 24 );
		img.data[off + 1] = static_cast<uint8_t>( w >> 16 );
		img.data[off + 2] = static_cast<uint8_t>( w >> 8 );
		img.data[off + 3] = static_cast<uint8_t>( w );
	}
	PeSection sRdata { ".rdata", kRdata, 0x1000u, 0x1000u, 0x40000040u };
	PeSection sText { ".text", kText, 4u * static_cast<uint32_t>( textWords.size() ),
		4u * static_cast<uint32_t>( textWords.size() ), 0x60000020u };
	img.sections = { sRdata, sText };
	img.codeSections = { sText };
	img.pdata = pdata;
	return img;
}

void TestPpcAnalysis( const std::filesystem::path &tmpRoot ) {
	/* Decoder tests */
	CHECK( ppc::BTarget( 0x4BFFFFFCu, 0x1000u ) == 0xFFCu );
	CHECK( ppc::BcTarget( 0x4199008Cu, 0x88032BC4u ) == 0x88032C50u );
	CHECK( ppc::IsTerminator( ppc::kBlr ) );
	CHECK( ppc::IsTerminator( ppc::kBctr ) );
	CHECK( !ppc::IsTerminator( 0x4C9A0020u ) );
	CHECK( ppc::IsMtctr( 0x7C0903A6u ) );
	CHECK( ppc::Mask32( 0, 29 ) == 0xFFFFFFFCu );
	CHECK( ppc::Rotl32( 0x80000001u, 1 ) == 3u );

	/* Absolute switch table in .rdata */
	{
		MiniAsm a;
		a.Emit( { Cmplwi( 6, 3, 2 ) } );
		a.Bgt( 6, kText + 0x40u );
		a.Emit( { Lis( 12, kRdata >> 16 ), Slwi( 0, 3, 2 ), Addi( 12, 12, kRdata & 0xFFFFu ),
			Lwzx( 0, 12, 0 ), Mtctr( 0 ), ppc::kBctr } );
		std::vector<uint32_t> cases;
		for ( int k = 0; k < 3; k++ ) {
			cases.push_back( a.Pc() );
			a.Emit( { Li( 3, 10 + k ), ppc::kBlr } );
		}
		while ( a.Pc() < kText + 0x40u ) a.Emit( { ppc::kNop } );
		a.Emit( { Li( 3, -1 ), ppc::kBlr } );

		ModuleImage img = MakeSyntheticImage( a.words, Be32Words( cases ) );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		auto it = an.switches.find( kText + 4 * 7 );
		CHECK( it != an.switches.end() );
		CHECK( it->second.labels == cases );
		CHECK( it->second.reg == 3u );
		CHECK( it->second.defaultTarget == kText + 0x40u );
		auto fns = an.AllFunctions();
		CHECK( fns.size() == 1 && fns[0].begin == kText && fns[0].size == 4u * a.words.size() );
	}

	/* Short offsets with NOP */
	{
		MiniAsm a;
		a.Emit( { Addi( 11, 19, -5 ), Cmplwi( 6, 11, 1 ) } );
		a.Bgt( 6, kText + 0x80u );
		a.Emit( { Lis( 12, kRdata >> 16 ), Slwi( 0, 11, 1 ), Addi( 12, 12, kRdata & 0xFFFFu ), Lhzx( 0, 12, 0 ) } );
		uint32_t basePc = kText + 0x30u;
		a.Emit( { Lis( 12, basePc >> 16 ), Addi( 12, 12, basePc & 0xFFFFu ), ppc::kNop,
			Add( 12, 12, 0 ), Mtctr( 12 ), ppc::kBctr } );
		while ( a.Pc() < basePc ) a.Emit( { ppc::kNop } );
		a.Emit( { Li( 3, 1 ), ppc::kBlr, Li( 3, 2 ), ppc::kBlr } );
		while ( a.Pc() < kText + 0x80u ) a.Emit( { ppc::kNop } );
		a.Emit( { ppc::kBlr } );

		ModuleImage img = MakeSyntheticImage( a.words, { 0, 0, 0, 8 } );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		CHECK( an.switches.size() == 1 );
		const auto &sw = an.switches.begin()->second;
		CHECK( sw.labels == ( std::vector<uint32_t>{ basePc, basePc + 8 } ) );
		CHECK( sw.reg == 11u );
	}

	/* Byte offsets shifted */
	{
		MiniAsm a;
		a.Emit( { Cmplwi( 6, 11, 2 ) } );
		a.Bgt( 6, kText + 0x80u );
		uint32_t basePc = kText + 0x40u;
		a.Emit( { Lis( 12, kRdata >> 16 ), Addi( 12, 12, kRdata & 0xFFFFu ), Lbzx( 0, 12, 11 ), Slwi( 0, 0, 2 ),
			Lis( 12, basePc >> 16 ), ppc::kNop, Addi( 12, 12, basePc & 0xFFFFu ), Add( 12, 12, 0 ),
			Mtctr( 12 ), ppc::kBctr } );
		while ( a.Pc() < basePc ) a.Emit( { ppc::kNop } );
		a.Emit( { ppc::kBlr, ppc::kBlr, ppc::kBlr } );
		while ( a.Pc() < kText + 0x80u ) a.Emit( { ppc::kNop } );
		a.Emit( { ppc::kBlr } );

		ModuleImage img = MakeSyntheticImage( a.words, { 2, 0, 1 } );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		CHECK( an.switches.size() == 1 );
		CHECK( an.switches.begin()->second.labels == ( std::vector<uint32_t>{ basePc + 8, basePc, basePc + 4 } ) );
	}

	/* Recomputed index */
	{
		MiniAsm a;
		a.Emit( { Addi( 10, 11, -1 ), Cmplwi( 6, 10, 1 ) } );
		a.Bgt( 6, kText + 0x80u );
		a.Emit( { Addi( 11, 11, -1 ), Lis( 12, kRdata >> 16 ), Slwi( 0, 11, 2 ),
			Addi( 12, 12, kRdata & 0xFFFFu ), Lwzx( 0, 12, 0 ), Mtctr( 0 ), ppc::kBctr } );
		uint32_t c0 = a.Pc();
		a.Emit( { ppc::kBlr } );
		uint32_t c1 = a.Pc();
		a.Emit( { ppc::kBlr } );
		while ( a.Pc() < kText + 0x80u ) a.Emit( { ppc::kNop } );
		a.Emit( { ppc::kBlr } );

		ModuleImage img = MakeSyntheticImage( a.words, Be32Words( { c0, c1 } ) );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		CHECK( an.switches.size() == 1 );
		CHECK( an.switches.begin()->second.labels == ( std::vector<uint32_t>{ c0, c1 } ) );
		CHECK( an.switches.begin()->second.reg == 10u );
	}

	/* Pointer tail call is not a table */
	{
		MiniAsm a;
		a.Emit( { Lwz( 11, 3, 0 ), Lwzx( 4, 5, 6 ), Mtctr( 11 ), ppc::kBctr } );
		ModuleImage img = MakeSyntheticImage( a.words );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		CHECK( an.switches.empty() );
		CHECK( an.indirectJumps == ( std::vector<uint32_t>{ kText + 12 } ) );
	}

	/* Leaf functions split at references */
	{
		MiniAsm a;
		uint32_t f1 = kText + 0x10u;
		a.B( f1, true );
		a.Emit( { ppc::kBlr, 0, 0 } );
		a.Emit( { Li( 3, 1 ), ppc::kBlr } );
		a.Emit( { Li( 3, 2 ), ppc::kBlr } );
		ModuleImage img = MakeSyntheticImage( a.words );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		auto fns = an.AllFunctions();
		CHECK( fns.size() == 3 );
		CHECK( fns[0].begin == kText && fns[0].size == 8 );
		CHECK( fns[1].begin == f1 && fns[1].size == 8 );
		CHECK( fns[2].begin == f1 + 8 && fns[2].size == 8 );
	}

	/* Branch into pdata function creates a chunk & config lists non-pdata only */
	{
		MiniAsm a;
		a.Emit( { Li( 3, 0 ), Li( 4, 0 ), Li( 5, 0 ), ppc::kBlr } );
		a.B( kText + 8 );
		ModuleImage img = MakeSyntheticImage( a.words, {}, { { kText, 16, false } } );
		ModuleAnalysis an( img );
		an.Run();
		CHECK( an.problems.empty() );
		auto fns = an.AllFunctions();
		bool sawChunk = false, sawGap = false;
		for ( const auto &fn : fns ) {
			if ( fn.begin == kText + 8 && fn.size == 8 && fn.kind == "chunk" ) sawChunk = true;
			if ( fn.begin == kText + 16 && fn.size == 4 && fn.kind == "gap" ) sawGap = true;
		}
		CHECK( sawChunk && sawGap );
		std::string toml = an.ConfigToml( "x.xex", "ppc", "x_switch.toml" );
		CHECK( toml.find( "address = 0x82002008, size = 0x8 }, # chunk" ) != std::string::npos );
		CHECK( toml.find( "address = 0x82002010, size = 0x4 }, # gap" ) != std::string::npos );
		CHECK( toml.find( "address = 0x82002000," ) == std::string::npos );
		CHECK( toml.find( "{ data = 0x00000000, size = 4 }" ) != std::string::npos );
	}

	/* SEH sites and unwind saves */
	{
		constexpr uint32_t kMflrR12 = 0x7D8802A6u;
		uint32_t outer = kText, mid = kText + 0x40u, thunk = kText + 0x80u;
		MiniAsm a;
		a.Emit( { kMflrR12, Stwu( -0x60 ) } );
		uint32_t siteOuter = a.Pc();
		a.B( mid, true );
		a.Emit( { ppc::kBlr } );
		while ( a.Pc() < kText + 0x20u ) a.Emit( { ppc::kNop } );
		a.Emit( { Li( 3, 0 ), ppc::kBlr } );
		while ( a.Pc() < mid ) a.Emit( { ppc::kNop } );
		a.Emit( { kMflrR12, Std( 31, -0x10 ), Stwu( -0x80 ), Std( 30, 0x68 ) } );
		uint32_t siteMid = a.Pc();
		a.B( thunk, true );
		a.Emit( { ppc::kBlr } );
		while ( a.Pc() < thunk ) a.Emit( { ppc::kNop } );
		a.Emit( { 0, 0, Mtctr( 11 ), ppc::kBctr } );

		ModuleImage img = MakeSyntheticImage( a.words, {}, { { outer, 0x40u, true }, { mid, 0x40u, false } } );
		img.prolog[outer] = 2;
		img.prolog[mid] = 4;
		ModuleImport imp;
		imp.library = "xboxkrnl.exe";
		imp.ordinal = 0x136u;
		imp.name = "RtlRaiseException";
		imp.thunk = thunk;
		img.imports = { imp };

		ModuleAnalysis an( img );
		an.Run();
		an.seh = { { outer, 0, { { siteOuter, siteOuter + 4, 1, kText + 0x20u } } } };
		an.RunSehDispatch();
		CHECK( an.sehSites.size() == 2 );
		CHECK( an.sehSites[siteOuter] == kText + 0x20u );
		CHECK( an.sehSites[siteMid] == 0u );
		auto uit = an.unwind.find( mid );
		CHECK( uit != an.unwind.end() );
		CHECK( uit->second.saves.size() == 2 );
		CHECK( !uit->second.saves[0].isFpr && uit->second.saves[0].reg == 31 && uit->second.saves[0].offset == -0x10 );
		CHECK( !uit->second.saves[1].isFpr && uit->second.saves[1].reg == 30 && uit->second.saves[1].offset == -0x80 + 0x68 );
	}

	/* Subset JSON config & SubsetGeneratedSources */
	{
		std::filesystem::path cfgPath = tmpRoot / "subset.json";
		{
			std::ofstream f( cfgPath );
			f << "{\n"
			  << "  \"roots\": [[\"0x82002000\", \"0x82002100\"]],\n"
			  << "  \"libraries\": [[\"0x82003000\", \"0x82004000\"]],\n"
			  << "  \"root_tables\": [],\n"
			  << "  \"recompile\": {\"0x82005000\": \"helper\"},\n"
			  << "  \"hooks\": {\"0x82002040\": \"engine\"},\n"
			  << "  \"switches\": {\"0x82002080\": {\"index\": 10, \"count\": 4, \"start\": \"0x82002060\"}}\n"
			  << "}\n";
		}
		SubsetConfig cfg;
		std::string err;
		CHECK( LoadSubsetConfig( cfgPath, cfg, err ) );
		CHECK( cfg.roots.size() == 1 && cfg.roots[0].first == 0x82002000u );
		CHECK( cfg.recompile.count( 0x82005000u ) == 1 );
		CHECK( cfg.hooks.count( 0x82002040u ) == 1 );
		CHECK( cfg.switches.count( 0x82002080u ) == 1 && cfg.switches[0x82002080u].count == 4u );

		std::filesystem::path srcDir = tmpRoot / "ppc_full";
		std::filesystem::path outDir = tmpRoot / "ppc_sub";
		std::filesystem::create_directories( srcDir );
		{
			std::ofstream f( srcDir / "ppc_recomp.0.cpp" );
			f << "#include \"ppc_recomp_shared.h\"\n\n"
			  << "__attribute__((alias(\"__imp__sub_82002000\"))) PPC_WEAK_FUNC(sub_82002000);\n"
			  << "PPC_FUNC_IMPL(__imp__sub_82002000) { sub_82009999(ctx, base); }\n\n"
			  << "__attribute__((alias(\"__imp__sub_82002040\"))) PPC_WEAK_FUNC(sub_82002040);\n"
			  << "PPC_FUNC_IMPL(__imp__sub_82002040) { /* dropped */ }\n";
		}
		{
			std::ofstream f( srcDir / "ppc_func_mapping.cpp" );
			f << "PPCFuncMapping PPCFuncMappings[] = {\n"
			  << "    { 0x82002000, sub_82002000 },\n"
			  << "    { 0x82002040, sub_82002040 },\n"
			  << "    { 0, nullptr }\n"
			  << "};\n";
		}
		{
			std::ofstream f( srcDir / "ppc_recomp_shared.h" );
			f << "// shared\n";
		}
		SubsetOutput sub;
		CHECK( SubsetGeneratedSources( srcDir, outDir, { 0x82002000u }, sub, err ) );
		CHECK( sub.kept.size() == 1 && sub.kept.count( 0x82002000u ) == 1 );
		CHECK( sub.calledHooks == ( std::vector<uint32_t>{ 0x82009999u } ) );
		CHECK( sub.errors.empty() );
	}
}

} // namespace

int main() {
	std::filesystem::path tmp = std::filesystem::temp_directory_path() / "fnqaa_setup_unit_tests";
	std::error_code ec;
	std::filesystem::remove_all( tmp, ec );
	std::filesystem::create_directories( tmp, ec );

	TestAes128();
	TestSha256();
	TestZipAndDiscovery( tmp );
	TestPpcAnalysis( tmp );

	std::filesystem::remove_all( tmp, ec );
	std::printf( "fnqaa_setup_tests: all checks passed\n" );
	return 0;
}
