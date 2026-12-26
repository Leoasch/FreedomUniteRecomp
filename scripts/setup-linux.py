#!/usr/bin/env python3
"""The recompiled code (work/gen, work/gen_ovl) made on Linux, for the Android build.

    python3 scripts/setup-linux.py --iso GAME.iso --eboot ULES01213_EBOOT.BIN

What scripts/setup.ps1 does on Windows, up to the generated C: applies the psprecomp
patches the submodule does not have, builds the recompiler, takes the overlays out of
DATA.BIN, recompiles them and the EBOOT. It builds no PC game. --eboot is the decrypted
one; FUComplete is --region FUC with the .iso as both. Needs git, cmake, gcc, 7z.

Everything lands in work/, which is gitignored and must never be committed or shared.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SIZES = {1910384: "EU", 1910672: "US", 1890112: "JP"}
GAME_ID = {"EU": "ULES01213", "US": "ULUS10391", "JP": "ULJM05500", "FUC": "ULJM05500_FUC"}
SUB = {"EU": "", "US": "us", "JP": "jp", "FUC": "fuc"}
UPSTREAM = "a10edc9"                 # the commit patches 0001 on are written against (setup.ps1)


def step(msg):
    print(f"\n=== {msg} ===", flush=True)


def run(*cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], **kw)
    if r.returncode:
        sys.exit(f"failed ({r.returncode}): {' '.join(str(c) for c in cmd)}")
    return r


def fresh(d):
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)


def patch_psprecomp():
    ps = REPO / "psprecomp"
    if not (ps / "CMakeLists.txt").exists():
        sys.exit("psprecomp is empty. Run: git submodule update --init psprecomp")
    patches = sorted((REPO / "patches/psprecomp").glob("*.patch"))
    head = run("git", "-C", ps, "rev-parse", "HEAD", capture_output=True, text=True).stdout.strip()
    if head.startswith(UPSTREAM):
        run("git", "-C", ps, "checkout", "--", ".")
    else:
        patches = [p for p in patches if int(p.name[:4]) >= 50]
    for p in patches:
        there = subprocess.run(["git", "-C", ps, "apply", "--reverse", "--check", "--ignore-whitespace", p],
                               capture_output=True).returncode == 0
        if not there:
            run("git", "-C", ps, "apply", "--ignore-whitespace", p)
        print(f"  {p.name}{' (already applied)' if there else ''}")


def main():
    ap = argparse.ArgumentParser(description="Recompile your own copy of the game, on Linux.")
    ap.add_argument("--iso", required=True, type=Path)
    ap.add_argument("--eboot", required=True, type=Path, help="the decrypted EBOOT")
    ap.add_argument("--region", choices=list(SUB), help="by default told from the EBOOT's size")
    a = ap.parse_args()
    for f in (a.iso, a.eboot):
        if not f.is_file():
            sys.exit(f"no such file: {f}")
    for t in ("git", "cmake", "gcc", "7z"):
        if not shutil.which(t):
            sys.exit(f"{t} is not installed (see the packages in android/README.md)")
    iso, eboot = a.iso.resolve(), a.eboot.resolve()
    region = a.region or SIZES.get(eboot.stat().st_size)
    if not region:
        sys.exit(f"{eboot} ({eboot.stat().st_size} bytes) is not the decrypted Europe, USA or Japan EBOOT")
    code_region = "JP" if region == "FUC" else region       # FUComplete is the JP game's code
    sub = SUB[region]
    work, seeds = REPO / "work" / sub, REPO / "seeds" / sub
    gen, ovl_gen, ovl_src = work / "gen", work / "gen_ovl", work / "overlays"
    work.mkdir(parents=True, exist_ok=True)
    (work / "region.txt").write_text(region + "\n")
    py = sys.executable

    step("psprecomp's patches")
    patch_psprecomp()

    step(f"Building the recompiler ({region})")
    tools = REPO / "build" / "linux-tools"
    run("cmake", "-S", REPO / "psprecomp", "-B", tools, "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_FLAGS=-w",
        stdout=subprocess.DEVNULL)
    run("cmake", "--build", tools, "--target", "allegrexrecomp", "-j", os.cpu_count() or 2, stdout=subprocess.DEVNULL)
    tool, ovl_tool = tools / "tools/allegrexrecomp/allegrexrecomp", tools / "mhfu_ovl"
    run("gcc", "-O2", "-std=gnu11", "-o", ovl_tool, REPO / "tools/mhfu_ovl.c")

    if region == "FUC":
        prepared = work / "fuc_prepared_EBOOT.BIN"
        patch = REPO / "seeds/fuc/codepatch.txt"
        run(py, REPO / "tools/fuc_prepare.py", iso, prepared, *([patch] if patch.exists() else []))
        eboot = prepared

    step("Overlays out of DATA.BIN")
    ovl_src.mkdir(exist_ok=True)
    if not list(ovl_src.glob("slot*.bin")):
        run("7z", "e", "-y", f"-o{work / 'disc'}", iso, "PSP_GAME/USRDIR/DATA.BIN", stdout=subprocess.DEVNULL)
        data = work / "disc" / "DATA.BIN"
        if not data.is_file():
            sys.exit("PSP_GAME/USRDIR/DATA.BIN is not in that .iso")
        run(py, REPO / "tools/re/databin.py", eboot, data, "overlays", ovl_src, stdout=subprocess.DEVNULL)
        data.unlink()
    print(f"  {len(list(ovl_src.glob('slot*.bin')))} overlays")

    step("Recompiling the overlays")
    fresh(ovl_gen)
    main_seeds = work / "main_seeds.txt"
    main_seeds.write_text("# EBOOT seeds (written by setup-linux.py)\n" + (seeds / "eboot.txt").read_text())
    for old in ovl_src.glob("mod_*.bin"):
        old.unlink()
    for mod in (REPO / "mods/builtin" / SUB[code_region]).glob("*.bin"):
        shutil.copyfile(mod, ovl_src / f"mod_{mod.name}")
    seen, table = set(), []
    for b in sorted(ovl_src.glob("*.bin")):
        elf = ovl_gen / (b.stem + ".elf")
        r = subprocess.run([ovl_tool, b, elf, main_seeds], capture_output=True, text=True)
        if r.returncode or not r.stdout.strip():
            print(f"  skipped {b.name} (not an overlay)")
            continue
        ovl_hash, base, name = r.stdout.strip().split(" ", 2)
        if ovl_hash in seen:
            elf.unlink()
            continue
        seen.add(ovl_hash)
        tag = "ov" + ovl_hash
        d, sd = ovl_gen / tag, seeds / f"{tag}.txt"
        d.mkdir()
        run(tool, "emit", elf, d, tag, *(["--seeds", sd] if sd.exists() else []), stdout=subprocess.DEVNULL)
        elf.unlink()
        # Several overlays share one load address: each one's symbols get its name.
        for f in d.iterdir():
            if f.is_file():
                t = f.read_bytes().decode("latin-1")
                t = re.sub(r"\bpsp_(func|at|body|import)_([0-9A-F]{8})\b", tag + r"_\1_\2", t)
                f.write_bytes(t.replace("psp_recomp_register", tag + "_register").encode("latin-1"))
        safe = re.sub(r"[^A-Za-z0-9._-]", "_", name)
        table.append(f'    {{ 0x{ovl_hash}u, 0x{base}u, "{safe}", {tag}_register }},')
    if table:
        decls = "\n".join(f"void ov{h}_register(void);" for h in sorted(seen))
        (ovl_gen / "overlays.c").write_text(
            "/* Written by scripts/setup-linux.py from work/overlays/ -- do not edit. */\n"
            '#include "overlays.h"\n\n' + decls + "\n\nconst mhfu_overlay mhfu_overlays[] = {\n" + "\n".join(table) +
            f"\n}};\nconst int mhfu_noverlays = {len(table)};\n")
    print(f"  {len(table)} recompiled")

    step("Recompiling the EBOOT")
    local = work / f"{GAME_ID[region]}_EBOOT.BIN"
    if local != eboot:
        shutil.copyfile(eboot, local)
    fresh(gen)
    run(tool, "emit", local, gen, "mhfu", "--seeds", main_seeds, stdout=subprocess.DEVNULL)
    if region != "EU":
        (gen / "mhfu_region_gen.h").write_text(
            f"/* Written by scripts/setup-linux.py: this build is the {region} one. */\n#define MHFU_REGION_{region} 1\n")
    where = ["--region", code_region] if code_region != "EU" else []
    run(py, REPO / "tools/fps60_patch.py", gen, ovl_gen, *where)
    run(py, REPO / "tools/mods_patch.py", gen, ovl_gen, *where)
    run(py, REPO / "tools/spin_patch.py", gen)

    print(f"\nDone ({region}). Now the APK:\n  cd android && bash gradlew assembleRelease"
          + (f" -Pmhfu.region={region}" if region != "EU" else ""))


if __name__ == "__main__":
    main()
