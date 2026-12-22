#!/usr/bin/env python3
"""Build the native Axelay game from YOUR OWN ROM.

    python build_from_rom.py "Axelay (USA).sfc"                 build ./build_cache/axelay.exe
    python build_from_rom.py --check "Axelay (USA).sfc"         only check the ROM

What it does
  1. checks the ROM (clean USA dump, 1 MB, CRC32 F812B533; a 512-byte copier header is removed)
  2. translate.py turns the ROM's code into C            (needs log.cdl and missed_entries.txt)
  3. compiles that C and the runtime with gcc, links against SDL2

Nothing of the game is shipped with this tool: the C code only comes from the ROM you give it, and stays on
your machine. Objects are cached, so a second run only redoes what changed.

The launcher calls this script and reads its output: lines that start with "## " are progress
("## 3/6 text"), the last line is "RESULT ok <path>" or "RESULT error <message>".
Exit codes: 0 ok, 2 bad ROM, 3 translate failed, 4 compile/link failed, 5 tools missing.
"""
import argparse, concurrent.futures, glob, hashlib, json, os, shutil, subprocess, sys, time, zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXPECT_CRC = 0xF812B533
EXPECT_SIZE = 0x100000
LAKE = "apu cart cpu dma dsp input ppu snes snes_other spc statehandler".split()
ACH_DIR = "third_party/recomp-achievements"        # Recomp Achievements (and its rcheevos / cJSON), compiled into the game
ACH_FLAGS = ["-O2", "-std=gnu99", "-DRC_DISABLE_LUA"]


def ach_sources(src):
    """The library files the game needs: (path, object name). rcheevos' rule engine, cJSON and the library itself."""
    root = Path(src) / ACH_DIR
    files = [root / "src" / "rl_achievements.c", root / "src" / "rl_ra.c", root / "third_party" / "cjson" / "cJSON.c"]
    files += sorted((root / "third_party" / "rcheevos" / "src" / "runtime").glob("*.c"))
    files += sorted((root / "third_party" / "rcheevos" / "src" / "util").glob("*.c"))
    return [(f, "ach_" + f.stem) for f in files]


def ach_includes(src):
    root = Path(src) / ACH_DIR
    return [f"-I{root / 'include'}", f"-I{root / 'third_party' / 'rcheevos' / 'include'}",
            f"-I{root / 'third_party' / 'rcheevos' / 'src'}", f"-I{root / 'third_party' / 'cjson'}"]
IS_WIN = os.name == "nt"
PREPARE = False                      # --prepare: the RecompLauncher setup step (prints "progress <0..1> <text>" lines, no window)
NO_WINDOW = 0x08000000 if os.name == "nt" else 0       # CREATE_NO_WINDOW
EXE = ".exe" if IS_WIN else ""
STEPS = 6


class Fail(Exception):
    def __init__(self, code, msg):
        super().__init__(msg)
        self.code, self.msg = code, msg


def say(msg):
    print(msg, flush=True)


def progress(frac, text):
    if PREPARE:
        say(f"progress {frac:.2f} {text}")


STEP_PROGRESS = {1: 0.02, 2: 0.05, 3: 0.08, 4: 0.15, 5: 0.93, 6: 1.0}       # compiling is most of the time, see build()


def step(n, text):
    say(f"## {n}/{STEPS} {text}")
    progress(STEP_PROGRESS.get(n, 0.0), text)


# ---------------------------------------------------------------- the ROM
def check_rom(path):
    """Returns (ok, message, normalised ROM bytes or None). Used by the launcher too."""
    p = Path(path)
    if not p.is_file():
        return False, "File not found.", None
    size = p.stat().st_size
    if size > 8 * 1024 * 1024:
        return False, "That file is too big to be an Axelay ROM.", None
    data = p.read_bytes()
    note = ""
    if len(data) == EXPECT_SIZE + 512:                      # .smc with a copier header
        data, note = data[512:], " (512-byte copier header removed)"
    if len(data) != EXPECT_SIZE:
        return False, (f"This does not look like the Axelay ROM: it is {len(data):,} bytes, and Axelay (USA) is exactly {EXPECT_SIZE:,} bytes (1 MB). "
                       "Pick the file of your own Axelay (USA) dump."), None
    crc = zlib.crc32(data) & 0xFFFFFFFF
    if crc != EXPECT_CRC:
        return False, (f"Not compatible: checksum {crc:08X}, expected {EXPECT_CRC:08X}. "
                       "This needs the clean USA version of Axelay; patched, hacked or other-region dumps do not work."), None
    return True, f"Compatible: Axelay (USA), checksum {crc:08X}{note}.", data


# ---------------------------------------------------------------- tools
def find_tool(name, hint):
    cands = []
    if hint:
        cands.append(Path(hint))
    for base in (HERE, HERE.parent):                                      # the launcher package carries its own compiler
        cands.append(base / "toolchain" / "bin" / (name + EXE))
    for c in cands:
        if c.is_file():
            return str(c)
    return shutil.which(name)


def _sdl_from_config(cfg):
    """Ask sdl2-config (a shell script: on Windows it needs sh)."""
    for pre in ([], ["sh"]):
        try:
            out = lambda opt: subprocess.check_output(pre + [cfg, opt], text=True, stderr=subprocess.DEVNULL).split()
            cflags, libs, prefix = out("--cflags"), out("--libs"), out("--prefix")
            if cflags and libs:
                return cflags, libs, Path(prefix[0]) if prefix else None
        except Exception:
            continue
    return None


def _sdl_from_prefix(p):
    p = Path(p)
    inc = p / "include" / "SDL2"
    if not (inc / "SDL.h").is_file():
        if (p / "include" / "SDL.h").is_file():
            inc = p / "include"
        else:
            return None
    cflags = [f"-I{inc}"] + (["-Dmain=SDL_main"] if IS_WIN else [])
    libs = [f"-L{p / 'lib'}"] + (["-lmingw32"] if IS_WIN else []) + ["-lSDL2main", "-lSDL2"] + (["-mwindows"] if IS_WIN else [])
    return cflags, libs, p


def sdl_flags(prefix, need, cc):
    """(cflags, libs, SDL2.dll or None). Tries --sdl, the package's own SDL2 folder, sdl2-config, then the compiler's own prefix."""
    if not need:
        return [], [], None
    found = None
    if prefix:
        found = _sdl_from_prefix(prefix)
        if not found:
            raise Fail(5, f"No SDL2 headers found under {prefix} (expected include/SDL2/SDL.h).")
    if not found:
        for base in (HERE, HERE.parent):
            for sub in ("SDL2", "SDL2/x86_64-w64-mingw32"):
                found = found or _sdl_from_prefix(base / sub)
    if not found:
        cfg = shutil.which("sdl2-config")
        found = _sdl_from_config(cfg) if cfg else None
    if not found and cc:
        found = _sdl_from_prefix(Path(cc).resolve().parent.parent)         # e.g. MSYS2: <prefix>/bin/gcc.exe, <prefix>/include/SDL2
    if not found:
        raise Fail(5, "SDL2 was not found. Install it (MSYS2: pacman -S mingw-w64-ucrt-x86_64-SDL2) or pass --sdl <folder>.")
    cflags, libs, pre = found
    dll = None
    for d in ([pre / "bin" / "SDL2.dll"] if pre else []) + [Path(cc).resolve().parent / "SDL2.dll" if cc else Path("nonexistent")]:
        if d.is_file():
            dll = d
            break
    return cflags, libs, dll


# ---------------------------------------------------------------- hashing / caching
def file_hash(*paths, extra=""):
    h = hashlib.sha256(extra.encode())
    for p in paths:
        h.update(Path(p).read_bytes())
    return h.hexdigest()


def run(cmd, cwd=None, code=4, what="command"):
    r = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, creationflags=NO_WINDOW)
    if r.returncode != 0:
        tail = "\n".join(r.stdout.strip().splitlines()[-25:])
        raise Fail(code, f"{what} failed:\n{tail}")
    return r.stdout


def build_stamp(src, work):
    """One hash of everything the built game depends on (the tool and runtime sources, the code log and the ROM the game runs from)."""
    src = Path(src)
    files = [src / n for n in ("translate.py", "axelay_disasm.py", "log.cdl", "missed_entries.txt")]
    files += sorted(src.glob("*.c")) + sorted(src.glob("*.h"))
    files += sorted((src / "third_party" / "lakesnes").glob("*.[ch]"))
    files += sorted(f for f in (src / ACH_DIR).rglob("*") if f.suffix in (".c", ".h"))
    files.append(Path(work) / "game.rom")
    h = hashlib.sha256()
    for f in files:
        h.update(f.name.encode())
        h.update(f.read_bytes() if f.is_file() else b"-")
    return h.hexdigest()


def is_current(a, target="axelay"):
    """True when the game in the work folder was built from these sources and the ROM copy that is already there."""
    work = Path(a.work).resolve()
    exe = work / (target + EXE)
    stamp = work / "built.stamp"
    try:
        return exe.is_file() and stamp.is_file() and stamp.read_text() == build_stamp(Path(a.src).resolve(), work)
    except OSError:
        return False


def build(a):
    src = Path(a.src).resolve()
    work = Path(a.work).resolve()
    obj = work / "obj"
    obj.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    (work / "built.stamp").unlink(missing_ok=True)                # a cancelled run leaves nothing that looks finished
    (work / ("axelay.tmp" + EXE)).unlink(missing_ok=True)

    step(1, "Checking the ROM")
    ok, msg, rom = check_rom(a.rom)
    say(msg)
    if not ok:
        raise Fail(2, msg)
    romfile = work / "game.rom"                                   # the exe reads the ROM at run time from here
    if not romfile.exists() or romfile.read_bytes() != rom:
        romfile.write_bytes(rom)

    step(2, "Looking for the compiler")
    cc = find_tool("gcc", a.cc)
    if not cc:
        raise Fail(5, "gcc was not found. Use the MSYS2 UCRT64 terminal, put gcc on the PATH, or pass --cc <path to gcc>.")
    say(f"compiler: {cc}")
    want_sdl = a.target == "axelay"
    sflags, slibs, sdll = sdl_flags(a.sdl, want_sdl, cc)

    step(3, "Translating the ROM's code to C")
    gen = work / "gen_all.c"
    tin = [src / "translate.py", src / "axelay_disasm.py", src / "log.cdl", src / "missed_entries.txt"]
    for f in tin:
        if not f.is_file():
            raise Fail(5, f"Missing tool file: {f.name}")
    stamp = file_hash(*tin, romfile)
    stamp_file = work / "gen_all.stamp"
    if gen.exists() and stamp_file.exists() and stamp_file.read_text() == stamp and not a.force:
        say("translated code is up to date")
    else:
        out = run([sys.executable, str(src / "translate.py"), str(romfile), str(src / "log.cdl"), str(gen),
                   "--all", "--extra", str(src / "missed_entries.txt")], cwd=work, code=3, what="translate.py")
        for line in out.strip().splitlines()[-2:]:
            say(line)
        stamp_file.write_text(stamp)

    step(4, "Compiling (the first time takes a minute or two)")
    headers = sorted(glob.glob(str(src / "*.h")) + glob.glob(str(src / "third_party" / "lakesnes" / "*.h"))
                     + glob.glob(str(src / ACH_DIR / "**" / "*.h"), recursive=True))
    hdr_hash = file_hash(*headers)
    inc = [f"-I{src}", f"-I{src / 'third_party' / 'lakesnes'}"]
    jobs = []       # (object path, source path, flags)
    jobs.append((obj / "gen_all.o", gen, ["-O1", "-DTRACE_PC"] + inc, [stamp]))
    for n in ("runtime", "hw", "interp", "coop"):
        jobs.append((obj / f"{n}.o", src / f"{n}.c", ["-O2", "-DTRACE_PC"] + inc, []))
    jobs.append((obj / "ach.o", src / "ach.c", ["-O2", "-DTRACE_PC"] + inc + ach_includes(src), []))
    for f, oname in ach_sources(src):
        jobs.append((obj / f"{oname}.o", f, ACH_FLAGS + ach_includes(src), []))
    for n in LAKE:
        jobs.append((obj / f"lake_{n}.o", src / "third_party" / "lakesnes" / f"{n}.c", ["-O2"], []))
    main_src = "sdl_main" if want_sdl else "play"
    jobs.append((obj / f"{main_src}.o", src / f"{main_src}.c", ["-O2"] + inc + sflags, []))

    todo = []
    for o, s, flags, extra in jobs:
        h = file_hash(s, extra=hdr_hash + " ".join(flags) + "".join(extra))
        hf = o.with_suffix(".hash")
        if not (o.exists() and hf.exists() and hf.read_text() == h) or a.force:
            todo.append((o, s, flags, h, hf))
    say(f"{len(todo)} of {len(jobs)} files to compile")
    todo.sort(key=lambda j: j[0].name != "gen_all.o")             # the big one first, the rest run beside it

    def compile_one(j):
        o, s, flags, h, hf = j
        run([cc, *flags, "-c", str(s), "-o", str(o)], code=4, what=f"compiling {s.name}")
        hf.write_text(h)
        return o.name

    done = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
        futs = [ex.submit(compile_one, j) for j in todo]
        for f in concurrent.futures.as_completed(futs):
            f.result()
            done += 1
            say(f"  compiled {f.result()}  ({done}/{len(todo)})")
            progress(0.15 + 0.78 * done / max(1, len(todo)), f"Compiling ({done}/{len(todo)})")

    step(5, "Linking")
    objs = [str(j[0]) for j in jobs]
    exe_name = ("axelay" if want_sdl else "play") + EXE
    exe = work / exe_name
    tmp_exe = work / ("axelay.tmp" + EXE)                         # linked under another name, so a cancelled link never leaves a half exe
    link = [cc, "-o", str(tmp_exe), *objs, *slibs, "-lm"]
    if IS_WIN and want_sdl:
        link.insert(1, "-static-libgcc")
        if a.console:
            link = [x for x in link if x != "-mwindows"]
    run(link, code=4, what="linking")
    os.replace(tmp_exe, exe)
    if sdll:
        shutil.copy2(sdll, work / "SDL2.dll")
    (work / "built.stamp").write_text(build_stamp(src, work))

    step(6, "Done")
    say(f"built {exe} in {time.time() - t0:.0f} s")
    return exe


def main():
    ap = argparse.ArgumentParser(description="Build the native Axelay game from your own ROM.")
    ap.add_argument("rom", nargs="?", help="your Axelay (USA) ROM (.sfc / .smc)")
    ap.add_argument("--rom", "--game", dest="rom_opt", help="the same, as one argument (RecompLauncher passes --game=<path>)")
    ap.add_argument("--prepare", action="store_true",
                    help="RecompLauncher setup step: no window, prints 'progress <0..1> <text>' lines, builds only when needed, exit 0 = done")
    ap.add_argument("--check", action="store_true", help="only check the ROM")
    ap.add_argument("--src", default=str(HERE), help="folder with the tool and runtime sources (default: next to this script)")
    ap.add_argument("--work", default=str(HERE / "build_cache"), help="where the build goes (default: ./build_cache)")
    ap.add_argument("--cc", help="path to gcc")
    ap.add_argument("--sdl", help="SDL2 folder (with include/ lib/ bin/); not needed when sdl2-config works")
    ap.add_argument("--target", choices=("axelay", "play"), default="axelay",
                    help="axelay = the game window (default); play = the headless test program")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--console", action="store_true", help="Windows: keep a console window (shows messages)")
    ap.add_argument("--force", action="store_true", help="rebuild everything")
    a = ap.parse_args()
    a.rom = a.rom_opt or a.rom
    global PREPARE
    PREPARE = a.prepare
    if a.prepare and hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")                  # RecompLauncher reads what the step prints as UTF-8
    try:
        if a.prepare:
            work = Path(a.work).resolve()
            kept = work / "game.rom"                              # the ROM copy the first build kept: later builds (a new release) use it
            if not a.rom and kept.is_file():
                a.rom = str(kept)
            if a.rom:
                ok, msg, rom = check_rom(a.rom)
                if not ok:
                    say(f"wrong-input game {msg}")                # RecompLauncher sends the player back to pick the file again
                    raise Fail(2, msg)
                if is_current(a, a.target) and kept.is_file() and kept.read_bytes() == rom:
                    progress(1.0, "Already built")
                    return 0
        elif not a.rom:
            raise Fail(2, "No ROM given. Pick your own Axelay (USA) ROM.")
        if not a.rom:
            say("wrong-input game No ROM was given and none is kept from an earlier build. Pick your own Axelay (USA) ROM.")
            raise Fail(2, "No ROM given. Pick your own Axelay (USA) ROM.")
        if a.check:
            ok, msg, _ = check_rom(a.rom)
            say(msg)
            say("RESULT ok" if ok else f"RESULT error {msg}")
            return 0 if ok else 2
        Path(a.work).mkdir(parents=True, exist_ok=True)
        exe = build(a)
        if not a.prepare:
            say(f"RESULT ok {exe}")
        return 0
    except Fail as e:
        if a.prepare:                                             # the reason goes last, in words a player can act on
            say(e.msg)
            return e.code
        say(f"RESULT error {e.msg.splitlines()[0]}")
        if "\n" in e.msg:
            say(e.msg)
        return e.code


if __name__ == "__main__":
    sys.exit(main())
