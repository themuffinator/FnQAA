/*
===========================================================================
FnQAA: Quake Arena Arcade package discovery and XBLA zip unpacking.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_package_find.h"
#include "qaa_zip.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace qaa_setup {

namespace {

constexpr uint32_t kTitleId = 0x584108C8u;
constexpr uint32_t kArcadeTitle = 0x000D0000u;

uint32_t RdBE32( const uint8_t *p ) {
	return ( static_cast<uint32_t>( p[0] ) << 24 ) |
		( static_cast<uint32_t>( p[1] ) << 16 ) |
		( static_cast<uint32_t>( p[2] ) << 8 ) |
		static_cast<uint32_t>( p[3] );
}

std::string ToLowerAscii( std::string s ) {
	for ( char &c : s ) {
		c = static_cast<char>( std::tolower( static_cast<unsigned char>( c ) ) );
	}
	return s;
}

bool EndsWithNoCase( const std::string &s, const std::string &suffix ) {
	if ( s.size() < suffix.size() ) {
		return false;
	}
	return ToLowerAscii( s.substr( s.size() - suffix.size() ) ) == ToLowerAscii( suffix );
}

bool MatchesXblaMemberPath( const std::string &name ) {
	std::string norm = name;
	std::replace( norm.begin(), norm.end(), '\\', '/' );
	std::string low = ToLowerAscii( norm );
	const std::string needle = "584108c8/000d0000/";
	size_t pos = low.find( needle );
	if ( pos == std::string::npos ) {
		return false;
	}
	if ( pos > 0 && low[pos - 1] != '/' ) {
		return false;
	}
	size_t tail = pos + needle.size();
	return tail < low.size() && low.find( '/', tail ) == std::string::npos;
}

std::vector<std::filesystem::path> SortedEntries( const std::filesystem::path &dir ) {
	std::vector<std::filesystem::path> out;
	std::error_code ec;
	if ( !std::filesystem::is_directory( dir, ec ) ) {
		return out;
	}
	for ( const auto &ent : std::filesystem::directory_iterator( dir, ec ) ) {
		out.push_back( ent.path() );
	}
	std::sort( out.begin(), out.end(), []( const std::filesystem::path &a, const std::filesystem::path &b ) {
		return a.filename().u8string() < b.filename().u8string();
	} );
	return out;
}

} // namespace

bool IsQaaPackage( const std::filesystem::path &path ) {
	std::error_code ec;
	if ( std::filesystem::is_directory( path, ec ) ) {
		return std::filesystem::is_regular_file( path / "baseq3" / "pak0.bpk", ec ) ||
			std::filesystem::is_regular_file( path / "default.xex", ec );
	}
	if ( !std::filesystem::is_regular_file( path, ec ) ) {
		return false;
	}
	std::ifstream f( path, std::ios::binary );
	if ( !f ) {
		return false;
	}
	uint8_t head[0x364];
	if ( !f.read( reinterpret_cast<char *>( head ), sizeof( head ) ) ) {
		return false;
	}
	bool magicOk = std::memcmp( head, "LIVE", 4 ) == 0 ||
		std::memcmp( head, "CON ", 4 ) == 0 ||
		std::memcmp( head, "PIRS", 4 ) == 0;
	if ( !magicOk ) {
		return false;
	}
	uint32_t contentType = RdBE32( head + 0x344 );
	uint32_t title = RdBE32( head + 0x360 );
	return title == kTitleId && contentType == kArcadeTitle;
}

std::optional<std::string> FindZipPackageMember( const std::filesystem::path &zipPath ) {
	ZipArchive zip;
	std::string err;
	if ( !zip.Open( zipPath, err ) ) {
		return std::nullopt;
	}
	std::vector<const ZipEntry *> files;
	std::vector<const ZipEntry *> named;
	for ( const ZipEntry &e : zip.Entries() ) {
		if ( e.isDir ) {
			continue;
		}
		files.push_back( &e );
		if ( MatchesXblaMemberPath( e.name ) ) {
			named.push_back( &e );
		}
	}
	if ( named.size() == 1 ) {
		return named[0]->name;
	}
	if ( files.size() == 1 && named.empty() ) {
		return files[0]->name;
	}
	return std::nullopt;
}

FoundPackage FindQaaPackage( const std::vector<std::filesystem::path> &roots ) {
	for ( const auto &root : roots ) {
		std::vector<std::filesystem::path> candidates;
		auto add = [&]( std::vector<std::filesystem::path> v ) {
			candidates.insert( candidates.end(), v.begin(), v.end() );
		};
		add( SortedEntries( root / "584108C8" / "000D0000" ) );
		for ( const char *content : { "Content", "content" } ) {
			for ( const auto &profile : SortedEntries( root / content ) ) {
				add( SortedEntries( profile / "584108C8" / "000D0000" ) );
			}
		}
		add( SortedEntries( root ) );
		for ( const auto &c : candidates ) {
			if ( IsQaaPackage( c ) ) {
				return { c, PackageKind::Package };
			}
		}
	}
	for ( const auto &root : roots ) {
		for ( const auto &c : SortedEntries( root ) ) {
			if ( EndsWithNoCase( c.filename().u8string(), ".zip" ) && FindZipPackageMember( c ).has_value() ) {
				return { c, PackageKind::Zip };
			}
		}
	}
	return { {}, PackageKind::None };
}

bool UnpackPackageZip( const std::filesystem::path &zipPath, const std::filesystem::path &destRoot,
	std::filesystem::path &outPackagePath, std::string &error ) {
	ZipArchive zip;
	if ( !zip.Open( zipPath, error ) ) {
		return false;
	}
	auto memberName = FindZipPackageMember( zipPath );
	if ( !memberName ) {
		error = zipPath.u8string() + ": expected one Quake Arena Arcade STFS package in the zip";
		return false;
	}
	const ZipEntry *target = nullptr;
	for ( const ZipEntry &e : zip.Entries() ) {
		if ( !e.isDir && e.name == *memberName ) {
			target = &e;
			break;
		}
	}
	if ( !target ) {
		error = "internal error: ZIP package member disappeared";
		return false;
	}

	std::string norm = target->name;
	std::replace( norm.begin(), norm.end(), '\\', '/' );
	while ( !norm.empty() && norm.back() == '/' ) {
		norm.pop_back();
	}
	size_t slash = norm.rfind( '/' );
	std::string baseName = ( slash == std::string::npos ) ? norm : norm.substr( slash + 1 );
	if ( baseName.empty() || baseName == "." || baseName == ".." || baseName.find( ':' ) != std::string::npos ) {
		error = "unsafe package filename in zip: " + target->name;
		return false;
	}

	std::filesystem::path dest = destRoot / "584108C8" / "000D0000" / std::filesystem::u8path( baseName );
	std::error_code ec;
	if ( std::filesystem::is_regular_file( dest, ec ) &&
		std::filesystem::file_size( dest, ec ) == target->uncompSize ) {
		outPackagePath = dest;
		return true;
	}

	std::printf( "[setup] unpacking %s from %s (%llu MB, once)...\n",
		baseName.c_str(), zipPath.filename().u8string().c_str(),
		static_cast<unsigned long long>( target->uncompSize >> 20 ) );
	std::fflush( stdout );

	std::filesystem::path part = dest;
	part += ".part";
	if ( !zip.ExtractToFile( *target, part, error ) ) {
		return false;
	}
	std::filesystem::rename( part, dest, ec );
	if ( ec ) {
		std::filesystem::remove( dest, ec );
		ec.clear();
		std::filesystem::rename( part, dest, ec );
		if ( ec ) {
			std::filesystem::remove( part, ec );
			error = "failed to move unpacked package into place: " + dest.u8string();
			return false;
		}
	}
	outPackagePath = dest;
	return true;
}

} // namespace qaa_setup
