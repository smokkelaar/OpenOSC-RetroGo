"""Compile and run the actual Game Boy core against caller-supplied private ROMs.

Example (paths may contain spaces):
  python tests/gb_audio_host.py --rom /private/game.gb --rom /private/game.gbc
  python tests/gb_audio_host.py --rom /private/game.gb --output-dir /private/report

No copyrighted ROM, audio, or screenshot is embedded in the harness. Outputs
are metadata only unless --dump-audio is supplied, and an output directory
inside any Git working tree is rejected. PCM files are mono signed int16 at
16384 Hz. These are native CPU tests, not ARM timing or physical audio tests.
Set CC or --cc for a compiler; RETROGO_SANITIZE=1 enables ASAN/UBSAN on Linux.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def private_directory(path):
    path = path.expanduser().resolve()
    if any((parent / ".git").exists() for parent in (path, *path.parents)):
        raise ValueError("ROM-derived reports/audio must be outside every Git working tree")
    path.mkdir(parents=True, exist_ok=True)
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", type=Path, action="append", required=True)
    parser.add_argument("--frames", type=int, default=2700,
                        help="video frames per ROM; default approximately 45 seconds")
    parser.add_argument("--cc", help="native C compiler; defaults to CC or gcc")
    parser.add_argument("--output-dir", type=Path, help="private JSON report directory")
    parser.add_argument("--dump-audio", action="store_true", help="also save private PCM16 mono")
    args = parser.parse_args()
    if not 1800 <= args.frames <= 36000:
        parser.error("--frames must be between 1800 and 36000")
    if args.dump_audio and not args.output_dir:
        parser.error("--dump-audio requires a private --output-dir")
    candidate = ROOT.parent / "msys2/ucrt64/bin/gcc.exe"
    compiler = args.cc or os.environ.get("CC") or (
        str(candidate) if os.name == "nt" and candidate.is_file() else shutil.which("gcc"))
    if not compiler:
        parser.error("No native C compiler found; set CC or --cc")
    output = private_directory(args.output_dir) if args.output_dir else None
    report_path = output / "gb-audio-host-results.json" if output else None
    if report_path and report_path.exists():
        parser.error(f"Refusing to overwrite previous report: {report_path}")
    environment = dict(os.environ)
    environment["PATH"] = str(Path(compiler).resolve().parent) + os.pathsep + environment.get("PATH", "")
    sources = [ROOT / "tests/gb_audio_host.c", *sorted((ROOT / "cores/gb").glob("*.c")),
               *sorted((ROOT / "cores/gb/gnuboy").glob("*.c"))]
    results = []
    with tempfile.TemporaryDirectory(prefix="retrogo-gb-audio-host-") as temporary:
        binary = Path(temporary) / ("gb_audio_host.exe" if os.name == "nt" else "gb_audio_host")
        command = [compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "include"),
                   *map(str, sources), "-lm", "-o", str(binary)]
        sanitized = environment.get("RETROGO_SANITIZE") == "1"
        if sanitized:
            command[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, cwd=ROOT, env=environment, check=True, timeout=120)
        for number, path in enumerate(args.rom):
            path = path.expanduser().resolve(strict=True)
            if path.suffix.lower() not in (".gb", ".gbc"):
                parser.error(f"Expected a loose .gb/.gbc ROM: {path.name}")
            invocation = [str(binary), str(path), str(args.frames)]
            if args.dump_audio:
                pcm = output / f"{number + 1:02d}-{path.stem}.pcm16le"
                if pcm.exists():
                    parser.error(f"Refusing to overwrite existing audio: {pcm}")
                invocation.append(str(pcm))
            started = time.monotonic()
            completed = subprocess.run(invocation, cwd=ROOT, env=environment,
                                       text=True, capture_output=True, timeout=180)
            if completed.returncode:
                print(completed.stderr, file=sys.stderr, end="")
                raise RuntimeError(f"Game Boy audio integration failed: {path.name} "
                                   f"(exit {completed.returncode}, stdout={completed.stdout!r})")
            result = json.loads(completed.stdout)
            result.update(rom_name=path.name, rom_sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                          host_elapsed_seconds=time.monotonic() - started)
            results.append(result)
            print(json.dumps(result, sort_keys=True), flush=True)
    report = {"hardware_tested": False, "sanitized": sanitized, "compiler": compiler,
              "scope": "Actual Game Boy core with user-supplied ROMs; native CPU only",
              "audio_format": "mono signed int16 little-endian, 16384 Hz",
              "rom_data_included": False, "results": results}
    if report_path:
        with report_path.open("x", encoding="utf-8") as report_file:
            json.dump(report, report_file, indent=2)
            report_file.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
