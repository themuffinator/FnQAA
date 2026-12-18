/*
===========================================================================
FnQAA: Quake Arena Arcade package discovery and XBLA zip unpacking.

Mirrors code/qaa/qaa_fs.inc (FS_QAA_FindPackage) and tools/recomp/setup_env.py.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_PACKAGE_FIND_H
#define QAA_PACKAGE_FIND_H

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace qaa_setup {

enum class PackageKind {
	None,
	Package,	/* STFS package file or directory of extracted files */
	Zip,		/* XBLA .zip holding 584108C8/000D0000/<package> */
};

struct FoundPackage {
	std::filesystem::path path;
	PackageKind kind = PackageKind::None;
};

/* True if `path` is QAA's STFS Arcade title (584108C8 / 000D0000) or an extracted folder. */
bool IsQaaPackage( const std::filesystem::path &path );

/* Returns the archive member name of the STFS package inside a ZIP, or nullopt. */
std::optional<std::string> FindZipPackageMember( const std::filesystem::path &zipPath );

/* Find the first QAA package or XBLA zip across `roots` in priority order. */
FoundPackage FindQaaPackage( const std::vector<std::filesystem::path> &roots );

/*
 * Unpack the STFS package from `zipPath` into
 * `destRoot/584108C8/000D0000/<name>` atomically (via .part), skipping if
 * already unpacked with matching size. The zip is read-only.
 */
bool UnpackPackageZip( const std::filesystem::path &zipPath, const std::filesystem::path &destRoot,
	std::filesystem::path &outPackagePath, std::string &error );

} // namespace qaa_setup

#endif
