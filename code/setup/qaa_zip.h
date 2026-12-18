/*
===========================================================================
FnQAA: ZIP archive reader and extractor (STORE + DEFLATE, ZIP64) over zlib.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_ZIP_H
#define QAA_ZIP_H

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace qaa_setup {

struct ZipEntry {
	std::string name;
	uint16_t method = 0;
	uint32_t crc32 = 0;
	uint64_t compSize = 0;
	uint64_t uncompSize = 0;
	uint64_t localHeaderOffset = 0;
	bool isDir = false;
};

class ZipArchive {
public:
	bool Open( const std::filesystem::path &path, std::string &error );
	void Close();

	const std::vector<ZipEntry> &Entries() const { return entries_; }

	/* Extract one entry to `destPath` (creates parent dirs). Verifies CRC-32. */
	bool ExtractToFile( const ZipEntry &entry, const std::filesystem::path &destPath,
		std::string &error, const std::function<void( uint64_t, uint64_t )> &progress = nullptr ) const;

	/* Extract one entry into memory. Verifies CRC-32. */
	bool ExtractToMemory( const ZipEntry &entry, std::vector<uint8_t> &out, std::string &error ) const;

	/*
	 * Extract every non-directory entry under `destRoot`, rejecting absolute
	 * paths, drive letters, and ".." traversal segments.
	 */
	bool ExtractAll( const std::filesystem::path &destRoot, std::string &error ) const;

	/* Validate a relative archive member path (no traversal, no absolute path). */
	static bool SafeRelativePath( const std::string &name, std::filesystem::path &outRel );

private:
	std::filesystem::path path_;
	std::vector<ZipEntry> entries_;
};

} // namespace qaa_setup

#endif
