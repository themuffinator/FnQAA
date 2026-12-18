/*
===========================================================================
FnQAA: ZIP archive reader and extractor (STORE + DEFLATE, ZIP64) over zlib.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_zip.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace qaa_setup {

namespace {

uint16_t RdLE16( const uint8_t *p ) {
	return static_cast<uint16_t>( p[0] | ( static_cast<uint16_t>( p[1] ) << 8 ) );
}

uint32_t RdLE32( const uint8_t *p ) {
	return static_cast<uint32_t>( p[0] ) |
		( static_cast<uint32_t>( p[1] ) << 8 ) |
		( static_cast<uint32_t>( p[2] ) << 16 ) |
		( static_cast<uint32_t>( p[3] ) << 24 );
}

uint64_t RdLE64( const uint8_t *p ) {
	return static_cast<uint64_t>( RdLE32( p ) ) | ( static_cast<uint64_t>( RdLE32( p + 4 ) ) << 32 );
}

FILE *OpenFileRead( const std::filesystem::path &path ) {
#ifdef _WIN32
	return _wfopen( path.c_str(), L"rb" );
#else
	return std::fopen( path.c_str(), "rb" );
#endif
}

FILE *OpenFileWrite( const std::filesystem::path &path ) {
#ifdef _WIN32
	return _wfopen( path.c_str(), L"wb" );
#else
	return std::fopen( path.c_str(), "wb" );
#endif
}

bool SeekAbs( FILE *f, uint64_t offset ) {
#ifdef _WIN32
	return _fseeki64( f, static_cast<__int64>( offset ), SEEK_SET ) == 0;
#else
	return fseeko( f, static_cast<off_t>( offset ), SEEK_SET ) == 0;
#endif
}

int64_t FileSize( FILE *f ) {
#ifdef _WIN32
	if ( _fseeki64( f, 0, SEEK_END ) != 0 ) {
		return -1;
	}
	return _ftelli64( f );
#else
	if ( fseeko( f, 0, SEEK_END ) != 0 ) {
		return -1;
	}
	return static_cast<int64_t>( ftello( f ) );
#endif
}

bool ReadExact( FILE *f, void *buf, size_t n ) {
	return n == 0 || std::fread( buf, 1, n, f ) == n;
}

bool LocateDataOffset( FILE *f, const ZipEntry &entry, uint64_t &dataOffset, std::string &error ) {
	uint8_t lh[30];
	if ( !SeekAbs( f, entry.localHeaderOffset ) || !ReadExact( f, lh, sizeof( lh ) ) ) {
		error = "failed to read local ZIP header for " + entry.name;
		return false;
	}
	if ( RdLE32( lh ) != 0x04034B50u ) {
		error = "invalid local ZIP header signature for " + entry.name;
		return false;
	}
	uint16_t nameLen = RdLE16( lh + 26 );
	uint16_t extraLen = RdLE16( lh + 28 );
	dataOffset = entry.localHeaderOffset + 30 + nameLen + extraLen;
	return true;
}

bool StreamEntry( FILE *f, const ZipEntry &entry,
	const std::function<bool( const uint8_t *, size_t )> &sink,
	const std::function<void( uint64_t, uint64_t )> &progress,
	std::string &error ) {
	uint64_t dataOffset = 0;
	if ( !LocateDataOffset( f, entry, dataOffset, error ) ) {
		return false;
	}
	if ( !SeekAbs( f, dataOffset ) ) {
		error = "failed to seek to ZIP entry data for " + entry.name;
		return false;
	}

	uLong crc = crc32( 0L, Z_NULL, 0 );
	uint64_t totalOut = 0;

	if ( entry.method == 0 ) {
		/* STORE */
		std::vector<uint8_t> buf( 1 << 18 );
		uint64_t rem = entry.compSize;
		while ( rem > 0 ) {
			size_t chunk = static_cast<size_t>( std::min<uint64_t>( rem, buf.size() ) );
			if ( !ReadExact( f, buf.data(), chunk ) ) {
				error = "unexpected EOF reading " + entry.name;
				return false;
			}
			crc = crc32( crc, buf.data(), static_cast<uInt>( chunk ) );
			if ( !sink( buf.data(), chunk ) ) {
				error = "failed writing " + entry.name;
				return false;
			}
			rem -= chunk;
			totalOut += chunk;
			if ( progress ) {
				progress( totalOut, entry.uncompSize );
			}
		}
	} else if ( entry.method == 8 ) {
		/* DEFLATE */
		z_stream zs {};
		if ( inflateInit2( &zs, -MAX_WBITS ) != Z_OK ) {
			error = "inflateInit2 failed for " + entry.name;
			return false;
		}
		std::vector<uint8_t> inBuf( 1 << 18 );
		std::vector<uint8_t> outBuf( 1 << 18 );
		uint64_t remIn = entry.compSize;
		int zret = Z_OK;
		bool ok = true;

		while ( zret != Z_STREAM_END ) {
			if ( zs.avail_in == 0 ) {
				if ( remIn == 0 ) {
					error = "truncated DEFLATE stream for " + entry.name;
					ok = false;
					break;
				}
				size_t chunk = static_cast<size_t>( std::min<uint64_t>( remIn, inBuf.size() ) );
				if ( !ReadExact( f, inBuf.data(), chunk ) ) {
					error = "unexpected EOF reading compressed data for " + entry.name;
					ok = false;
					break;
				}
				remIn -= chunk;
				zs.next_in = inBuf.data();
				zs.avail_in = static_cast<uInt>( chunk );
			}
			zs.next_out = outBuf.data();
			zs.avail_out = static_cast<uInt>( outBuf.size() );
			zret = inflate( &zs, Z_NO_FLUSH );
			if ( zret != Z_OK && zret != Z_STREAM_END ) {
				error = "DEFLATE decompression error (" + std::to_string( zret ) + ") for " + entry.name;
				ok = false;
				break;
			}
			size_t produced = outBuf.size() - zs.avail_out;
			if ( produced > 0 ) {
				crc = crc32( crc, outBuf.data(), static_cast<uInt>( produced ) );
				if ( !sink( outBuf.data(), produced ) ) {
					error = "failed writing " + entry.name;
					ok = false;
					break;
				}
				totalOut += produced;
				if ( progress ) {
					progress( totalOut, entry.uncompSize );
				}
			}
		}
		inflateEnd( &zs );
		if ( !ok ) {
			return false;
		}
	} else {
		error = "unsupported ZIP compression method " + std::to_string( entry.method ) + " for " + entry.name;
		return false;
	}

	if ( totalOut != entry.uncompSize ) {
		error = "size mismatch for " + entry.name;
		return false;
	}
	if ( static_cast<uint32_t>( crc ) != entry.crc32 ) {
		error = "CRC-32 mismatch for " + entry.name;
		return false;
	}
	return true;
}

} // namespace

void ZipArchive::Close() {
	path_.clear();
	entries_.clear();
}

bool ZipArchive::SafeRelativePath( const std::string &name, std::filesystem::path &outRel ) {
	if ( name.empty() ) {
		return false;
	}
	if ( name[0] == '/' || name[0] == '\\' ) {
		return false;
	}
	if ( name.size() >= 2 && name[1] == ':' ) {
		return false;
	}
	std::filesystem::path rel;
	size_t start = 0;
	while ( start < name.size() ) {
		size_t sep = name.find_first_of( "/\\", start );
		std::string part = ( sep == std::string::npos ) ? name.substr( start ) : name.substr( start, sep - start );
		if ( part == ".." ) {
			return false;
		}
		if ( !part.empty() && part != "." ) {
			if ( part.find( ':' ) != std::string::npos ) {
				return false;
			}
			rel /= std::filesystem::u8path( part );
		}
		if ( sep == std::string::npos ) {
			break;
		}
		start = sep + 1;
	}
	if ( rel.empty() ) {
		return false;
	}
	outRel = rel;
	return true;
}

bool ZipArchive::Open( const std::filesystem::path &path, std::string &error ) {
	Close();
	FILE *f = OpenFileRead( path );
	if ( !f ) {
		error = "could not open ZIP file: " + path.u8string();
		return false;
	}
	int64_t fsize = FileSize( f );
	if ( fsize < 22 ) {
		std::fclose( f );
		error = "file is too small to be a ZIP archive";
		return false;
	}

	/* Search the tail for the End of Central Directory record (0x06054B50). */
	size_t tailLen = static_cast<size_t>( std::min<int64_t>( fsize, 65536 + 22 ) );
	uint64_t tailStart = static_cast<uint64_t>( fsize ) - tailLen;
	std::vector<uint8_t> tail( tailLen );
	if ( !SeekAbs( f, tailStart ) || !ReadExact( f, tail.data(), tailLen ) ) {
		std::fclose( f );
		error = "failed to read ZIP end-of-central-directory";
		return false;
	}

	size_t eocdPos = std::string::npos;
	for ( size_t i = tailLen - 22; ; i-- ) {
		if ( RdLE32( tail.data() + i ) == 0x06054B50u ) {
			uint16_t commentLen = RdLE16( tail.data() + i + 20 );
			if ( i + 22 + commentLen == tailLen ) {
				eocdPos = i;
				break;
			}
		}
		if ( i == 0 ) {
			break;
		}
	}
	if ( eocdPos == std::string::npos ) {
		std::fclose( f );
		error = "ZIP end-of-central-directory signature not found";
		return false;
	}

	uint64_t entryCount = RdLE16( tail.data() + eocdPos + 10 );
	uint64_t cdSize = RdLE32( tail.data() + eocdPos + 12 );
	uint64_t cdOffset = RdLE32( tail.data() + eocdPos + 16 );

	/* Check for ZIP64 locator immediately preceding EOCD. */
	if ( ( entryCount == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu ) &&
		eocdPos >= 20 && RdLE32( tail.data() + eocdPos - 20 ) == 0x07064B50u ) {
		uint64_t z64Offset = RdLE64( tail.data() + eocdPos - 12 );
		uint8_t z64[56];
		if ( !SeekAbs( f, z64Offset ) || !ReadExact( f, z64, sizeof( z64 ) ) ||
			RdLE32( z64 ) != 0x06064B50u ) {
			std::fclose( f );
			error = "invalid ZIP64 end-of-central-directory";
			return false;
		}
		entryCount = RdLE64( z64 + 32 );
		cdSize = RdLE64( z64 + 40 );
		cdOffset = RdLE64( z64 + 48 );
	}

	if ( cdOffset + cdSize > static_cast<uint64_t>( fsize ) || cdSize > ( 128u << 20 ) ) {
		std::fclose( f );
		error = "ZIP central directory bounds are invalid";
		return false;
	}

	std::vector<uint8_t> cd( static_cast<size_t>( cdSize ) );
	if ( !SeekAbs( f, cdOffset ) || !ReadExact( f, cd.data(), cd.size() ) ) {
		std::fclose( f );
		error = "failed to read ZIP central directory";
		return false;
	}
	std::fclose( f );

	entries_.reserve( static_cast<size_t>( std::min<uint64_t>( entryCount, 100000 ) ) );
	size_t pos = 0;
	for ( uint64_t i = 0; i < entryCount; i++ ) {
		if ( pos + 46 > cd.size() || RdLE32( cd.data() + pos ) != 0x02014B50u ) {
			error = "corrupt ZIP central directory entry";
			Close();
			return false;
		}
		uint16_t method = RdLE16( cd.data() + pos + 10 );
		uint32_t crc = RdLE32( cd.data() + pos + 16 );
		uint64_t csize = RdLE32( cd.data() + pos + 20 );
		uint64_t usize = RdLE32( cd.data() + pos + 24 );
		uint16_t nameLen = RdLE16( cd.data() + pos + 28 );
		uint16_t extraLen = RdLE16( cd.data() + pos + 30 );
		uint16_t commentLen = RdLE16( cd.data() + pos + 32 );
		uint64_t lhOff = RdLE32( cd.data() + pos + 42 );

		if ( pos + 46 + nameLen + extraLen + commentLen > cd.size() ) {
			error = "truncated ZIP central directory entry";
			Close();
			return false;
		}

		std::string name( reinterpret_cast<const char *>( cd.data() + pos + 46 ), nameLen );

		/* Parse ZIP64 extra field (header ID 0x0001) when 32-bit fields overflow. */
		const uint8_t *ex = cd.data() + pos + 46 + nameLen;
		size_t exPos = 0;
		while ( exPos + 4 <= extraLen ) {
			uint16_t eid = RdLE16( ex + exPos );
			uint16_t esz = RdLE16( ex + exPos + 2 );
			exPos += 4;
			if ( exPos + esz > extraLen ) {
				break;
			}
			if ( eid == 0x0001u ) {
				size_t p = exPos;
				if ( usize == 0xFFFFFFFFu && p + 8 <= exPos + esz ) {
					usize = RdLE64( ex + p );
					p += 8;
				}
				if ( csize == 0xFFFFFFFFu && p + 8 <= exPos + esz ) {
					csize = RdLE64( ex + p );
					p += 8;
				}
				if ( lhOff == 0xFFFFFFFFu && p + 8 <= exPos + esz ) {
					lhOff = RdLE64( ex + p );
				}
			}
			exPos += esz;
		}

		ZipEntry e;
		e.name = name;
		e.method = method;
		e.crc32 = crc;
		e.compSize = csize;
		e.uncompSize = usize;
		e.localHeaderOffset = lhOff;
		e.isDir = !name.empty() && ( name.back() == '/' || name.back() == '\\' );
		entries_.push_back( std::move( e ) );

		pos += 46 + nameLen + extraLen + commentLen;
	}

	path_ = path;
	return true;
}

bool ZipArchive::ExtractToFile( const ZipEntry &entry, const std::filesystem::path &destPath,
	std::string &error, const std::function<void( uint64_t, uint64_t )> &progress ) const {
	FILE *in = OpenFileRead( path_ );
	if ( !in ) {
		error = "could not reopen ZIP file: " + path_.u8string();
		return false;
	}
	std::error_code ec;
	if ( destPath.has_parent_path() ) {
		std::filesystem::create_directories( destPath.parent_path(), ec );
	}
	FILE *out = OpenFileWrite( destPath );
	if ( !out ) {
		std::fclose( in );
		error = "could not create output file: " + destPath.u8string();
		return false;
	}

	bool ok = StreamEntry( in, entry,
		[out]( const uint8_t *data, size_t len ) -> bool {
			return std::fwrite( data, 1, len, out ) == len;
		},
		progress, error );

	if ( std::fclose( out ) != 0 && ok ) {
		error = "failed to flush output file: " + destPath.u8string();
		ok = false;
	}
	std::fclose( in );
	if ( !ok ) {
		std::filesystem::remove( destPath, ec );
	}
	return ok;
}

bool ZipArchive::ExtractToMemory( const ZipEntry &entry, std::vector<uint8_t> &out, std::string &error ) const {
	FILE *in = OpenFileRead( path_ );
	if ( !in ) {
		error = "could not reopen ZIP file: " + path_.u8string();
		return false;
	}
	out.clear();
	if ( entry.uncompSize > ( 512u << 20 ) ) {
		std::fclose( in );
		error = "ZIP entry too large to extract into memory: " + entry.name;
		return false;
	}
	out.reserve( static_cast<size_t>( entry.uncompSize ) );
	bool ok = StreamEntry( in, entry,
		[&out]( const uint8_t *data, size_t len ) -> bool {
			out.insert( out.end(), data, data + len );
			return true;
		},
		nullptr, error );
	std::fclose( in );
	return ok;
}

bool ZipArchive::ExtractAll( const std::filesystem::path &destRoot, std::string &error ) const {
	std::error_code ec;
	std::filesystem::create_directories( destRoot, ec );
	for ( const ZipEntry &e : entries_ ) {
		if ( e.isDir ) {
			continue;
		}
		std::filesystem::path rel;
		if ( !SafeRelativePath( e.name, rel ) ) {
			error = "unsafe path in ZIP archive: " + e.name;
			return false;
		}
		if ( !ExtractToFile( e, destRoot / rel, error ) ) {
			return false;
		}
	}
	return true;
}

} // namespace qaa_setup
