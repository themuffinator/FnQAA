/*
===========================================================================
FnQAA: PowerPC static analysis, subset selection, source subsetting and
module glue generation for fnqaa-setup.

Ports tools/recomp/{ppc.py,analyse.py,select_funcs.py,subset.py,glue.py}
to standalone C++.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_PPC_ANALYSE_H
#define QAA_PPC_ANALYSE_H

#include "qaa_xex.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace qaa_setup {

/* ---- Minimal 32-bit PowerPC decoder (tools/recomp/ppc.py) ------------- */

namespace ppc {

constexpr uint32_t kNop = 0x60000000u;
constexpr uint32_t kBlr = 0x4E800020u;
constexpr uint32_t kBctr = 0x4E800420u;
constexpr uint32_t kBctrl = 0x4E800421u;

inline uint32_t Opcd( uint32_t w ) { return w >> 26; }
inline uint32_t Rt( uint32_t w ) { return ( w >> 21 ) & 31u; }
inline uint32_t Ra( uint32_t w ) { return ( w >> 16 ) & 31u; }
inline uint32_t Rb( uint32_t w ) { return ( w >> 11 ) & 31u; }
inline uint32_t Xo10( uint32_t w ) { return ( w >> 1 ) & 0x3FFu; }
inline uint32_t Uimm( uint32_t w ) { return w & 0xFFFFu; }

inline int32_t Sext( uint32_t v, unsigned bits ) {
	uint32_t mask = ( bits == 32 ) ? 0xFFFFFFFFu : ( ( 1u << bits ) - 1u );
	uint32_t sign = 1u << ( bits - 1 );
	v &= mask;
	return static_cast<int32_t>( ( v ^ sign ) - sign );
}

inline int32_t Simm( uint32_t w ) { return Sext( w & 0xFFFFu, 16 ); }

inline bool IsB( uint32_t w ) { return Opcd( w ) == 18u; }
inline bool IsBc( uint32_t w ) { return Opcd( w ) == 16u; }
inline bool Lk( uint32_t w ) { return ( w & 1u ) != 0; }
inline bool Aa( uint32_t w ) { return ( ( w >> 1 ) & 1u ) != 0; }

inline uint32_t BTarget( uint32_t w, uint32_t addr ) {
	int32_t off = Sext( w & 0x03FFFFFCu, 26 );
	return Aa( w ) ? static_cast<uint32_t>( off ) : static_cast<uint32_t>( addr + static_cast<uint32_t>( off ) );
}

inline uint32_t BcTarget( uint32_t w, uint32_t addr ) {
	int32_t off = Sext( w & 0xFFFCu, 16 );
	return Aa( w ) ? static_cast<uint32_t>( off ) : static_cast<uint32_t>( addr + static_cast<uint32_t>( off ) );
}

inline uint32_t BcBo( uint32_t w ) { return ( w >> 21 ) & 31u; }
inline uint32_t BcBi( uint32_t w ) { return ( w >> 16 ) & 31u; }
inline bool IsBclr( uint32_t w ) { return Opcd( w ) == 19u && Xo10( w ) == 16u; }
inline bool IsBcctr( uint32_t w ) { return Opcd( w ) == 19u && Xo10( w ) == 528u; }
inline bool BoAlways( uint32_t bo ) { return ( bo & 0x14u ) == 0x14u; }

inline bool IsTerminator( uint32_t w ) {
	if ( IsB( w ) && !Lk( w ) ) {
		return true;
	}
	if ( ( IsBclr( w ) || IsBcctr( w ) ) && !Lk( w ) && BoAlways( BcBo( w ) ) ) {
		return true;
	}
	return false;
}

inline bool IsMtctr( uint32_t w ) {
	return Opcd( w ) == 31u && Xo10( w ) == 467u && ( ( w >> 11 ) & 0x3FFu ) == ( 9u << 5 );
}

inline bool IsCmplwi( uint32_t w ) { return Opcd( w ) == 10u && ( ( w >> 21 ) & 1u ) == 0; }
inline uint32_t CmpCrf( uint32_t w ) { return ( w >> 23 ) & 7u; }

inline uint32_t Rotl32( uint32_t v, unsigned n ) {
	return n ? ( ( v << n ) | ( v >> ( 32 - n ) ) ) : v;
}

inline uint32_t Mask32( unsigned mb, unsigned me ) {
	uint32_t m = 0;
	if ( mb <= me ) {
		for ( unsigned i = mb; i <= me; i++ ) {
			m |= 1u << ( 31 - i );
		}
	} else {
		for ( unsigned i = 0; i <= me; i++ ) {
			m |= 1u << ( 31 - i );
		}
		for ( unsigned i = mb; i < 32; i++ ) {
			m |= 1u << ( 31 - i );
		}
	}
	return m;
}

} // namespace ppc

/* ---- Analysis structures (tools/recomp/analyse.py) -------------------- */

struct SwitchOverride {
	uint32_t indexReg = 0;
	uint32_t count = 0;
	uint32_t start = 0;
};

struct SwitchTable {
	uint32_t base = 0;
	uint32_t cmp = 0;
	uint32_t reg = 0;
	uint32_t defaultTarget = 0;
	std::vector<uint32_t> labels;
};

struct SehScopeRecord {
	uint32_t begin = 0;
	uint32_t end = 0;
	uint32_t handler = 0;
	uint32_t target = 0;
};

struct SehFunctionRecord {
	uint32_t function = 0;
	uint32_t scopeTable = 0;
	std::vector<SehScopeRecord> scopes;
};

struct UnwindSaveRecord {
	bool isFpr = false;
	uint32_t reg = 0;
	int32_t offset = 0;
};

struct UnwindFunctionRecord {
	uint32_t function = 0;
	uint32_t end = 0;
	std::vector<UnwindSaveRecord> saves;
};

struct FixedRegion {
	uint32_t start = 0;
	uint32_t size = 0;
	std::string kind;
};

struct FuncRecord {
	uint32_t begin = 0;
	uint32_t size = 0;
	std::string kind;	/* "pdata", "gap", "chunk" */
};

class ModuleAnalysis {
public:
	explicit ModuleAnalysis( const ModuleImage &img,
		std::unordered_map<uint32_t, SwitchOverride> switchOverrides = {},
		std::vector<uint32_t> extraFunctions = {} );

	void Run();
	void RunSehDispatch();

	std::vector<FuncRecord> AllFunctions() const;
	std::string ConfigToml( const std::string &xexRel, const std::string &outRel,
		const std::string &switchRel ) const;
	std::string SwitchToml() const;

	std::map<std::string, std::pair<uint32_t, uint32_t>> helpers;
	std::unordered_map<uint32_t, const ModuleImport *> thunks;
	uint32_t sehHandler = 0;
	std::optional<uint32_t> exportWord;
	std::vector<FixedRegion> fixed;
	std::vector<SehFunctionRecord> seh;
	std::map<uint32_t, SwitchTable> switches;
	std::vector<uint32_t> indirectJumps;
	std::unordered_set<uint32_t> dispatch;
	std::unordered_set<uint32_t> refs;
	std::unordered_set<uint32_t> forced;
	std::vector<std::pair<uint32_t, uint32_t>> gapFunctions;
	std::vector<std::pair<uint32_t, uint32_t>> chunks;
	std::map<uint32_t, uint32_t> sehSites;
	std::map<uint32_t, UnwindFunctionRecord> unwind;
	std::vector<std::string> notes;
	std::vector<std::string> problems;

private:
	void FindHelpers();
	void FindFixedRegions();
	void FindSwitches();
	void FindReferences();
	void Partition( const std::unordered_set<uint32_t> &extraForced );
	void FixBranches();
	void Check();

	bool LooksLikeTableJump( uint32_t a ) const;
	bool DecodeSwitch( uint32_t bctr, SwitchTable &out, std::string &err ) const;
	bool DecodeSwitchOverride( uint32_t bctr, const SwitchOverride &ov, SwitchTable &out, std::string &err ) const;
	std::optional<uint32_t> Emulate( uint32_t start, uint32_t end,
		std::optional<uint32_t> regs[32], std::optional<uint32_t> skip = std::nullopt ) const;
	std::optional<uint32_t> Load( uint32_t op, uint32_t ea ) const;
	std::vector<std::pair<uint32_t, uint32_t>> GapSegments() const;
	std::vector<std::pair<uint32_t, uint32_t>> SplitSegment( uint32_t a, uint32_t e,
		const std::unordered_set<uint32_t> &starts ) const;
	std::unordered_set<uint32_t> SymbolStarts() const;
	bool DecodePrologue( uint32_t f, std::vector<UnwindSaveRecord> &saves ) const;

	const ModuleImage &img_;
	std::unordered_map<uint32_t, SwitchOverride> switchOverrides_;
	std::vector<uint32_t> extraFunctions_;
};

/* ---- Subset config & selection (tools/recomp/select_funcs.py) --------- */

struct SubsetConfig {
	std::vector<std::pair<uint32_t, uint32_t>> roots;
	std::vector<std::pair<uint32_t, uint32_t>> libraries;
	std::vector<std::pair<uint32_t, uint32_t>> rootTables;
	std::unordered_set<uint32_t> recompile;
	std::unordered_set<uint32_t> hooks;
	std::unordered_map<uint32_t, SwitchOverride> switches;
};

bool LoadSubsetConfig( const std::filesystem::path &jsonPath, SubsetConfig &out, std::string &error );

struct SelectionResult {
	std::unordered_set<uint32_t> include;
	std::unordered_set<uint32_t> hooks;
	std::vector<std::pair<uint32_t, uint32_t>> sortedFuncs;

	std::optional<uint32_t> Owner( uint32_t va ) const;
	uint64_t IncludeBytes() const;
};

SelectionResult SelectSubsetFunctions( const ModuleImage &img,
	const std::vector<FuncRecord> &allFunctions, const SubsetConfig &cfg );

/* ---- Source subsetting (tools/recomp/subset.py) ----------------------- */

struct SubsetOutput {
	std::unordered_set<uint32_t> kept;
	std::vector<uint32_t> calledHooks;	/* sorted */
	std::vector<std::string> errors;
};

bool SubsetGeneratedSources( const std::filesystem::path &srcDir, const std::filesystem::path &outDir,
	const std::unordered_set<uint32_t> &keep, SubsetOutput &out, std::string &error,
	size_t chunkBytes = 2u << 20 );

/* ---- Module glue generation (tools/recomp/glue.py) -------------------- */

bool WriteModuleGlue( const std::filesystem::path &outDir, const std::string &modName,
	const ModuleImage &img, const ModuleAnalysis &analysis, const std::string &recompilerId,
	const std::vector<uint32_t> &hooks, bool runEntry, bool writeIncFiles,
	std::filesystem::path &outGlueCpp, std::string &error );

} // namespace qaa_setup

#endif
