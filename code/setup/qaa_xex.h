/*
===========================================================================
FnQAA: Xbox 360 XEX2 image decoder and PE/import/export parser.

Ports tools/xex.py and tools/recomp/module_image.py to standalone C++.
Uses code/qaa/qaa_lzx.c and code/setup/qaa_aes.c directly.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_XEX_H
#define QAA_XEX_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace qaa_setup {

struct XexImportLib {
	std::string name;
	uint32_t version = 0;
	std::vector<uint32_t> records;
};

struct XexFile {
	std::vector<uint8_t> raw;
	uint32_t flags = 0;
	uint32_t peOffset = 0;
	uint32_t secOffset = 0;
	uint32_t imageSize = 0;
	uint32_t imageFlags = 0;
	uint32_t loadAddress = 0;
	uint32_t exportTable = 0;
	uint8_t encKey[16] {};
	std::unordered_map<uint32_t, uint32_t> headers;

	bool LoadFromMemory( std::vector<uint8_t> bytes, std::string &error );
	bool LoadFromFile( const std::filesystem::path &path, std::string &error );

	std::optional<uint32_t> Value( uint32_t key ) const;
	std::optional<std::vector<uint8_t>> Blob( uint32_t key ) const;
	bool DecodeImage( std::vector<uint8_t> &outImage, std::string &error ) const;
	std::vector<XexImportLib> ImportLibraries() const;
};

struct PeSection {
	std::string name;
	uint32_t va = 0;
	uint32_t vsize = 0;
	uint32_t rsize = 0;
	uint32_t flags = 0;

	bool IsCode() const { return ( flags & 0x20u ) != 0; }
};

struct ModuleImport {
	std::string library;
	uint32_t ordinal = 0;
	uint32_t slot = 0;
	uint32_t thunk = 0;
	std::string name;
	bool isVariable = false;
};

struct PdataEntry {
	uint32_t begin = 0;
	uint32_t length = 0;
	bool exceptionFlag = false;
};

struct ExportNameInfo {
	std::string name;
	bool isVariable = false;
};

/* Parse a Xenia-style *_table.inc file into {ordinal -> (name, isVariable)}. */
bool LoadExportNameTable( const std::filesystem::path &tablePath,
	std::unordered_map<uint32_t, ExportNameInfo> &out, std::string &error );

struct ModuleImage {
	std::string path;
	std::string originalName;
	std::vector<uint8_t> rawHeader;	/* XEX bytes [0, peOffset) */
	std::vector<uint8_t> data;		/* decoded PE image bytes */
	uint32_t base = 0;
	uint32_t size = 0;
	uint32_t entry = 0;

	std::vector<PeSection> sections;
	std::vector<PeSection> codeSections;
	std::vector<PdataEntry> pdata;
	std::unordered_map<uint32_t, uint32_t> prolog;
	std::vector<ModuleImport> imports;
	std::map<uint32_t, uint32_t> exports;
	std::optional<std::pair<uint32_t, uint32_t>> exportTable;

	bool LoadXex( const std::filesystem::path &xexPath,
		const std::filesystem::path &kernelTablePath, std::string &error );

	bool Stored( uint32_t va, uint32_t n = 4 ) const;
	uint32_t U32( uint32_t va ) const;
	uint16_t U16( uint32_t va ) const;
	uint8_t U8( uint32_t va ) const;
	bool InCode( uint32_t va ) const;
	const PeSection *FindSection( const std::string &name ) const;
	uint32_t ThunkOf( const std::string &importName ) const;
};

} // namespace qaa_setup

#endif
