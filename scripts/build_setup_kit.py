#!/usr/bin/env python3
"""Build the clean-room prebuilt setup kit shipped in FnQAA releases.

Produces only clean-room binaries and headers — zero retail data or code
derived from a retail package (AGENTS.md):

  <out>/
    qaa_guest_runtime.dll (or libqaa_guest_runtime.so)
    setup/
      XenonRecomp.exe (or XenonRecomp)
      recompiler.id
      ui.json
      LICENSE.XenonRecomp
      include/
        ppc_context.h
        xboxkrnl_table.inc
        xam_table.inc
        qaa_module_abi.h
        ppc_detail.h
        simde/          (COPYING, root *.h, and x86/**/*.h)

Usage:
    python scripts/build_setup_kit.py --out build/setup-kit [--work build/setup-kit-work] [--jobs N]
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
import build as recomp_build  # noqa: E402

WINDOWS = os.name == "nt"


def log(msg: str) -> None:
    print("[setup-kit] " + msg, flush=True)


def find_win_llvm_tool(name: str) -> str:
    hit = shutil.which(name)
    if hit:
        return hit
    candidates: list[Path] = [Path(r"C:\Program Files\LLVM\bin") / name]
    vc_tools = os.environ.get("VCToolsInstallDir")
    if vc_tools:
        candidates.append(Path(vc_tools).resolve().parents[2] / "Llvm" / "x64" / "bin" / name)
    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / (
        "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    if vswhere.is_file():
        r = subprocess.run(
            [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
            capture_output=True, text=True, check=False,
        )
        inst = r.stdout.strip()
        if inst:
            candidates.append(Path(inst) / "VC" / "Tools" / "Llvm" / "x64" / "bin" / name)
    for c in candidates:
        if c.is_file():
            return str(c)
    raise SystemExit(f"{name} not found (install LLVM or Visual Studio Clang tools)")


def cmake_compilers() -> list[str]:
    if WINDOWS:
        clang_cl = find_win_llvm_tool("clang-cl.exe").replace("\\", "/")
        lld_link = find_win_llvm_tool("lld-link.exe").replace("\\", "/")
        return [
            f"-DCMAKE_C_COMPILER={clang_cl}",
            f"-DCMAKE_CXX_COMPILER={clang_cl}",
            f"-DCMAKE_LINKER={lld_link}",
        ]
    clang = shutil.which("clang")
    clangxx = shutil.which("clang++")
    if not clang or not clangxx:
        raise SystemExit("clang and clang++ are required to build XenonRecomp and qaa_guest_runtime")
    return [f"-DCMAKE_C_COMPILER={clang}", f"-DCMAKE_CXX_COMPILER={clangxx}"]


def cmake_configure(src: Path, bld: Path, extra: list[str]) -> None:
    cache = bld / "CMakeCache.txt"
    if cache.is_file():
        recomp_build.run(["cmake", "-S", str(src), "-B", str(bld)] + extra)
        return
    recomp_build.run(
        ["cmake", "-S", str(src), "-B", str(bld), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]
        + cmake_compilers()
        + extra
    )


def prepare_xenonrecomp_source(work: Path, xenonrecomp_arg: str | None) -> Path:
    stamp_id = recomp_build.recompiler_id()
    xr = work / "xenonrecomp"
    src = xr / "src"
    stamp = xr / "src.stamp"
    if stamp.is_file() and stamp.read_text(encoding="utf-8") == stamp_id:
        return src

    # Reuse an already-exported & patched tree in build/recomp/xenonrecomp if stamped identically.
    existing = ROOT / "build" / "recomp" / "xenonrecomp"
    if (existing / "src.stamp").is_file() and (existing / "src.stamp").read_text(encoding="utf-8") == stamp_id:
        log(f"copying stamped XenonRecomp source from {existing / 'src'}")
        if src.is_dir():
            shutil.rmtree(src)
        shutil.copytree(existing / "src", src)
        stamp.write_text(stamp_id, encoding="utf-8")
        return src

    repo = recomp_build.locate_xenonrecomp(xenonrecomp_arg)
    if repo is None:
        repo_path = xr / "upstream"
        if not repo_path.is_dir():
            log(f"cloning {recomp_build.PIN['url']}")
            recomp_build.run(["git", "clone", "--recurse-submodules", recomp_build.PIN["url"], str(repo_path)])
        recomp_build.run(["git", "-C", str(repo_path), "checkout", "--recurse-submodules", recomp_build.PIN["commit"]])
        repo = str(repo_path)

    log(f"exporting XenonRecomp {recomp_build.PIN['commit'][:7]} from {repo}")
    have = recomp_build.run(
        ["git", "-C", repo, "cat-file", "-t", recomp_build.PIN["commit"]],
        capture=True, check=False,
    )
    if have.returncode != 0 or have.stdout.strip() != "commit":
        raise SystemExit(f"{repo} does not have the pinned commit {recomp_build.PIN['commit']}")
    if src.is_dir():
        shutil.rmtree(src)
    src.mkdir(parents=True, exist_ok=True)
    recomp_build.export_tree(repo, recomp_build.PIN["commit"], str(src))
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(src.resolve().parent))
    for p in recomp_build.patch_files():
        log(f"applying {os.path.basename(p)}")
        recomp_build.run(
            ["git", "-c", "core.filemode=false", "apply", "--ignore-whitespace", "--whitespace=nowarn", "-v", p],
            cwd=str(src), env=env,
        )
    for rel in ("XenonRecomp/recompiler.cpp", "XenonUtils/xex.cpp"):
        if "FnQAA" not in (src / rel).read_text(encoding="utf-8", errors="replace"):
            raise SystemExit(f"patches did not apply to {rel}")
    stamp.write_text(stamp_id, encoding="utf-8")
    return src


def copy_simde_x86(simde_src: Path, simde_dst: Path) -> int:
    if simde_dst.exists():
        shutil.rmtree(simde_dst)
    simde_dst.mkdir(parents=True, exist_ok=True)
    count = 0
    for item in sorted(simde_src.iterdir()):
        if item.is_file() and (item.suffix == ".h" or item.name == "COPYING"):
            shutil.copy2(item, simde_dst / item.name)
            count += 1
    x86_src = simde_src / "x86"
    if not x86_src.is_dir():
        raise SystemExit(f"SIMDe x86 headers missing in {simde_src}")
    for p in sorted(x86_src.rglob("*.h")):
        rel = p.relative_to(simde_src)
        dst = simde_dst / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(p, dst)
        count += 1
    return count


def strip_if_linux(path: Path, shared: bool = False) -> None:
    if WINDOWS:
        return
    strip = shutil.which("strip")
    if not strip:
        return
    args = [strip, "--strip-unneeded", str(path)] if shared else [strip, str(path)]
    subprocess.run(args, check=True)


def build_kit(out: Path, work: Path, xenonrecomp_arg: str | None, jobs: int, skip_tests: bool) -> None:
    out = out.resolve()
    work = work.resolve()
    work.mkdir(parents=True, exist_ok=True)

    xr_src = prepare_xenonrecomp_source(work, xenonrecomp_arg)
    xr_bld = work / "xenonrecomp" / "build"
    log("building XenonRecomp")
    cmake_configure(xr_src, xr_bld, [])
    recomp_build.run(["cmake", "--build", str(xr_bld), "--target", "XenonRecomp", "--parallel", str(jobs)])

    exe = ".exe" if WINDOWS else ""
    lib_prefix = "" if WINDOWS else "lib"
    lib_ext = ".dll" if WINDOWS else ".so"
    recomp_exe = xr_bld / "XenonRecomp" / ("XenonRecomp" + exe)
    if not recomp_exe.is_file():
        raise SystemExit(f"XenonRecomp binary missing after build: {recomp_exe}")

    guest_bld = work / "guest"
    log("building qaa_guest_runtime and synthetic guest tests")
    cmake_configure(
        ROOT / "tools" / "recomp",
        guest_bld,
        [
            "-DQAA_XENONRECOMP_SRC=" + str(xr_src).replace("\\", "/"),
            "-DQAA_GEN_DIR=" + str(work).replace("\\", "/"),
            "-DQAA_MODULES=",
        ],
    )
    recomp_build.run(
        [
            "cmake", "--build", str(guest_bld),
            "--target", "qaa_guest_runtime", "qaa_synthetic_module", "qaa_guest_tests",
            "--parallel", str(jobs),
        ]
    )

    bin_dir = guest_bld / "bin"
    runtime_lib = bin_dir / f"{lib_prefix}qaa_guest_runtime{lib_ext}"
    synth_lib = bin_dir / f"{lib_prefix}qaa_synthetic_module{lib_ext}"
    tests_exe = bin_dir / ("qaa_guest_tests" + exe)
    if not runtime_lib.is_file():
        raise SystemExit(f"qaa_guest_runtime missing after build: {runtime_lib}")

    if not skip_tests:
        log("running qaa_guest_tests on synthetic module")
        recomp_build.run([str(tests_exe), str(synth_lib)])

    # Stage clean output tree.
    if out.exists():
        shutil.rmtree(out)
    setup_dir = out / "setup"
    inc_dir = setup_dir / "include"
    inc_dir.mkdir(parents=True, exist_ok=True)

    staged_runtime = out / runtime_lib.name
    shutil.copy2(runtime_lib, staged_runtime)
    strip_if_linux(staged_runtime, shared=True)

    staged_recomp = setup_dir / recomp_exe.name
    shutil.copy2(recomp_exe, staged_recomp)
    strip_if_linux(staged_recomp, shared=False)

    (setup_dir / "recompiler.id").write_text(recomp_build.recompiler_id() + "\n", encoding="utf-8", newline="\n")
    shutil.copy2(ROOT / "data" / "recomp" / "ui.json", setup_dir / "ui.json")

    xr_license = xr_src / "LICENSE.md"
    if not xr_license.is_file():
        xr_license = xr_src / "LICENSE"
    if xr_license.is_file():
        shutil.copy2(xr_license, setup_dir / "LICENSE.XenonRecomp")

    shutil.copy2(xr_src / "XenonUtils" / "ppc_context.h", inc_dir / "ppc_context.h")
    shutil.copy2(xr_src / "XenonUtils" / "xbox" / "xboxkrnl_table.inc", inc_dir / "xboxkrnl_table.inc")
    shutil.copy2(xr_src / "XenonUtils" / "xbox" / "xam_table.inc", inc_dir / "xam_table.inc")
    shutil.copy2(ROOT / "code" / "guest" / "include" / "qaa_module_abi.h", inc_dir / "qaa_module_abi.h")
    shutil.copy2(ROOT / "code" / "guest" / "module" / "ppc_detail.h", inc_dir / "ppc_detail.h")

    simde_count = copy_simde_x86(xr_src / "thirdparty" / "simde", inc_dir / "simde")
    log(
        f"staged {staged_runtime.name} ({staged_runtime.stat().st_size} B), "
        f"{staged_recomp.name} ({staged_recomp.stat().st_size} B), and {simde_count} SIMDe headers into {out}"
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, required=True, help="output directory for staged setup kit")
    ap.add_argument("--work", type=Path, default=ROOT / "build" / "setup-kit-work", help="CMake/export work dir")
    ap.add_argument("--xenonrecomp", help="local XenonRecomp git checkout (optional)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--skip-tests", action="store_true", help="skip running qaa_guest_tests")
    args = ap.parse_args(argv)
    build_kit(args.out, args.work, args.xenonrecomp, args.jobs, args.skip_tests)
    return 0


if __name__ == "__main__":
    sys.exit(main())
