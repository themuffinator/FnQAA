/*
===========================================================================
FnQAA: Native zero-dependency setup executable (fnqaa-setup).

Reads the user's unmodified Quake Arena Arcade XBLA package (STFS file,
XBLA zip, or extracted folder), statically recompiles qagameXe.dll,
cgameXe.dll and the Scaleform front end from default.xex using the
bundled clean-room XenonRecomp binary and a portable C++ compiler (Zig
0.17.1, fetched automatically on first run if no compiler is present),
and installs the resulting native module libraries beside FnQAA.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_package_find.h"
#include "qaa_ppc_analyse.h"
#include "qaa_toolchain.h"
#include "qaa_xex.h"
#include "qaa_zip.h"

#include "../qaa/qaa_io.h"
#include "../qaa/qaa_stfs.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <limits.h>
#include <unistd.h>
#endif

namespace {

using namespace qaa_setup;

#ifdef _WIN32
constexpr const char *kExeExt = ".exe";
constexpr const char *kLibPrefix = "";
constexpr const char *kLibSuffix = ".dll";
constexpr const char *kClientName = "fnqaa.exe";
constexpr const char *kServerName = "fnqaa-ded.exe";
#else
constexpr const char *kExeExt = "";
constexpr const char *kLibPrefix = "lib";
constexpr const char *kLibSuffix = ".so";
constexpr const char *kClientName = "fnqaa";
constexpr const char *kServerName = "fnqaa-ded";
#endif

constexpr const char *kExeHeaderName = "qaa_default_xex_header.bin";

struct ModuleDef {
	const char *name;
	const char *xexFile;
	bool isSubset;
};

constexpr ModuleDef kAllModules[] = {
	{ "qagame", "qagameXe.dll", false },
	{ "cgame",  "cgameXe.dll",  false },
	{ "ui",     "default.xex",  true  },
};

const ModuleDef *FindModuleDef( const std::string &name ) {
	for ( const ModuleDef &m : kAllModules ) {
		if ( name == m.name ) {
			return &m;
		}
	}
	return nullptr;
}

std::filesystem::path GetExecutablePath( const char *argv0 ) {
#ifdef _WIN32
	wchar_t buf[32768];
	DWORD n = GetModuleFileNameW( nullptr, buf, static_cast<DWORD>( sizeof( buf ) / sizeof( buf[0] ) ) );
	if ( n > 0 && n < sizeof( buf ) / sizeof( buf[0] ) ) {
		return std::filesystem::path( buf );
	}
#elif defined( __linux__ )
	char buf[PATH_MAX];
	ssize_t n = readlink( "/proc/self/exe", buf, sizeof( buf ) - 1 );
	if ( n > 0 ) {
		buf[n] = '\0';
		return std::filesystem::path( buf );
	}
#endif
	std::error_code ec;
	return std::filesystem::absolute( std::filesystem::u8path( argv0 ? argv0 : "fnqaa-setup" ), ec );
}

bool LaunchedFromExplorer() {
#ifdef _WIN32
	DWORD pids[2];
	return GetConsoleProcessList( pids, 2 ) == 1;
#else
	return false;
#endif
}

void PauseIfExplorer() {
	if ( LaunchedFromExplorer() ) {
		std::printf( "\nPress Enter to close this window..." );
		std::fflush( stdout );
		std::getchar();
	}
}

std::string Trim( std::string s ) {
	size_t a = 0;
	while ( a < s.size() && std::isspace( static_cast<unsigned char>( s[a] ) ) ) {
		a++;
	}
	size_t b = s.size();
	while ( b > a && std::isspace( static_cast<unsigned char>( s[b - 1] ) ) ) {
		b--;
	}
	return s.substr( a, b - a );
}

std::string ToLowerAscii( std::string s ) {
	for ( char &c : s ) {
		c = static_cast<char>( std::tolower( static_cast<unsigned char>( c ) ) );
	}
	return s;
}

bool WriteFileAtomic( const std::filesystem::path &dest, const void *data, size_t size, std::string &error ) {
	std::error_code ec;
	if ( dest.has_parent_path() ) {
		std::filesystem::create_directories( dest.parent_path(), ec );
	}
	std::filesystem::path part = dest;
	part += ".part";
	{
		std::ofstream f( part, std::ios::binary | std::ios::trunc );
		if ( !f ) {
			error = "could not write " + part.u8string();
			return false;
		}
		if ( size > 0 ) {
			f.write( reinterpret_cast<const char *>( data ), static_cast<std::streamsize>( size ) );
		}
		if ( !f ) {
			error = "failed writing " + part.u8string();
			return false;
		}
	}
	std::filesystem::rename( part, dest, ec );
	if ( ec ) {
		std::filesystem::remove( dest, ec );
		ec.clear();
		std::filesystem::rename( part, dest, ec );
		if ( ec ) {
			std::filesystem::remove( part, ec );
			error = "could not replace " + dest.u8string();
			return false;
		}
	}
	return true;
}

bool CopyFileAtomic( const std::filesystem::path &src, const std::filesystem::path &dest, std::string &error ) {
	std::ifstream in( src, std::ios::binary | std::ios::ate );
	if ( !in ) {
		error = "could not read " + src.u8string();
		return false;
	}
	std::streamoff sz = in.tellg();
	if ( sz < 0 ) {
		error = "could not stat " + src.u8string();
		return false;
	}
	std::vector<uint8_t> buf( static_cast<size_t>( sz ) );
	in.seekg( 0, std::ios::beg );
	if ( sz > 0 && !in.read( reinterpret_cast<char *>( buf.data() ), sz ) ) {
		error = "failed reading " + src.u8string();
		return false;
	}
	return WriteFileAtomic( dest, buf.data(), buf.size(), error );
}

/* Extract qagameXe.dll, cgameXe.dll and default.xex into workDir/input/. */
bool ExtractInputs( const std::filesystem::path &packagePath,
	const std::filesystem::path &inputDir,
	std::map<std::string, std::filesystem::path> &outFiles,
	std::string &error ) {
	outFiles.clear();
	std::error_code ec;
	std::filesystem::create_directories( inputDir, ec );

	const std::vector<std::string> wanted = { "qagameXe.dll", "cgameXe.dll", "default.xex" };

	if ( std::filesystem::is_directory( packagePath, ec ) ) {
		std::map<std::string, std::filesystem::path> dirFiles;
		for ( const auto &ent : std::filesystem::directory_iterator( packagePath, ec ) ) {
			if ( ent.is_regular_file( ec ) ) {
				dirFiles[ToLowerAscii( ent.path().filename().u8string() )] = ent.path();
			}
		}
		for ( const std::string &fn : wanted ) {
			auto it = dirFiles.find( ToLowerAscii( fn ) );
			if ( it != dirFiles.end() ) {
				std::filesystem::path dst = inputDir / fn;
				if ( !CopyFileAtomic( it->second, dst, error ) ) {
					return false;
				}
				outFiles[fn] = dst;
			}
		}
		return true;
	}

	std::filesystem::path stfsPath = packagePath;
	{
		std::ifstream probe( packagePath, std::ios::binary );
		char magic[2] {};
		if ( probe.read( magic, 2 ) && magic[0] == 'P' && magic[1] == 'K' ) {
			ZipArchive zip;
			if ( !zip.Open( packagePath, error ) ) {
				return false;
			}
			auto member = FindZipPackageMember( packagePath );
			if ( !member ) {
				error = packagePath.u8string() + ": expected one STFS package in the zip";
				return false;
			}
			const ZipEntry *e = nullptr;
			for ( const ZipEntry &cand : zip.Entries() ) {
				if ( !cand.isDir && cand.name == *member ) {
					e = &cand;
					break;
				}
			}
			if ( !e ) {
				error = "STFS member not found in zip";
				return false;
			}
			stfsPath = inputDir / "package.stfs";
			if ( !std::filesystem::is_regular_file( stfsPath, ec ) ||
				std::filesystem::file_size( stfsPath, ec ) != e->uncompSize ) {
				std::printf( "[setup] unpacking %s from zip...\n", e->name.c_str() );
				std::fflush( stdout );
				if ( !zip.ExtractToFile( *e, stfsPath, error ) ) {
					return false;
				}
			}
		}
	}

	qaaIo_t io {};
	if ( QAA_IoOpenFile( stfsPath.u8string().c_str(), &io ) != 0 ) {
		error = "could not open STFS package: " + stfsPath.u8string();
		return false;
	}
	char stfsErr[256] {};
	qaaStfs_t *stfs = QAA_StfsOpen( &io, stfsErr, sizeof( stfsErr ) );
	if ( !stfs ) {
		QAA_IoClose( &io );
		error = std::string( "invalid STFS package: " ) + stfsErr;
		return false;
	}

	bool ok = true;
	for ( const std::string &fn : wanted ) {
		int idx = QAA_StfsFind( stfs, fn.c_str() );
		if ( idx < 0 ) {
			continue;
		}
		qaaStfsFileInfo_t info {};
		if ( QAA_StfsFileInfo( stfs, idx, &info ) != 0 || info.directory ) {
			continue;
		}
		qaaIo_t fio {};
		if ( QAA_StfsOpenFile( stfs, idx, &fio ) != 0 ) {
			error = "failed to open " + fn + " inside STFS package";
			ok = false;
			break;
		}
		std::vector<uint8_t> data( static_cast<size_t>( fio.size ) );
		if ( !data.empty() && QAA_IoRead( &fio, 0, data.data(), data.size() ) != 0 ) {
			QAA_IoClose( &fio );
			error = "failed reading " + fn + " from STFS package";
			ok = false;
			break;
		}
		QAA_IoClose( &fio );
		std::filesystem::path dst = inputDir / fn;
		if ( !WriteFileAtomic( dst, data.data(), data.size(), error ) ) {
			ok = false;
			break;
		}
		outFiles[fn] = dst;
	}
	QAA_StfsClose( stfs );
	return ok;
}

bool IsWarningLine( const std::string &line ) {
	static const char *const kPrefixes[] = {
		"Unrecognized instruction",
		"Unable to decode",
		"ERROR",
		"WARNING",
		"Found a switch jump table",
	};
	for ( const char *p : kPrefixes ) {
		if ( line.compare( 0, std::strlen( p ), p ) == 0 ) {
			return true;
		}
	}
	return false;
}

std::optional<uint32_t> FindFirstHex8( const std::string &s, bool requirePrefix ) {
	for ( size_t i = 0; i < s.size(); i++ ) {
		if ( requirePrefix ) {
			if ( i + 10 > s.size() || s[i] != '0' || s[i + 1] != 'x' ) {
				continue;
			}
			i += 2;
		}
		if ( i + 8 > s.size() ) {
			break;
		}
		bool ok = true;
		for ( size_t k = 0; k < 8; k++ ) {
			char c = s[i + k];
			if ( !( ( c >= '0' && c <= '9' ) || ( c >= 'A' && c <= 'F' ) ) ) {
				ok = false;
				break;
			}
		}
		if ( ok ) {
			return static_cast<uint32_t>( std::strtoul( s.substr( i, 8 ).c_str(), nullptr, 16 ) );
		}
		if ( requirePrefix ) {
			i -= 2;
		}
	}
	return std::nullopt;
}

void PrintUsage() {
	std::printf(
		"FnQAA Setup — build Quake Arena Arcade's native game modules from your own package.\n\n"
		"Usage: fnqaa-setup [options]\n\n"
		"Options:\n"
		"  --package <path>    STFS package, XBLA .zip, or extracted folder\n"
		"                      (default: auto-detected next to FnQAA)\n"
		"  --install <dir>     Install the built modules into <dir> (default: engine dir)\n"
		"  --no-install        Leave built modules in <work>/bin\n"
		"  --work <dir>        Working directory for temporary build files\n"
		"  --setup-dir <dir>   Directory holding XenonRecomp and include/ (default: <exe>/setup)\n"
		"  --compiler <path>   Explicit path to zig or clang++\n"
		"  --no-download       Do not auto-download portable Zig if no compiler is found\n"
		"  --modules <list>    Comma-separated modules (default: qagame,cgame,ui)\n"
		"  --jobs <N>          Parallel compile threads (default: CPU count)\n"
		"  --keep-work         Keep temporary analysis and C++ files after completion\n"
		"  --strict            Fail on any analysis problem or recompiler warning\n"
		"  -h, --help          Show this help\n"
	);
}

struct Options {
	std::filesystem::path packagePath;
	std::filesystem::path installDir;
	bool noInstall = false;
	std::filesystem::path workDir;
	std::filesystem::path setupDir;
	std::filesystem::path compilerPath;
	bool noDownload = false;
	std::string modulesArg = "qagame,cgame,ui";
	int jobs = 0;
	bool keepWork = false;
	bool strict = false;
	bool showHelp = false;
};

bool ParseArgs( int argc, char **argv, Options &opts, std::string &error ) {
	for ( int i = 1; i < argc; i++ ) {
		std::string a = argv[i];
		auto needVal = [&]( const char *flag ) -> std::optional<std::string> {
			if ( i + 1 >= argc ) {
				error = std::string( "missing value for " ) + flag;
				return std::nullopt;
			}
			return std::string( argv[++i] );
		};
		if ( a == "-h" || a == "--help" ) {
			opts.showHelp = true;
			return true;
		} else if ( a == "--package" ) {
			auto v = needVal( "--package" );
			if ( !v ) return false;
			opts.packagePath = std::filesystem::u8path( *v );
		} else if ( a == "--install" ) {
			auto v = needVal( "--install" );
			if ( !v ) return false;
			opts.installDir = std::filesystem::u8path( *v );
		} else if ( a == "--no-install" ) {
			opts.noInstall = true;
		} else if ( a == "--work" || a == "--out" ) {
			auto v = needVal( a.c_str() );
			if ( !v ) return false;
			opts.workDir = std::filesystem::u8path( *v );
		} else if ( a == "--setup-dir" ) {
			auto v = needVal( "--setup-dir" );
			if ( !v ) return false;
			opts.setupDir = std::filesystem::u8path( *v );
		} else if ( a == "--compiler" ) {
			auto v = needVal( "--compiler" );
			if ( !v ) return false;
			opts.compilerPath = std::filesystem::u8path( *v );
		} else if ( a == "--no-download" ) {
			opts.noDownload = true;
		} else if ( a == "--modules" ) {
			auto v = needVal( "--modules" );
			if ( !v ) return false;
			opts.modulesArg = *v;
		} else if ( a == "--jobs" ) {
			auto v = needVal( "--jobs" );
			if ( !v ) return false;
			opts.jobs = std::atoi( v->c_str() );
		} else if ( a == "--keep-work" ) {
			opts.keepWork = true;
		} else if ( a == "--strict" ) {
			opts.strict = true;
		} else if ( !a.empty() && a[0] != '-' && opts.packagePath.empty() ) {
			/* Allow drag-and-dropping a package or zip directly onto fnqaa-setup.exe */
			opts.packagePath = std::filesystem::u8path( a );
		} else {
			error = "unknown option: " + a;
			return false;
		}
	}
	return true;
}

int RunSetup( int argc, char **argv ) {
	auto tStart = std::chrono::steady_clock::now();
	Options opts;
	std::string err;
	if ( !ParseArgs( argc, argv, opts, err ) ) {
		std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
		PrintUsage();
		return 1;
	}
	if ( opts.showHelp ) {
		PrintUsage();
		return 0;
	}

	std::filesystem::path exePath = GetExecutablePath( argc > 0 ? argv[0] : nullptr );
	std::filesystem::path exeDir = exePath.parent_path();
	std::error_code ec;

	/* Locate the release/engine directory if fnqaa / fnqaa-ded sits beside us. */
	std::filesystem::path engineDir;
	if ( std::filesystem::is_regular_file( exeDir / kClientName, ec ) ||
		std::filesystem::is_regular_file( exeDir / kServerName, ec ) ) {
		engineDir = exeDir;
	}

	/* Locate setup/ directory holding XenonRecomp, ui.json, recompiler.id, and include/. */
	std::filesystem::path setupDir = opts.setupDir;
	if ( setupDir.empty() ) {
		if ( std::filesystem::is_directory( exeDir / "setup", ec ) ) {
			setupDir = exeDir / "setup";
		} else if ( std::filesystem::is_directory( std::filesystem::current_path( ec ) / "setup", ec ) ) {
			setupDir = std::filesystem::current_path( ec ) / "setup";
		}
	}
	std::filesystem::path recompExe = setupDir / ( std::string( "XenonRecomp" ) + kExeExt );
	std::filesystem::path includeRoot = setupDir / "include";
	std::filesystem::path ppcContextSrc = includeRoot / "ppc_context.h";
	std::filesystem::path kernelTable = includeRoot / "xboxkrnl_table.inc";
	std::filesystem::path uiJsonPath = setupDir / "ui.json";
	std::filesystem::path recompIdPath = setupDir / "recompiler.id";

	if ( setupDir.empty() || !std::filesystem::is_regular_file( recompExe, ec ) ||
		!std::filesystem::is_regular_file( ppcContextSrc, ec ) ) {
		std::fprintf( stderr, "[setup] error: setup kit is incomplete (missing %s or %s).\n",
			recompExe.u8string().c_str(), ppcContextSrc.u8string().c_str() );
		std::fprintf( stderr, "[setup] keep fnqaa-setup beside the setup/ folder from the FnQAA release, or pass --setup-dir.\n" );
		return 1;
	}

	std::string recompilerId = "XenonRecomp (FnQAA)";
	{
		std::ifstream f( recompIdPath );
		if ( f ) {
			std::ostringstream ss;
			ss << f.rdbuf();
			std::string s = Trim( ss.str() );
			if ( !s.empty() ) {
				recompilerId = s;
			}
		}
	}

	/* Parse requested module list. */
	std::vector<const ModuleDef *> mods;
	{
		std::stringstream ss( opts.modulesArg );
		std::string tok;
		while ( std::getline( ss, tok, ',' ) ) {
			tok = Trim( tok );
			if ( tok.empty() ) continue;
			const ModuleDef *def = FindModuleDef( tok );
			if ( !def ) {
				std::fprintf( stderr, "[setup] error: unknown module '%s' (expected qagame, cgame, ui)\n", tok.c_str() );
				return 1;
			}
			mods.push_back( def );
		}
	}
	if ( mods.empty() ) {
		std::fprintf( stderr, "[setup] error: no modules specified\n" );
		return 1;
	}

	/* Find the user's Quake Arena Arcade package. */
	FoundPackage pkg;
	if ( !opts.packagePath.empty() ) {
		pkg.path = std::filesystem::absolute( opts.packagePath, ec );
		if ( !std::filesystem::exists( pkg.path, ec ) ) {
			std::fprintf( stderr, "[setup] error: package path does not exist: %s\n", pkg.path.u8string().c_str() );
			return 1;
		}
		if ( std::filesystem::is_regular_file( pkg.path, ec ) && FindZipPackageMember( pkg.path ).has_value() ) {
			pkg.kind = PackageKind::Zip;
		} else {
			pkg.kind = PackageKind::Package;
		}
	} else {
		std::vector<std::filesystem::path> roots;
		if ( !engineDir.empty() ) {
			roots.push_back( engineDir );
		}
		std::filesystem::path cwd = std::filesystem::current_path( ec );
		if ( cwd != engineDir ) {
			roots.push_back( cwd );
		}
		roots.push_back( cwd / "ref" / "package" );
		roots.push_back( cwd / "ref" );
		pkg = FindQaaPackage( roots );
	}
	if ( pkg.kind == PackageKind::None ) {
		std::filesystem::path where = engineDir.empty() ? std::filesystem::current_path( ec ) : engineDir;
		std::fprintf( stderr,
			"[setup] error: no Quake Arena Arcade package found in %s.\n"
			"[setup] Place your XBLA zip (\"Quake Arena Arcade (World) (XBLA).zip\"),\n"
			"[setup] extracted 584108C8/000D0000/... folder, Xbox 360 Content folder,\n"
			"[setup] or the STFS package file in that folder, or pass --package <path>.\n",
			where.u8string().c_str() );
		return 1;
	}

	/* If given an XBLA zip in a release folder, unpack the STFS package where the engine reads it. */
	std::filesystem::path installDest;
	if ( !opts.noInstall ) {
		installDest = opts.installDir.empty() ? engineDir : std::filesystem::absolute( opts.installDir, ec );
	}
	std::filesystem::path packageFile = pkg.path;
	if ( pkg.kind == PackageKind::Zip && !installDest.empty() ) {
		std::filesystem::path unpacked;
		if ( !UnpackPackageZip( pkg.path, installDest, unpacked, err ) ) {
			std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
			return 1;
		}
		packageFile = unpacked;
	}
	std::printf( "[setup] package: %s\n", packageFile.u8string().c_str() );
	std::fflush( stdout );

	/* Resolve or fetch the portable C++ compiler early so errors surface immediately. */
	CompilerInfo compiler;
	if ( !ResolveCompiler( opts.compilerPath, setupDir, !opts.noDownload, compiler, err ) ) {
		std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
		return 1;
	}
	std::printf( "[setup] compiler: %s\n", compiler.description.c_str() );
	std::fflush( stdout );

	/* Prepare working directory (default: temporary folder under user cache or temp dir). */
	bool autoWorkDir = opts.workDir.empty();
	std::filesystem::path workDir = autoWorkDir
		? ( DefaultToolchainCacheDir().parent_path() / "work" )
		: std::filesystem::absolute( opts.workDir, ec );
	if ( autoWorkDir ) {
		std::filesystem::remove_all( workDir, ec );
	}
	std::filesystem::create_directories( workDir, ec );
	if ( ec ) {
		std::fprintf( stderr, "[setup] error: could not create working directory %s\n", workDir.u8string().c_str() );
		return 1;
	}

	/* Copy ppc_context.h into workDir so XenonRecomp always reads a clean relative path. */
	if ( !CopyFileAtomic( ppcContextSrc, workDir / "ppc_context.h", err ) ) {
		std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
		return 1;
	}

	/* Extract XEX modules from the STFS package (read-only). */
	std::map<std::string, std::filesystem::path> inputs;
	if ( !ExtractInputs( packageFile, workDir / "input", inputs, err ) ) {
		std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
		return 1;
	}
	for ( const ModuleDef *m : mods ) {
		if ( inputs.find( m->xexFile ) == inputs.end() ) {
			std::fprintf( stderr, "[setup] error: %s was not found in the package\n", m->xexFile );
			return 1;
		}
	}

	/* Save default.xex's XEX header for the guest runtime's RtlImageXexHeaderField. */
	std::filesystem::path binDir = workDir / "bin";
	std::filesystem::create_directories( binDir, ec );
	std::filesystem::path exeHeaderOut;
	if ( auto it = inputs.find( "default.xex" ); it != inputs.end() ) {
		XexFile xex;
		if ( !xex.LoadFromFile( it->second, err ) ) {
			std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
			return 1;
		}
		exeHeaderOut = binDir / kExeHeaderName;
		if ( !WriteFileAtomic( exeHeaderOut, xex.raw.data(), xex.peOffset, err ) ) {
			std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
			return 1;
		}
	}

	/* Step 1: Analyse & statically recompile each module with XenonRecomp. */
	std::vector<ModuleBuildSpec> buildSpecs;
	bool anyStrictProblem = false;
	for ( const ModuleDef *m : mods ) {
		std::filesystem::path mdir = workDir / m->name;
		std::filesystem::path ppcDir = mdir / "ppc";
		std::filesystem::path genDir = m->isSubset ? ( mdir / "ppc_full" ) : ppcDir;
		std::filesystem::create_directories( genDir, ec );

		std::printf( "[setup] %s: analysing %s...\n", m->name, m->xexFile );
		std::fflush( stdout );

		ModuleImage img;
		if ( !img.LoadXex( inputs[m->xexFile], kernelTable, err ) ) {
			std::fprintf( stderr, "[setup] error: %s: %s\n", m->name, err.c_str() );
			return 1;
		}

		SubsetConfig subsetCfg;
		if ( m->isSubset ) {
			if ( !LoadSubsetConfig( uiJsonPath, subsetCfg, err ) ) {
				std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
				return 1;
			}
		}

		ModuleAnalysis an( img, subsetCfg.switches );
		an.Run();

		std::string xexRel = std::string( "../input/" ) + m->xexFile;
		std::string genRel = m->isSubset ? "ppc_full" : "ppc";
		std::string switchFile = std::string( m->name ) + "_switch.toml";
		std::string configFile = std::string( m->name ) + ".toml";

		std::string configText = an.ConfigToml( xexRel, genRel, switchFile );
		std::string switchText = an.SwitchToml();
		if ( !WriteFileAtomic( mdir / configFile, configText.data(), configText.size(), err ) ||
			!WriteFileAtomic( mdir / switchFile, switchText.data(), switchText.size(), err ) ) {
			std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
			return 1;
		}

		std::printf( "[setup] %s: running XenonRecomp...\n", m->name );
		std::fflush( stdout );
		ProcessResult rr = RunProcess( recompExe, { configFile, "../ppc_context.h" }, mdir );
		WriteFileAtomic( mdir / "xenonrecomp.log", rr.output.data(), rr.output.size(), err );
		if ( rr.launchFailed || rr.exitCode != 0 ) {
			std::fprintf( stderr, "%s\n[setup] error: XenonRecomp failed on %s (exit %d)\n",
				rr.output.c_str(), m->name, rr.exitCode );
			return 1;
		}

		/* Collect recompiler warnings excluding expected absent VMX helpers. */
		std::vector<std::string> absentHelpers;
		for ( const std::string &note : an.notes ) {
			if ( note.compare( 0, 7, "helper " ) == 0 ) {
				size_t sp = note.find( ' ', 7 );
				if ( sp != std::string::npos ) {
					absentHelpers.push_back( "__" + note.substr( 7, sp - 7 ) + " address is unspecified" );
				}
			}
		}
		std::vector<std::string> warnings;
		{
			std::istringstream iss( rr.output );
			std::string line;
			while ( std::getline( iss, line ) ) {
				if ( !line.empty() && line.back() == '\r' ) line.pop_back();
				if ( !IsWarningLine( line ) ) continue;
				bool expected = false;
				for ( const std::string &ah : absentHelpers ) {
					if ( line.find( ah ) != std::string::npos ) {
						expected = true;
						break;
					}
				}
				if ( !expected ) {
					warnings.push_back( line );
				}
			}
		}

		auto allFuncs = an.AllFunctions();
		std::vector<uint32_t> hooks;
		std::vector<std::string> problems = an.problems;
		std::vector<std::string> genErrors;

		if ( m->isSubset ) {
			SelectionResult sel = SelectSubsetFunctions( img, allFuncs, subsetCfg );
			SubsetOutput sub;
			if ( !SubsetGeneratedSources( genDir, ppcDir, sel.include, sub, err ) ) {
				std::fprintf( stderr, "[setup] error: %s: %s\n", m->name, err.c_str() );
				return 1;
			}
			hooks = sub.calledHooks;
			genErrors = sub.errors;

			/* Filter warnings & problems to kept subset functions, matching tools/recomp/build.py. */
			std::vector<std::string> filtWarn;
			for ( const std::string &w : warnings ) {
				auto addr = FindFirstHex8( w, true );
				if ( !addr || ( sel.Owner( *addr ) && sub.kept.find( *sel.Owner( *addr ) ) != sub.kept.end() ) ) {
					filtWarn.push_back( w );
				}
			}
			warnings = std::move( filtWarn );

			std::vector<std::string> filtProb;
			for ( const std::string &p : problems ) {
				auto addr = FindFirstHex8( p, false );
				if ( !addr || ( sel.Owner( *addr ) && sub.kept.find( *sel.Owner( *addr ) ) != sub.kept.end() ) ) {
					filtProb.push_back( p );
				}
			}
			problems = std::move( filtProb );

			std::printf( "[setup] %s: kept %zu of %zu functions (%llu bytes), %zu host hooks\n",
				m->name, sub.kept.size(), allFuncs.size(),
				static_cast<unsigned long long>( sel.IncludeBytes() ), hooks.size() );
		} else {
			std::printf( "[setup] %s: %zu functions (%zu .pdata, %zu outside .pdata, %zu chunks), %zu jump tables, %zu SEH functions\n",
				m->name, allFuncs.size(), img.pdata.size(), an.gapFunctions.size(), an.chunks.size(),
				an.switches.size(), an.seh.size() );
		}

		for ( const std::string &p : problems ) {
			std::printf( "[setup] %s: ANALYSIS PROBLEM: %s\n", m->name, p.c_str() );
			anyStrictProblem = true;
		}
		for ( const std::string &w : warnings ) {
			std::printf( "[setup] %s: RECOMPILER: %s\n", m->name, w.c_str() );
			anyStrictProblem = true;
		}
		for ( const std::string &ge : genErrors ) {
			std::printf( "[setup] %s: GENERATED: %s\n", m->name, ge.c_str() );
			anyStrictProblem = true;
		}
		std::fflush( stdout );

		std::filesystem::path glueCpp;
		if ( !WriteModuleGlue( mdir / "glue", m->name, img, an, recompilerId,
			hooks, !m->isSubset, !compiler.supportsEmbed, glueCpp, err ) ) {
			std::fprintf( stderr, "[setup] error: %s: %s\n", m->name, err.c_str() );
			return 1;
		}

		ModuleBuildSpec spec;
		spec.name = m->name;
		spec.ppcDir = ppcDir;
		spec.glueDir = mdir / "glue";
		spec.objDir = mdir / "obj";
		spec.outLibPath = binDir / ( std::string( kLibPrefix ) + "qaa_" + m->name + kLibSuffix );
		buildSpecs.push_back( std::move( spec ) );
	}

	if ( opts.strict && anyStrictProblem ) {
		std::fprintf( stderr, "[setup] error: analysis or recompiler warnings encountered under --strict\n" );
		return 1;
	}

	/* Step 2: Compile & link all modules in parallel. */
	int jobs = opts.jobs > 0 ? opts.jobs : static_cast<int>( std::thread::hardware_concurrency() );
	if ( jobs < 1 ) {
		jobs = 4;
	}
	if ( !CompileAndLinkModules( compiler, includeRoot, workDir, buildSpecs, jobs, err ) ) {
		std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
		return 1;
	}

	/* Step 3: Install next to the engine (or leave in workDir/bin). */
	if ( !installDest.empty() ) {
		std::vector<std::string> installedNames;
		for ( const ModuleBuildSpec &spec : buildSpecs ) {
			std::filesystem::path dst = installDest / spec.outLibPath.filename();
			if ( !CopyFileAtomic( spec.outLibPath, dst, err ) ) {
				std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
				return 1;
			}
			installedNames.push_back( dst.filename().u8string() );
		}
		if ( !exeHeaderOut.empty() ) {
			std::filesystem::path dst = installDest / kExeHeaderName;
			if ( !CopyFileAtomic( exeHeaderOut, dst, err ) ) {
				std::fprintf( stderr, "[setup] error: %s\n", err.c_str() );
				return 1;
			}
			installedNames.push_back( kExeHeaderName );
		}
		std::printf( "[setup] installed " );
		for ( size_t i = 0; i < installedNames.size(); i++ ) {
			if ( i > 0 ) std::printf( ", " );
			std::printf( "%s", installedNames[i].c_str() );
		}
		std::printf( " into %s\n", installDest.u8string().c_str() );
	} else {
		std::printf( "[setup] built modules in %s\n", binDir.u8string().c_str() );
	}

	/* Clean up temporary build files if using the auto work dir and not keeping them. */
	if ( autoWorkDir && !opts.keepWork ) {
		std::filesystem::remove_all( workDir, ec );
	}

	auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
		std::chrono::steady_clock::now() - tStart ).count();
	if ( !engineDir.empty() && !installDest.empty() &&
		std::filesystem::weakly_canonical( installDest, ec ) == std::filesystem::weakly_canonical( engineDir, ec ) ) {
		std::printf( "[setup] done in %llds! Start %s to play.\n",
			static_cast<long long>( elapsed ), ( engineDir / kClientName ).u8string().c_str() );
	} else {
		std::printf( "[setup] done in %llds.\n", static_cast<long long>( elapsed ) );
	}
	std::fflush( stdout );
	return 0;
}

} // namespace

int main( int argc, char **argv ) {
	int rc = RunSetup( argc, argv );
	PauseIfExplorer();
	return rc;
}
