/*
===========================================================================
FnQAA: Portable C++ compiler discovery/fetching (pinned Zig 0.17.1 or
system Clang on Linux), process runner, and parallel module compiler.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_TOOLCHAIN_H
#define QAA_TOOLCHAIN_H

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace qaa_setup {

struct ProcessResult {
	int exitCode = -1;
	std::string output;
	bool launchFailed = false;
};

/* Run an executable directly (no shell), capturing merged stdout + stderr. */
ProcessResult RunProcess( const std::filesystem::path &exe,
	const std::vector<std::string> &args,
	const std::filesystem::path &cwd = {},
	const std::vector<std::pair<std::string, std::string>> &envOverrides = {} );

enum class CompilerKind {
	Zig,	/* zig(.exe) invoked as `zig c++` / `zig cc` */
	Clang,	/* clang++ on Linux (invoked directly) */
};

struct CompilerInfo {
	CompilerKind kind = CompilerKind::Zig;
	std::filesystem::path path;
	std::filesystem::path zigCacheDir;
	bool supportsEmbed = true;
	std::string description;
};

/* Default per-user cache directory for FnQAA's downloaded toolchain. */
std::filesystem::path DefaultToolchainCacheDir();

/*
 * Locate or fetch a working C++20 compiler capable of compiling XenonRecomp's
 * freestanding modules. When `allowDownload` is true and no compiler is found,
 * downloads pinned Zig 0.17.1 into the cache directory and verifies its SHA-256.
 */
bool ResolveCompiler( const std::filesystem::path &explicitPath,
	const std::filesystem::path &setupDir,
	bool allowDownload,
	CompilerInfo &out,
	std::string &error );

struct ModuleBuildSpec {
	std::string name;
	std::filesystem::path ppcDir;
	std::filesystem::path glueDir;
	std::filesystem::path objDir;
	std::filesystem::path outLibPath;
};

/*
 * Compile all modules' generated sources and glue in parallel using `jobs`
 * worker threads, then link each module as a freestanding shared library
 * (-shared -nostdlib) exporting only qaa_module_describe.
 */
bool CompileAndLinkModules( const CompilerInfo &compiler,
	const std::filesystem::path &includeRoot,
	const std::filesystem::path &workDir,
	const std::vector<ModuleBuildSpec> &modules,
	int jobs,
	std::string &error );

} // namespace qaa_setup

#endif
