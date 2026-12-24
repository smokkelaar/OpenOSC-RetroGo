"""Portable package/boot tests; no PlatformIO build, flash or USB connection.

OPENOSC_ROOT may select an alternate OpenOSC checkout. CXX may name a host
compiler; Windows defaults to the adjacent MSYS2 toolchain when present.
"""
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OPENOSC = Path(os.environ.get("OPENOSC_ROOT", ROOT.parent / "OpenOSC-src")).resolve()
sys.path.insert(0, str(OPENOSC / "scripts"))
import board_config
import font_pack
import package_image as upstream

spec = importlib.util.spec_from_file_location("retrogo_package", ROOT / "tools/package.py")
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


def program(origin, size=8192):
    data = bytearray(b"\x55" * size)
    struct.pack_into("<II", data, 0, 0x2001FF00, origin + 9)
    return bytes(data)


def mutate_word(data, offset, value):
    changed = bytearray(data)
    struct.pack_into("<I", changed, offset, value)
    return bytes(changed)


class CombinedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        candidate = ROOT.parent / "msys2/ucrt64/bin/g++.exe"
        compiler = os.environ.get("CXX") or (str(candidate) if os.name == "nt" and candidate.is_file()
                                            else shutil.which("g++"))
        if not compiler:
            raise RuntimeError("A host C++ compiler is required; set CXX (no firmware build needed)")
        cls.compiler = compiler
        cls.environment = dict(os.environ)
        cls.environment["PATH"] = str(Path(compiler).resolve().parent) + os.pathsep + os.environ.get("PATH", "")
        cls.build = ROOT / "build/host-validation"
        cls.build.mkdir(parents=True, exist_ok=True)
        cls.binaries = {}
        cls.boards = [board_config.load(name) for name in ("zt703s", "zt706s")]
        for board in cls.boards:
            binary = cls.build / (f"boot-{board.id}" + (".exe" if os.name == "nt" else ""))
            command = [compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                       f"-DOPENOSC_BOARD={board.model}", "-I" + str(ROOT / "tests/support"),
                       "-I" + str(ROOT / "integration/openosc"), "-I" + str(OPENOSC / "include"),
                       str(ROOT / "tests/retro_go_validator.cpp"),
                       str(ROOT / "integration/openosc/retro_go_boot.cpp"),
                       str(OPENOSC / "src/update/image.cpp"), str(OPENOSC / "src/update/crc32.cpp"),
                       "-o", str(binary)]
            if os.environ.get("RETROGO_SANITIZE") == "1":
                command[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
            subprocess.run(command, cwd=ROOT, env=cls.environment, check=True, timeout=90)
            cls.binaries[board.id] = binary

    def combined(self, board, app=None, game=None):
        app = app if app is not None else upstream.add_trailer(program(upstream.LOAD_ADDRESS), board)
        game = game if game is not None else program(package.SLOT_VECTOR)
        return package.combined_image(app, game, "NET1", "RG-test", board, upstream)

    def validate_native(self, board, image, expected):
        with tempfile.TemporaryDirectory(prefix="retrogo-validator-") as temporary:
            path = Path(temporary) / "image.osc"
            path.write_bytes(image)
            outcome = subprocess.run([self.binaries[board.id], path], env=self.environment, timeout=10)
            self.assertEqual(outcome.returncode, 0 if expected else 2)

    def test_native_validator_and_actual_f4_gate_both_boards(self):
        for board in self.boards:
            with self.subTest(board=board.id):
                completed = subprocess.run([self.binaries[board.id]], env=self.environment,
                                           check=True, text=True, capture_output=True, timeout=20)
                print(completed.stdout.strip())
                self.assertIn("PASS:", completed.stdout)

    def test_layout_constants_match_all_three_production_definitions(self):
        header = (ROOT / "integration/openosc/retro_go_image.hpp").read_text()
        linker = (ROOT / "ld/runtime.ld").read_text()
        self.assertEqual(package.SLOT_BASE, 0x081C0000)
        self.assertEqual(package.SLOT_VECTOR, 0x081C0400)
        self.assertEqual(package.SLOT_PAYLOAD, 255 * 1024)
        self.assertEqual(package.SLOT_BASE % board_config.SECTOR_BYTES, 0)
        self.assertIn("0x081c0000", header.lower())
        self.assertRegex(header, r"RetroGoMaxPayload\s*=\s*255u\s*\*\s*1024u")
        self.assertRegex(linker, r"ORIGIN\s*=\s*0x081[Cc]0400.*LENGTH\s*=\s*255K")
        for board in self.boards:
            self.assertEqual(package.SLOT_VECTOR + package.SLOT_PAYLOAD, board.flash_end)

    def test_combined_preserves_net_application_and_fills_gap_only(self):
        for board in self.boards:
            with self.subTest(board=board.id):
                app = upstream.add_trailer(program(upstream.LOAD_ADDRESS), board)
                game = program(package.SLOT_VECTOR)
                image = self.combined(board, app, game)
                upstream.check_image(image, board)
                offset = package.HEADER_BYTES + package.SLOT_BASE - upstream.LOAD_ADDRESS
                self.assertEqual(image[package.HEADER_BYTES:package.HEADER_BYTES + len(app)], app)
                self.assertEqual(image[package.HEADER_BYTES + len(app):offset],
                                 b"\xff" * (offset - package.HEADER_BYTES - len(app)))
                self.assertEqual(image[offset + package.HEADER_BYTES:], game)
                embedded = image[offset:]
                self.validate_native(board, embedded, True)
                other = next(b for b in self.boards if b.id != board.id)
                self.validate_native(other, embedded, False)

    def test_exact_flash_end_and_application_overlap_boundary(self):
        board = self.boards[0]
        prefix = package.SLOT_BASE - upstream.LOAD_ADDRESS
        app = upstream.add_trailer(program(upstream.LOAD_ADDRESS, prefix - upstream.TRAILER.size), board)
        game = program(package.SLOT_VECTOR, package.SLOT_PAYLOAD)
        image = self.combined(board, app, game)
        self.assertEqual(len(image), board.flash_end - (upstream.LOAD_ADDRESS - package.HEADER_BYTES))
        upstream.check_image(image, board)
        larger = upstream.add_trailer(program(upstream.LOAD_ADDRESS, prefix - upstream.TRAILER.size + 1), board)
        with self.assertRaisesRegex(ValueError, "overlaps"):
            self.combined(board, larger, game)
        with self.assertRaisesRegex(ValueError, "255 KiB"):
            self.combined(board, app, game + b"\x00")

    def test_app_build_marker_and_program_crc_are_required(self):
        board, other = self.boards
        body = program(upstream.LOAD_ADDRESS)
        for app in (body, upstream.add_trailer(body, other),
                    upstream.add_trailer(body, board)[:-1]):
            with self.subTest(bytes=len(app)), self.assertRaisesRegex(ValueError, "build marker"):
                self.combined(board, app)
        app = bytearray(upstream.add_trailer(body, board))
        app[100] ^= 1
        with self.assertRaisesRegex(ValueError, "program CRC"):
            self.combined(board, bytes(app))

    def test_application_vectors_cannot_jump_into_game_or_headers(self):
        board = self.boards[0]
        body = program(upstream.LOAD_ADDRESS)
        for pc in (upstream.LOAD_ADDRESS + 8, upstream.LOAD_ADDRESS + 7,
                   package.SLOT_VECTOR + 9, upstream.LOAD_ADDRESS + len(body) + 1):
            app = upstream.add_trailer(mutate_word(body, 4, pc), board)
            with self.subTest(pc=hex(pc)), self.assertRaisesRegex(ValueError, "reset vector"):
                self.combined(board, app)
        for sp in (0x20000000, 0x2001FF08, 0x2001FF01, 0x24010000):
            app = upstream.add_trailer(mutate_word(body, 0, sp), board)
            with self.subTest(sp=hex(sp)), self.assertRaisesRegex(ValueError, "stack"):
                self.combined(board, app)

    def test_retrogo_vector_and_version_rejection(self):
        board = self.boards[0]
        game = program(package.SLOT_VECTOR)
        for pc in (0x081A0409, package.SLOT_VECTOR + 8, package.SLOT_VECTOR + len(game) + 1):
            with self.subTest(pc=hex(pc)), self.assertRaisesRegex(ValueError, "reset vector"):
                package.retrogo_image(mutate_word(game, 4, pc), "RG", board.image_board_id)
        for version in ("", "X" * 32, "bad\nversion", "non-ascii-é"):
            with self.subTest(version=version), self.assertRaises((ValueError, UnicodeError)):
                package.retrogo_image(game, version, board.image_board_id)
        with self.assertRaisesRegex(ValueError, "complete vector"):
            package.retrogo_image(b"1234567", "RG", board.image_board_id)

    def test_crc_damage_rejected_in_embedded_and_outer_images(self):
        board = self.boards[0]
        image = self.combined(board)
        offset = package.HEADER_BYTES + package.SLOT_BASE - upstream.LOAD_ADDRESS
        for location in (0, 64, package.HEADER_BYTES + 100, offset + 64, len(image) - 1):
            damaged = bytearray(image); damaged[location] ^= 1
            with self.subTest(location=location), self.assertRaises(ValueError):
                upstream.check_image(bytes(damaged), board)
        embedded = image[offset:]
        for location in (0, 64, 900, len(embedded) - 1):
            damaged = bytearray(embedded); damaged[location] ^= 1
            self.validate_native(board, damaged, False)
        self.validate_native(board, embedded[:-1], False)

    def test_format2_resource_bundle_preserves_combined_image(self):
        for board in self.boards:
            image = self.combined(board)
            # Structurally valid tiny synthetic bitmap resource; no rendering claim.
            font = font_pack.pack([(12, False, b"\x12\x34\x56\x78")])
            resource = [(upstream.RESOURCE_FONTS, font)]
            bundle = upstream.bundle(image, resource, board)
            recovered, recovered_resources = upstream.unbundle(bundle, board)
            self.assertEqual(recovered, image)
            self.assertEqual(recovered_resources, resource)
            self.assertEqual(upstream.image_section(bundle, board), image)
            bad = bytearray(bundle); bad[-1] ^= 1
            with self.assertRaisesRegex(ValueError, "resource"):
                upstream.unbundle(bytes(bad), board)

    def test_integration_boot_insertion_and_link_limit_are_explicit(self):
        source = (ROOT / "tools/build_combined.py").read_text()
        boot = (ROOT / "integration/openosc/retro_go_boot.cpp").read_text()
        self.assertIn('entry + "    tryRetroGo();\\n"', source)
        self.assertIn('LENGTH = 0x{SLOT_BASE:08X} - 0x08040400', source)
        self.assertRegex(boot, r"if\s*\(\(Keypad::read\(\)\s*&\s*\(Keypad::F2\s*\|\s*Keypad::F4\)\)\s*!=\s*Keypad::F4\)\s*return;")
        self.assertLess(boot.index("retroGoImageValid"), boot.index("Handoff::jump"))

    def test_arm_fatfs_runtime_timestamp_links_without_companion_clock(self):
        # Exercise the ARM FatFs choice using its actual upstream provider. The
        # runtime has no companion clock and must not invent a real-world date.
        binary = self.build / ("fat-time" + (".exe" if os.name == "nt" else ""))
        command = [self.compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                   "-include", str(ROOT / "tests/support/fat_time_target.hpp"),
                   "-I" + str(OPENOSC / "include"), "-I" + str(OPENOSC / "vendor/fatfs"),
                   str(ROOT / "tests/fat_time_runtime.cpp"),
                   str(OPENOSC / "src/storage/fat_time.cpp"), "-o", str(binary)]
        subprocess.run(command, env=self.environment, check=True, timeout=90)
        subprocess.run([binary], env=self.environment, check=True, timeout=10)
        makefile = (ROOT / "Makefile").read_text()
        platform = makefile.split("PLATFORM =", 1)[1].split("\nHAL =", 1)[0]
        self.assertIn("storage/fat_time.cpp", platform)


if __name__ == "__main__":
    unittest.main(verbosity=2)
