/*
===========================================================================
FnQAA: Portable C++ compiler discovery/fetching (pinned Zig 0.17.1 or
system Clang on Linux), process runner, and parallel module compiler.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#include "qaa_toolchain.h"
#include "qaa_aes.h"
#include "qaa_zip.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace qaa_setup {

namespace {

constexpr const char *kZigVersion = "0.17.1";
#ifdef _WIN32
constexpr const char *kZigDirName = "zig-x86_64-windows-0.17.1";
constexpr const char *kZigArchiveName = "zig-x86_64-windows-0.17.1.zip";
constexpr const char *kZigUrl = "https://ziglang.org/download/0.17.1/zig-x86_64-windows-0.17.1.zip";
constexpr const char *kZigSha256 = "b03f477a1943673e02aca0f570e8030dffd536ce1f45cbc4d3326ec31159562e";
constexpr const char *kZigExeName = "zig.exe";
#else
constexpr const char *kZigDirName = "zig-x86_64-linux-0.17.1";
constexpr const char *kZigArchiveName = "zig-x86_64-linux-0.17.1.tar.xz";
constexpr const char *kZigUrl = "https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz";
constexpr const char *kZigSha256 = "3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a";
constexpr const char *kZigExeName = "zig";
#endif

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

std::string FirstLine( const std::string &s ) {
	size_t nl = s.find_first_of( "\r\n" );
	return Trim( nl == std::string::npos ? s : s.substr( 0, nl ) );
}

bool Sha256File( const std::filesystem::path &path, std::string &outHex, std::string &error ) {
	std::ifstream f( path, std::ios::binary );
	if ( !f ) {
		error = "could not open file for SHA-256 verification: " + path.u8string();
		return false;
	}
	qaaSha256_t ctx;
	QAA_Sha256Init( &ctx );
	char buf[65536];
	while ( f ) {
		f.read( buf, sizeof( buf ) );
		std::streamsize got = f.gcount();
		if ( got > 0 ) {
			QAA_Sha256Update( &ctx, buf, static_cast<size_t>( got ) );
		}
	}
	uint8_t digest[32];
	char hex[65];
	QAA_Sha256Final( &ctx, digest );
	QAA_Sha256Hex( digest, hex );
	outHex = hex;
	return true;
}

#ifdef _WIN32

std::wstring Utf8ToWide( const std::string &s ) {
	if ( s.empty() ) {
		return {};
	}
	int n = MultiByteToWideChar( CP_UTF8, 0, s.data(), static_cast<int>( s.size() ), nullptr, 0 );
	if ( n <= 0 ) {
		return {};
	}
	std::wstring w( static_cast<size_t>( n ), L'\0' );
	MultiByteToWideChar( CP_UTF8, 0, s.data(), static_cast<int>( s.size() ), w.data(), n );
	return w;
}

std::wstring QuoteWinArg( const std::wstring &arg ) {
	if ( !arg.empty() && arg.find_first_of( L" \t\n\v\"" ) == std::wstring::npos ) {
		return arg;
	}
	std::wstring out = L"\"";
	size_t backslashes = 0;
	for ( wchar_t c : arg ) {
		if ( c == L'\\' ) {
			backslashes++;
		} else if ( c == L'"' ) {
			out.append( backslashes * 2 + 1, L'\\' );
			out += L'"';
			backslashes = 0;
		} else {
			out.append( backslashes, L'\\' );
			backslashes = 0;
			out += c;
		}
	}
	out.append( backslashes * 2, L'\\' );
	out += L'"';
	return out;
}

std::wstring ToLowerWide( std::wstring s ) {
	for ( wchar_t &c : s ) {
		if ( c >= L'A' && c <= L'Z' ) {
			c = static_cast<wchar_t>( c - L'A' + L'a' );
		}
	}
	return s;
}

std::vector<wchar_t> BuildWinEnvBlock( const std::vector<std::pair<std::string, std::string>> &overrides ) {
	std::vector<std::wstring> overrideKeys;
	overrideKeys.reserve( overrides.size() );
	for ( const auto &kv : overrides ) {
		overrideKeys.push_back( ToLowerWide( Utf8ToWide( kv.first ) ) );
	}

	std::vector<std::wstring> entries;
	LPWCH raw = GetEnvironmentStringsW();
	if ( raw ) {
		for ( const wchar_t *p = raw; *p != L'\0'; p += std::wcslen( p ) + 1 ) {
			std::wstring entry( p );
			size_t eq = entry.find( L'=' );
			bool skip = false;
			if ( eq != std::wstring::npos && eq > 0 ) {
				std::wstring k = ToLowerWide( entry.substr( 0, eq ) );
				for ( const auto &ok : overrideKeys ) {
					if ( k == ok ) {
						skip = true;
						break;
					}
				}
			}
			if ( !skip ) {
				entries.push_back( std::move( entry ) );
			}
		}
		FreeEnvironmentStringsW( raw );
	}
	for ( const auto &kv : overrides ) {
		entries.push_back( Utf8ToWide( kv.first ) + L"=" + Utf8ToWide( kv.second ) );
	}

	std::vector<wchar_t> block;
	for ( const auto &e : entries ) {
		block.insert( block.end(), e.begin(), e.end() );
		block.push_back( L'\0' );
	}
	block.push_back( L'\0' );
	return block;
}

std::optional<std::filesystem::path> FindOnPath( const std::string &name ) {
	std::wstring wname = Utf8ToWide( name );
	wchar_t buf[32768];
	DWORD n = SearchPathW( nullptr, wname.c_str(), nullptr, static_cast<DWORD>( sizeof( buf ) / sizeof( buf[0] ) ), buf, nullptr );
	if ( n > 0 && n < sizeof( buf ) / sizeof( buf[0] ) ) {
		return std::filesystem::path( buf );
	}
	return std::nullopt;
}

bool DownloadFileHttps( const std::string &url, const std::filesystem::path &destPath,
	std::string &outSha256Hex, std::string &error ) {
	std::wstring wurl = Utf8ToWide( url );
	URL_COMPONENTS uc {};
	uc.dwStructSize = sizeof( uc );
	wchar_t hostBuf[256] {};
	wchar_t pathBuf[2048] {};
	uc.lpszHostName = hostBuf;
	uc.dwHostNameLength = static_cast<DWORD>( sizeof( hostBuf ) / sizeof( hostBuf[0] ) );
	uc.lpszUrlPath = pathBuf;
	uc.dwUrlPathLength = static_cast<DWORD>( sizeof( pathBuf ) / sizeof( pathBuf[0] ) );
	if ( !WinHttpCrackUrl( wurl.c_str(), 0, 0, &uc ) ) {
		error = "invalid download URL: " + url;
		return false;
	}

	HINTERNET session = WinHttpOpen( L"FnQAA-Setup/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
	if ( !session ) {
		session = WinHttpOpen( L"FnQAA-Setup/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
			WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0 );
	}
	if ( !session ) {
		error = "WinHttpOpen failed (error " + std::to_string( GetLastError() ) + ")";
		return false;
	}

	/* Prefer TLS 1.2 + TLS 1.3; fall back to TLS 1.2 on older Windows 10 builds. */
	DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000u;
	if ( !WinHttpSetOption( session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof( protos ) ) ) {
		protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
		WinHttpSetOption( session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof( protos ) );
	}
	WinHttpSetTimeouts( session, 15000, 15000, 30000, 60000 );

	HINTERNET conn = WinHttpConnect( session, hostBuf, uc.nPort, 0 );
	if ( !conn ) {
		DWORD err = GetLastError();
		WinHttpCloseHandle( session );
		error = "could not connect to " + url + " (WinHTTP error " + std::to_string( err ) + ")";
		return false;
	}

	DWORD reqFlags = ( uc.nScheme == INTERNET_SCHEME_HTTPS ) ? WINHTTP_FLAG_SECURE : 0;
	HINTERNET req = WinHttpOpenRequest( conn, L"GET", pathBuf, nullptr,
		WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags );
	if ( !req ) {
		DWORD err = GetLastError();
		WinHttpCloseHandle( conn );
		WinHttpCloseHandle( session );
		error = "WinHttpOpenRequest failed (error " + std::to_string( err ) + ")";
		return false;
	}

	DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
	WinHttpSetOption( req, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof( redirectPolicy ) );

	if ( !WinHttpSendRequest( req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0 ) ||
		!WinHttpReceiveResponse( req, nullptr ) ) {
		DWORD err = GetLastError();
		WinHttpCloseHandle( req );
		WinHttpCloseHandle( conn );
		WinHttpCloseHandle( session );
		error = "HTTPS request failed for " + url + " (WinHTTP error " + std::to_string( err ) + ")";
		return false;
	}

	DWORD status = 0;
	DWORD statusSize = sizeof( status );
	WinHttpQueryHeaders( req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
		WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX );
	if ( status != 200 ) {
		WinHttpCloseHandle( req );
		WinHttpCloseHandle( conn );
		WinHttpCloseHandle( session );
		error = "HTTP " + std::to_string( status ) + " downloading " + url;
		return false;
	}

	uint64_t totalLen = 0;
	wchar_t lenBuf[64] {};
	DWORD lenBufSize = sizeof( lenBuf );
	if ( WinHttpQueryHeaders( req, WINHTTP_QUERY_CONTENT_LENGTH,
		WINHTTP_HEADER_NAME_BY_INDEX, lenBuf, &lenBufSize, WINHTTP_NO_HEADER_INDEX ) ) {
		totalLen = std::wcstoull( lenBuf, nullptr, 10 );
	}

	std::error_code ec;
	if ( destPath.has_parent_path() ) {
		std::filesystem::create_directories( destPath.parent_path(), ec );
	}
	FILE *out = _wfopen( destPath.c_str(), L"wb" );
	if ( !out ) {
		WinHttpCloseHandle( req );
		WinHttpCloseHandle( conn );
		WinHttpCloseHandle( session );
		error = "could not create file: " + destPath.u8string();
		return false;
	}

	qaaSha256_t sha;
	QAA_Sha256Init( &sha );
	std::vector<uint8_t> buf( 65536 );
	uint64_t received = 0;
	auto lastPrint = std::chrono::steady_clock::now();
	bool ok = true;

	while ( true ) {
		DWORD got = 0;
		if ( !WinHttpReadData( req, buf.data(), static_cast<DWORD>( buf.size() ), &got ) ) {
			error = "network read error while downloading Zig (WinHTTP error " + std::to_string( GetLastError() ) + ")";
			ok = false;
			break;
		}
		if ( got == 0 ) {
			break;
		}
		if ( std::fwrite( buf.data(), 1, got, out ) != got ) {
			error = "disk write error while saving Zig archive";
			ok = false;
			break;
		}
		QAA_Sha256Update( &sha, buf.data(), got );
		received += got;

		auto now = std::chrono::steady_clock::now();
		if ( std::chrono::duration_cast<std::chrono::milliseconds>( now - lastPrint ).count() >= 250 ) {
			lastPrint = now;
			if ( totalLen > 0 ) {
				unsigned pct = static_cast<unsigned>( ( received * 100 ) / totalLen );
				std::printf( "\r[setup] downloading portable compiler (Zig %s)... %llu / %llu MB (%u%%)   ",
					kZigVersion,
					static_cast<unsigned long long>( received >> 20 ),
					static_cast<unsigned long long>( totalLen >> 20 ), pct );
			} else {
				std::printf( "\r[setup] downloading portable compiler (Zig %s)... %llu MB   ",
					kZigVersion, static_cast<unsigned long long>( received >> 20 ) );
			}
			std::fflush( stdout );
		}
	}

	std::fclose( out );
	WinHttpCloseHandle( req );
	WinHttpCloseHandle( conn );
	WinHttpCloseHandle( session );
	std::printf( "\n" );
	std::fflush( stdout );

	if ( !ok ) {
		std::filesystem::remove( destPath, ec );
		return false;
	}
	if ( totalLen > 0 && received != totalLen ) {
		std::filesystem::remove( destPath, ec );
		error = "incomplete download (" + std::to_string( received ) + " of " + std::to_string( totalLen ) + " bytes)";
		return false;
	}

	uint8_t digest[32];
	char hex[65];
	QAA_Sha256Final( &sha, digest );
	QAA_Sha256Hex( digest, hex );
	outSha256Hex = hex;
	return true;
}

#else /* POSIX / Linux */

std::optional<std::filesystem::path> FindOnPath( const std::string &name ) {
	const char *pathEnv = std::getenv( "PATH" );
	if ( !pathEnv ) {
		return std::nullopt;
	}
	std::string pathStr( pathEnv );
	size_t start = 0;
	while ( start <= pathStr.size() ) {
		size_t colon = pathStr.find( ':', start );
		std::string dir = ( colon == std::string::npos ) ? pathStr.substr( start ) : pathStr.substr( start, colon - start );
		if ( !dir.empty() ) {
			std::filesystem::path cand = std::filesystem::path( dir ) / name;
			if ( access( cand.c_str(), X_OK ) == 0 ) {
				std::error_code ec;
				if ( std::filesystem::is_regular_file( cand, ec ) ) {
					return cand;
				}
			}
		}
		if ( colon == std::string::npos ) {
			break;
		}
		start = colon + 1;
	}
	return std::nullopt;
}

bool DownloadFileHttps( const std::string &url, const std::filesystem::path &destPath,
	std::string &outSha256Hex, std::string &error ) {
	std::error_code ec;
	if ( destPath.has_parent_path() ) {
		std::filesystem::create_directories( destPath.parent_path(), ec );
	}
	std::printf( "[setup] downloading portable compiler (Zig %s)...\n", kZigVersion );
	std::fflush( stdout );

	ProcessResult r;
	if ( auto curl = FindOnPath( "curl" ) ) {
		r = RunProcess( *curl, { "-fSL", "--retry", "3", "-o", destPath.u8string(), url } );
	} else if ( auto wget = FindOnPath( "wget" ) ) {
		r = RunProcess( *wget, { "-q", "-O", destPath.u8string(), url } );
	} else {
		error = "neither curl nor wget was found to download Zig (install clang or curl, or pass --compiler)";
		return false;
	}
	if ( r.launchFailed || r.exitCode != 0 ) {
		std::filesystem::remove( destPath, ec );
		error = "failed downloading " + url + ": " + Trim( r.output );
		return false;
	}
	return Sha256File( destPath, outSha256Hex, error );
}

#endif

bool ProbeCompilerEmbed( const CompilerInfo &compiler ) {
	std::error_code ec;
	std::filesystem::path tmp = std::filesystem::temp_directory_path( ec ) / "fnqaa_embed_probe.cpp";
	{
		std::ofstream f( tmp, std::ios::trunc );
		f << "#if !defined(__has_embed)\n#error no embed\n#endif\nint x;\n";
	}
	std::vector<std::string> args;
	std::vector<std::pair<std::string, std::string>> env;
	if ( compiler.kind == CompilerKind::Zig ) {
		args.push_back( "c++" );
		if ( !compiler.zigCacheDir.empty() ) {
			std::filesystem::create_directories( compiler.zigCacheDir, ec );
			std::string c = compiler.zigCacheDir.u8string();
			env.emplace_back( "ZIG_LOCAL_CACHE_DIR", c );
			env.emplace_back( "ZIG_GLOBAL_CACHE_DIR", c );
		}
	}
	args.push_back( "-std=c++20" );
	args.push_back( "-fsyntax-only" );
	args.push_back( tmp.u8string() );
	ProcessResult r = RunProcess( compiler.path, args, {}, env );
	std::filesystem::remove( tmp, ec );
	return !r.launchFailed && r.exitCode == 0;
}

bool CheckZigWorks( const std::filesystem::path &zigPath, std::string &verOut ) {
	ProcessResult r = RunProcess( zigPath, { "version" } );
	if ( r.launchFailed || r.exitCode != 0 ) {
		return false;
	}
	verOut = FirstLine( r.output );
	return !verOut.empty();
}

bool CheckClangWorks( const std::filesystem::path &clangPath, std::string &verOut ) {
	ProcessResult r = RunProcess( clangPath, { "--version" } );
	if ( r.launchFailed || r.exitCode != 0 ) {
		return false;
	}
	verOut = FirstLine( r.output );
	return verOut.find( "clang" ) != std::string::npos || verOut.find( "Clang" ) != std::string::npos;
}

bool WriteModuleStubC( const std::filesystem::path &stubPath, std::string &error ) {
	static const char kStubSource[] =
		"/* Generated by fnqaa-setup: freestanding runtime stub for -nostdlib guest modules. */\n"
		"#include <stddef.h>\n"
		"#include <stdint.h>\n"
		"\n"
		"#ifdef _WIN32\n"
		"int _fltused = 1;\n"
		"\n"
		"int __stdcall _DllMainCRTStartup(void *hinst, unsigned long reason, void *reserved) {\n"
		"    (void)hinst;\n"
		"    (void)reason;\n"
		"    (void)reserved;\n"
		"    return 1;\n"
		"}\n"
		"\n"
		"/* Windows x64 stack-probe helper: probes every 4 KiB guard page without clobbering registers. */\n"
		"__attribute__((naked)) void ___chkstk_ms(void) {\n"
		"    __asm__ volatile(\n"
		"        \"pushq %rcx\\n\\t\"\n"
		"        \"pushq %rax\\n\\t\"\n"
		"        \"cmpq $0x1000, %rax\\n\\t\"\n"
		"        \"leaq 24(%rsp), %rcx\\n\\t\"\n"
		"        \"jb 2f\\n\\t\"\n"
		"        \"1:\\n\\t\"\n"
		"        \"subq $0x1000, %rcx\\n\\t\"\n"
		"        \"orq $0x0, (%rcx)\\n\\t\"\n"
		"        \"subq $0x1000, %rax\\n\\t\"\n"
		"        \"cmpq $0x1000, %rax\\n\\t\"\n"
		"        \"ja 1b\\n\\t\"\n"
		"        \"2:\\n\\t\"\n"
		"        \"subq %rax, %rcx\\n\\t\"\n"
		"        \"orq $0x0, (%rcx)\\n\\t\"\n"
		"        \"popq %rax\\n\\t\"\n"
		"        \"popq %rcx\\n\\t\"\n"
		"        \"ret\\n\\t\"\n"
		"    );\n"
		"}\n"
		"__attribute__((alias(\"___chkstk_ms\"))) void __chkstk(void);\n"
		"#define QAA_STUB_VIS\n"
		"#else\n"
		"#define QAA_STUB_VIS __attribute__((visibility(\"hidden\")))\n"
		"#endif\n"
		"\n"
		"QAA_STUB_VIS void *memset(void *dst, int c, size_t n) {\n"
		"    unsigned char *d = (unsigned char *)dst;\n"
		"    unsigned char v = (unsigned char)c;\n"
		"    for (size_t i = 0; i < n; i++) d[i] = v;\n"
		"    return dst;\n"
		"}\n"
		"\n"
		"QAA_STUB_VIS void *memcpy(void *dst, const void *src, size_t n) {\n"
		"    unsigned char *d = (unsigned char *)dst;\n"
		"    const unsigned char *s = (const unsigned char *)src;\n"
		"    for (size_t i = 0; i < n; i++) d[i] = s[i];\n"
		"    return dst;\n"
		"}\n"
		"\n"
		"QAA_STUB_VIS void *memmove(void *dst, const void *src, size_t n) {\n"
		"    unsigned char *d = (unsigned char *)dst;\n"
		"    const unsigned char *s = (const unsigned char *)src;\n"
		"    if (d < s) {\n"
		"        for (size_t i = 0; i < n; i++) d[i] = s[i];\n"
		"    } else if (d > s) {\n"
		"        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];\n"
		"    }\n"
		"    return dst;\n"
		"}\n"
		"\n"
		"QAA_STUB_VIS double sqrt(double x) {\n"
		"    double r;\n"
		"    __asm__(\"sqrtsd %1, %0\" : \"=x\"(r) : \"x\"(x));\n"
		"    return r;\n"
		"}\n"
		"\n"
		"QAA_STUB_VIS float sqrtf(float x) {\n"
		"    float r;\n"
		"    __asm__(\"sqrtss %1, %0\" : \"=x\"(r) : \"x\"(x));\n"
		"    return r;\n"
		"}\n";

	std::ofstream f( stubPath, std::ios::binary | std::ios::trunc );
	if ( !f ) {
		error = "could not write module stub: " + stubPath.u8string();
		return false;
	}
	f.write( kStubSource, sizeof( kStubSource ) - 1 );
	if ( !f ) {
		error = "failed writing module stub: " + stubPath.u8string();
		return false;
	}
	return true;
}

} // namespace

ProcessResult RunProcess( const std::filesystem::path &exe,
	const std::vector<std::string> &args,
	const std::filesystem::path &cwd,
	const std::vector<std::pair<std::string, std::string>> &envOverrides ) {
	ProcessResult res;
#ifdef _WIN32
	std::wstring cmd = QuoteWinArg( exe.wstring() );
	for ( const std::string &a : args ) {
		cmd += L' ';
		cmd += QuoteWinArg( Utf8ToWide( a ) );
	}

	SECURITY_ATTRIBUTES sa {};
	sa.nLength = sizeof( sa );
	sa.bInheritHandle = TRUE;

	HANDLE hRead = nullptr, hWrite = nullptr;
	if ( !CreatePipe( &hRead, &hWrite, &sa, 0 ) ) {
		res.launchFailed = true;
		res.output = "CreatePipe failed";
		return res;
	}
	SetHandleInformation( hRead, HANDLE_FLAG_INHERIT, 0 );

	STARTUPINFOW si {};
	si.cb = sizeof( si );
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = hWrite;
	si.hStdError = hWrite;
	si.hStdInput = GetStdHandle( STD_INPUT_HANDLE );

	std::vector<wchar_t> envBlock;
	void *envPtr = nullptr;
	DWORD createFlags = 0;
	if ( !envOverrides.empty() ) {
		envBlock = BuildWinEnvBlock( envOverrides );
		envPtr = envBlock.data();
		createFlags |= CREATE_UNICODE_ENVIRONMENT;
	}

	std::wstring cwdW = cwd.empty() ? std::wstring() : cwd.wstring();
	PROCESS_INFORMATION pi {};
	std::vector<wchar_t> cmdMut( cmd.begin(), cmd.end() );
	cmdMut.push_back( L'\0' );

	BOOL ok = CreateProcessW(
		exe.wstring().c_str(),
		cmdMut.data(),
		nullptr,
		nullptr,
		TRUE,
		createFlags,
		envPtr,
		cwdW.empty() ? nullptr : cwdW.c_str(),
		&si,
		&pi );
	CloseHandle( hWrite );
	if ( !ok ) {
		DWORD err = GetLastError();
		CloseHandle( hRead );
		res.launchFailed = true;
		res.output = "CreateProcessW failed for " + exe.u8string() + " (error " + std::to_string( err ) + ")";
		return res;
	}

	char buf[4096];
	DWORD got = 0;
	while ( ReadFile( hRead, buf, sizeof( buf ), &got, nullptr ) && got > 0 ) {
		res.output.append( buf, got );
	}
	CloseHandle( hRead );

	WaitForSingleObject( pi.hProcess, INFINITE );
	DWORD code = 1;
	GetExitCodeProcess( pi.hProcess, &code );
	CloseHandle( pi.hProcess );
	CloseHandle( pi.hThread );
	res.exitCode = static_cast<int>( code );
	return res;
#else
	int pipefd[2];
	if ( pipe( pipefd ) != 0 ) {
		res.launchFailed = true;
		res.output = "pipe() failed";
		return res;
	}
	pid_t pid = fork();
	if ( pid < 0 ) {
		close( pipefd[0] );
		close( pipefd[1] );
		res.launchFailed = true;
		res.output = "fork() failed";
		return res;
	}
	if ( pid == 0 ) {
		close( pipefd[0] );
		dup2( pipefd[1], STDOUT_FILENO );
		dup2( pipefd[1], STDERR_FILENO );
		close( pipefd[1] );
		if ( !cwd.empty() ) {
			if ( chdir( cwd.c_str() ) != 0 ) {
				_exit( 127 );
			}
		}
		for ( const auto &kv : envOverrides ) {
			setenv( kv.first.c_str(), kv.second.c_str(), 1 );
		}
		std::vector<char *> argv;
		argv.reserve( args.size() + 2 );
		std::string exeStr = exe.u8string();
		argv.push_back( const_cast<char *>( exeStr.c_str() ) );
		for ( const std::string &a : args ) {
			argv.push_back( const_cast<char *>( a.c_str() ) );
		}
		argv.push_back( nullptr );
		execvp( exeStr.c_str(), argv.data() );
		_exit( 127 );
	}
	close( pipefd[1] );
	char buf[4096];
	ssize_t n = 0;
	while ( ( n = read( pipefd[0], buf, sizeof( buf ) ) ) > 0 ) {
		res.output.append( buf, static_cast<size_t>( n ) );
	}
	close( pipefd[0] );
	int status = 0;
	while ( waitpid( pid, &status, 0 ) < 0 && errno == EINTR ) {}
	if ( WIFEXITED( status ) ) {
		res.exitCode = WEXITSTATUS( status );
		if ( res.exitCode == 127 ) {
			res.launchFailed = true;
		}
	} else {
		res.exitCode = -1;
	}
	return res;
#endif
}

std::filesystem::path DefaultToolchainCacheDir() {
#ifdef _WIN32
	if ( const wchar_t *localAppData = _wgetenv( L"LOCALAPPDATA" ) ) {
		if ( localAppData[0] != L'\0' ) {
			return std::filesystem::path( localAppData ) / L"FnQAA" / L"toolchain";
		}
	}
	if ( const wchar_t *userProf = _wgetenv( L"USERPROFILE" ) ) {
		if ( userProf[0] != L'\0' ) {
			return std::filesystem::path( userProf ) / L".cache" / L"fnqaa" / L"toolchain";
		}
	}
	return std::filesystem::temp_directory_path() / "fnqaa-toolchain";
#else
	if ( const char *xdg = std::getenv( "XDG_CACHE_HOME" ) ) {
		if ( xdg[0] != '\0' ) {
			return std::filesystem::path( xdg ) / "fnqaa" / "toolchain";
		}
	}
	if ( const char *home = std::getenv( "HOME" ) ) {
		if ( home[0] != '\0' ) {
			return std::filesystem::path( home ) / ".cache" / "fnqaa" / "toolchain";
		}
	}
	return std::filesystem::temp_directory_path() / "fnqaa-toolchain";
#endif
}

bool ResolveCompiler( const std::filesystem::path &explicitPath,
	const std::filesystem::path &setupDir,
	bool allowDownload,
	CompilerInfo &out,
	std::string &error ) {
	out = {};
	std::filesystem::path cacheDir = DefaultToolchainCacheDir();
	out.zigCacheDir = cacheDir / "zig-cache";
	std::error_code ec;

	auto acceptZig = [&]( const std::filesystem::path &p ) -> bool {
		if ( !std::filesystem::is_regular_file( p, ec ) ) {
			return false;
		}
		std::string ver;
		if ( !CheckZigWorks( p, ver ) ) {
			return false;
		}
		out.kind = CompilerKind::Zig;
		out.path = std::filesystem::weakly_canonical( p, ec );
		if ( ec ) {
			out.path = p;
		}
		out.supportsEmbed = ( ver.compare( 0, 5, "0.17." ) == 0 || ver.compare( 0, 5, "0.16." ) == 0 ||
			ver.compare( 0, 5, "0.15." ) == 0 || ver.compare( 0, 5, "0.14." ) == 0 )
			? true : ProbeCompilerEmbed( out );
		out.description = "Zig " + ver + " (" + out.path.u8string() + ")";
		return true;
	};

	/* 1. Explicit --compiler or FNQAA_COMPILER */
	std::filesystem::path req = explicitPath;
	if ( req.empty() ) {
		if ( const char *env = std::getenv( "FNQAA_COMPILER" ); env && env[0] ) {
			req = std::filesystem::u8path( env );
		}
	}
	if ( !req.empty() ) {
		if ( !std::filesystem::is_regular_file( req, ec ) && !req.has_parent_path() ) {
			if ( auto resolved = FindOnPath( req.u8string() ) ) {
				req = *resolved;
			}
		}
		std::string ver;
		std::string fn = req.filename().u8string();
		std::string low = fn;
		for ( char &c : low ) {
			c = static_cast<char>( std::tolower( static_cast<unsigned char>( c ) ) );
		}
		if ( low.find( "zig" ) != std::string::npos ) {
			if ( acceptZig( req ) ) {
				return true;
			}
			error = "specified Zig compiler is not runnable: " + req.u8string();
			return false;
		}
		if ( CheckClangWorks( req, ver ) ) {
			out.kind = CompilerKind::Clang;
			out.path = req;
			out.supportsEmbed = ProbeCompilerEmbed( out );
			out.description = ver + " (" + out.path.u8string() + ")";
			return true;
		}
		error = "specified compiler is not a runnable Zig or Clang executable: " + req.u8string();
		return false;
	}

	/* 2. Bundled/side-by-side Zig under <setupDir>/toolchain/ */
	if ( !setupDir.empty() ) {
		std::filesystem::path tcDir = setupDir / "toolchain";
		if ( acceptZig( tcDir / kZigExeName ) ) {
			return true;
		}
		if ( std::filesystem::is_directory( tcDir, ec ) ) {
			for ( const auto &ent : std::filesystem::directory_iterator( tcDir, ec ) ) {
				if ( ent.is_directory( ec ) && acceptZig( ent.path() / kZigExeName ) ) {
					return true;
				}
			}
		}
	}

	/* 3. Cached pinned Zig in user cache */
	std::filesystem::path cachedZigDir = cacheDir / kZigDirName;
	if ( acceptZig( cachedZigDir / kZigExeName ) ) {
		return true;
	}

	/* 4. Zig on PATH */
	if ( auto onPath = FindOnPath( kZigExeName ) ) {
		if ( acceptZig( *onPath ) ) {
			return true;
		}
	}

#ifndef _WIN32
	/* 5. On Linux, accept system clang++ on PATH before downloading Zig. */
	if ( auto clang = FindOnPath( "clang++" ) ) {
		std::string ver;
		if ( CheckClangWorks( *clang, ver ) ) {
			out.kind = CompilerKind::Clang;
			out.path = *clang;
			out.supportsEmbed = ProbeCompilerEmbed( out );
			out.description = ver + " (" + out.path.u8string() + ")";
			return true;
		}
	}
#endif

	/* 6. Auto-download pinned Zig 0.17.1 */
	if ( !allowDownload ) {
		error = "no compiler found and --no-download was specified (pass --compiler <path-to-zig>)";
		return false;
	}

	std::filesystem::create_directories( cacheDir, ec );
	std::filesystem::path archivePart = cacheDir / ( std::string( kZigArchiveName ) + ".part" );
	std::filesystem::path extractTmp = cacheDir / "zig-extract.tmp";
	std::filesystem::remove( archivePart, ec );
	std::filesystem::remove_all( extractTmp, ec );

	std::string actualSha;
	if ( !DownloadFileHttps( kZigUrl, archivePart, actualSha, error ) ) {
		return false;
	}
	if ( actualSha != kZigSha256 ) {
		std::filesystem::remove( archivePart, ec );
		error = std::string( "SHA-256 mismatch for " ) + kZigArchiveName +
			"\n  expected: " + kZigSha256 + "\n  got:      " + actualSha;
		return false;
	}

	std::printf( "[setup] extracting portable compiler (Zig %s)...\n", kZigVersion );
	std::fflush( stdout );

#ifdef _WIN32
	ZipArchive zip;
	if ( !zip.Open( archivePart, error ) || !zip.ExtractAll( extractTmp, error ) ) {
		std::filesystem::remove( archivePart, ec );
		std::filesystem::remove_all( extractTmp, ec );
		return false;
	}
#else
	std::filesystem::create_directories( extractTmp, ec );
	auto tar = FindOnPath( "tar" );
	if ( !tar ) {
		std::filesystem::remove( archivePart, ec );
		std::filesystem::remove_all( extractTmp, ec );
		error = "tar not found to extract Zig archive";
		return false;
	}
	ProcessResult tr = RunProcess( *tar, { "-xJf", archivePart.u8string(), "-C", extractTmp.u8string() } );
	if ( tr.launchFailed || tr.exitCode != 0 ) {
		std::filesystem::remove( archivePart, ec );
		std::filesystem::remove_all( extractTmp, ec );
		error = "failed extracting Zig archive: " + Trim( tr.output );
		return false;
	}
#endif

	std::filesystem::remove( archivePart, ec );
	std::filesystem::path extractedSub = extractTmp / kZigDirName;
	if ( !std::filesystem::is_regular_file( extractedSub / kZigExeName, ec ) ) {
		std::filesystem::remove_all( extractTmp, ec );
		error = "extracted Zig archive is missing " + std::string( kZigDirName ) + "/" + kZigExeName;
		return false;
	}
	std::filesystem::remove_all( cachedZigDir, ec );
	std::filesystem::rename( extractedSub, cachedZigDir, ec );
	std::filesystem::remove_all( extractTmp, ec );
	if ( ec ) {
		error = "failed moving extracted Zig into cache: " + cachedZigDir.u8string();
		return false;
	}

	if ( !acceptZig( cachedZigDir / kZigExeName ) ) {
		error = "downloaded Zig executable failed self-check: " + ( cachedZigDir / kZigExeName ).u8string();
		return false;
	}
	return true;
}

bool CompileAndLinkModules( const CompilerInfo &compiler,
	const std::filesystem::path &includeRoot,
	const std::filesystem::path &workDir,
	const std::vector<ModuleBuildSpec> &modules,
	int jobs,
	std::string &error ) {
	if ( jobs < 1 ) {
		jobs = 1;
	}
	std::error_code ec;
	std::vector<std::pair<std::string, std::string>> env;
	if ( compiler.kind == CompilerKind::Zig && !compiler.zigCacheDir.empty() ) {
		std::filesystem::create_directories( compiler.zigCacheDir, ec );
		std::string cacheStr = compiler.zigCacheDir.u8string();
		env.emplace_back( "ZIG_LOCAL_CACHE_DIR", cacheStr );
		env.emplace_back( "ZIG_GLOBAL_CACHE_DIR", cacheStr );
	}

	std::filesystem::path stubC = workDir / "qaa_module_stub.c";
	std::filesystem::path stubObj = workDir / "qaa_module_stub.o";
	if ( !WriteModuleStubC( stubC, error ) ) {
		return false;
	}

	/* Build compilation job list: stub.c first, then every module's .cpp files. */
	struct CompileJob {
		std::string label;
		std::vector<std::string> args;
	};
	std::vector<CompileJob> compileJobs;
	std::vector<std::vector<std::filesystem::path>> moduleObjects( modules.size() );

	{
		CompileJob j;
		j.label = "qaa_module_stub.c";
		if ( compiler.kind == CompilerKind::Zig ) {
			j.args.push_back( "cc" );
#ifdef _WIN32
			j.args.push_back( "-target" );
			j.args.push_back( "x86_64-windows-gnu" );
#else
			j.args.push_back( "-target" );
			j.args.push_back( "x86_64-linux-gnu" );
			j.args.push_back( "-fPIC" );
#endif
			j.args.push_back( "-mcpu=x86_64_v2" );
		} else {
			j.args.push_back( "-x" );
			j.args.push_back( "c" );
			j.args.push_back( "-march=x86-64-v2" );
			j.args.push_back( "-fPIC" );
		}
		j.args.push_back( "-O2" );
		j.args.push_back( "-fno-builtin" );
		j.args.push_back( "-ffreestanding" );
		j.args.push_back( "-fno-stack-protector" );
		j.args.push_back( "-c" );
		j.args.push_back( stubC.u8string() );
		j.args.push_back( "-o" );
		j.args.push_back( stubObj.u8string() );
		compileJobs.push_back( std::move( j ) );
	}

	std::filesystem::path simdeDir = includeRoot / "simde";
	for ( size_t mi = 0; mi < modules.size(); mi++ ) {
		const ModuleBuildSpec &m = modules[mi];
		std::filesystem::create_directories( m.objDir, ec );

		std::vector<std::filesystem::path> sources;
		for ( const auto &ent : std::filesystem::directory_iterator( m.ppcDir, ec ) ) {
			std::string fn = ent.path().filename().u8string();
			if ( fn.compare( 0, 11, "ppc_recomp." ) == 0 && fn.size() > 15 &&
				fn.compare( fn.size() - 4, 4, ".cpp" ) == 0 ) {
				sources.push_back( ent.path() );
			}
		}
		std::sort( sources.begin(), sources.end() );
		sources.push_back( m.ppcDir / "ppc_func_mapping.cpp" );
		sources.push_back( m.glueDir / "qaa_module_glue.cpp" );

		for ( const auto &src : sources ) {
			std::filesystem::path obj = m.objDir / ( src.stem().u8string() + ".o" );
			moduleObjects[mi].push_back( obj );

			CompileJob j;
			j.label = m.name + "/" + src.filename().u8string();
			if ( compiler.kind == CompilerKind::Zig ) {
				j.args.push_back( "c++" );
#ifdef _WIN32
				j.args.push_back( "-target" );
				j.args.push_back( "x86_64-windows-gnu" );
#else
				j.args.push_back( "-target" );
				j.args.push_back( "x86_64-linux-gnu" );
				j.args.push_back( "-fPIC" );
				j.args.push_back( "-fvisibility=hidden" );
#endif
				j.args.push_back( "-mcpu=x86_64_v2" );
			} else {
				j.args.push_back( "-march=x86-64-v2" );
				j.args.push_back( "-fPIC" );
				j.args.push_back( "-fvisibility=hidden" );
			}
			j.args.push_back( "-std=c++20" );
			j.args.push_back( "-O2" );
			j.args.push_back( "-fno-strict-aliasing" );
			j.args.push_back( "-fno-exceptions" );
			j.args.push_back( "-fno-rtti" );
			j.args.push_back( "-fno-threadsafe-statics" );
			j.args.push_back( "-fno-math-errno" );
			j.args.push_back( "-fno-stack-protector" );
			j.args.push_back( "-Wno-unused-label" );
			j.args.push_back( "-Wno-unused-variable" );
			j.args.push_back( "-Wno-unused-but-set-variable" );
			j.args.push_back( "-Wno-null-arithmetic" );
			j.args.push_back( "-Wno-c23-extensions" );
			j.args.push_back( "-Wno-unused-function" );
			j.args.push_back( "-DPPC_INCLUDE_DETAIL" );
			j.args.push_back( "-I" + m.ppcDir.u8string() );
			j.args.push_back( "-I" + m.glueDir.u8string() );
			j.args.push_back( "-I" + includeRoot.u8string() );
			j.args.push_back( "-I" + simdeDir.u8string() );
			j.args.push_back( "-c" );
			j.args.push_back( src.u8string() );
			j.args.push_back( "-o" );
			j.args.push_back( obj.u8string() );
			compileJobs.push_back( std::move( j ) );
		}
	}

	const size_t totalJobs = compileJobs.size();
	std::printf( "[setup] compiling %zu translation units across %d threads...\n", totalJobs, jobs );
	std::fflush( stdout );

	std::atomic<size_t> nextIdx { 0 };
	std::atomic<size_t> completed { 0 };
	std::atomic<bool> failed { false };
	std::mutex errLock;
	std::string firstError;

	int nWorkers = std::min<int>( jobs, static_cast<int>( totalJobs ) );
	std::vector<std::thread> workers;
	workers.reserve( static_cast<size_t>( nWorkers ) );
	for ( int w = 0; w < nWorkers; w++ ) {
		workers.emplace_back( [&]() {
			while ( !failed.load( std::memory_order_relaxed ) ) {
				size_t idx = nextIdx.fetch_add( 1, std::memory_order_relaxed );
				if ( idx >= totalJobs ) {
					break;
				}
				const CompileJob &job = compileJobs[idx];
				ProcessResult r = RunProcess( compiler.path, job.args, {}, env );
				if ( r.launchFailed || r.exitCode != 0 ) {
					if ( !failed.exchange( true ) ) {
						std::lock_guard<std::mutex> g( errLock );
						firstError = "compilation failed for " + job.label + ":\n" + r.output;
					}
					break;
				}
				size_t done = completed.fetch_add( 1, std::memory_order_relaxed ) + 1;
				std::lock_guard<std::mutex> g( errLock );
				std::printf( "\r[setup] compiling... %zu / %zu (%s)          ", done, totalJobs, job.label.c_str() );
				std::fflush( stdout );
			}
		} );
	}
	for ( auto &t : workers ) {
		t.join();
	}
	std::printf( "\n" );
	std::fflush( stdout );
	if ( failed.load() ) {
		error = firstError;
		return false;
	}

	/* Link each module as a freestanding shared library with zero CRT/DLL deps. */
	for ( size_t mi = 0; mi < modules.size(); mi++ ) {
		const ModuleBuildSpec &m = modules[mi];
		if ( m.outLibPath.has_parent_path() ) {
			std::filesystem::create_directories( m.outLibPath.parent_path(), ec );
		}
		std::vector<std::string> linkArgs;
		if ( compiler.kind == CompilerKind::Zig ) {
			linkArgs.push_back( "cc" );
#ifdef _WIN32
			linkArgs.push_back( "-target" );
			linkArgs.push_back( "x86_64-windows-gnu" );
#else
			linkArgs.push_back( "-target" );
			linkArgs.push_back( "x86_64-linux-gnu" );
#endif
		}
		linkArgs.push_back( "-shared" );
		linkArgs.push_back( "-nostdlib" );
		linkArgs.push_back( "-s" );
#ifdef _WIN32
		linkArgs.push_back( "-Wl,-e,_DllMainCRTStartup" );
#else
		linkArgs.push_back( "-Wl,-Bsymbolic" );
#endif
		linkArgs.push_back( "-o" );
		linkArgs.push_back( m.outLibPath.u8string() );
		for ( const auto &obj : moduleObjects[mi] ) {
			linkArgs.push_back( obj.u8string() );
		}
		linkArgs.push_back( stubObj.u8string() );

		ProcessResult r = RunProcess( compiler.path, linkArgs, {}, env );
		if ( r.launchFailed || r.exitCode != 0 ) {
			error = "linking failed for qaa_" + m.name + ":\n" + r.output;
			return false;
		}
		std::printf( "[setup] linked %s\n", m.outLibPath.filename().u8string().c_str() );
		std::fflush( stdout );
	}
	return true;
}

} // namespace qaa_setup
