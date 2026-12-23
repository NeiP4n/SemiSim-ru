"""Integration tests for SS-01; only synthetic files in temporary directories.

Run on Linux: python3 -m unittest discover -s tests -v
The Windows folder dialog and registry need separate native Windows QA.
"""
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
import zipfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1] / "src/setup.c"
JAR = "SemiSim-2.2.1.jar"
CFG = b"app.classpath=$APPDIR/SemiSim-2.2.1.jar\n"
PATCH = b"synthetic translation, not a game file"


def snapshot(root):
    return {str(p.relative_to(root)): p.read_bytes() if p.is_file() else None
            for p in root.rglob("*")}


@unittest.skipUnless(os.name == "posix" and shutil.which("gcc"), "Linux + gcc required")
class FolderPickerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.build.name) / "setup"
        subprocess.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-o", str(cls.binary), str(SOURCE)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.install = self.root / "Установщик с пробелами"
        self.install.mkdir()
        self.home = self.root / "home"
        self.home.mkdir()
        self.exe = self.install / "setup"
        shutil.copy2(self.binary, self.exe)
        # Exact trailer format; no original game or actual translation data.
        offset = self.exe.stat().st_size
        with self.exe.open("ab") as f:
            f.write(b"SEMISIMPAYL" + struct.pack("<i", 1))
            f.write(b"ru-patch.jar".ljust(64, b"\0"))
            f.write(struct.pack("<i", len(PATCH)) + PATCH)
            f.write(b"SEMISIMEND" + struct.pack("<q", offset))
        self.env = dict(os.environ, HOME=str(self.home),
                        XDG_DATA_HOME=str(self.home / "xdg"))

    def game(self, location):
        app = location / "lib/app"
        app.mkdir(parents=True)
        (app / JAR).write_bytes(b"synthetic original")
        (app / "SemiSim.cfg").write_bytes(CFG)
        return location

    def run_installer(self, answers="", *args, expected=0):
        proc = subprocess.run([str(self.exe), *map(str, args)], input=answers,
                              capture_output=True, text=True, env=self.env,
                              cwd=self.root, timeout=10)
        self.assertEqual(proc.returncode, expected, proc.stdout + proc.stderr)
        return proc.stdout + proc.stderr

    def assert_installed(self, game):
        app = game / "lib/app"
        self.assertEqual((app / JAR).read_bytes(), b"synthetic original")
        self.assertEqual((app / "ru-patch.jar").read_bytes(), PATCH)
        self.assertEqual((app / "SemiSim.cfg").read_bytes(),
                         b"app.classpath=$APPDIR/ru-patch.jar\n" + CFG)
        self.assertFalse(any(self.install.glob(".semisim_payload_*")))

    def test_explicit_cyrillic_space_path(self):
        game = self.game(self.root / "отдельная папка" / "Игра SemiSim")
        self.assertIn(str(game), self.run_installer("y\n", game))
        self.assert_installed(game)

    def test_manual_picker_when_not_found(self):
        game = self.game(self.root / "другой диск" / "SemiSim")
        output = self.run_installer(f"m\n{game}\ny\n")
        self.assertIn("автоматически не найдена", output)
        self.assert_installed(game)

    def test_missing_game_cancel_no_writes(self):
        before = snapshot(self.root)
        output = self.run_installer("\n")
        self.assertIn("автоматически не найдена", output)
        self.assertEqual(snapshot(self.root), before)

    def test_invalid_manual_folder_then_cancel(self):
        invalid = self.root / "не игра"
        (invalid / "lib/app").mkdir(parents=True)
        (invalid / "lib/app" / JAR).write_bytes(b"no cfg")
        before = snapshot(self.root)
        output = self.run_installer(f"m\n{invalid}\n\n")
        self.assertIn("не содержит JAR и CFG", output)
        self.assertEqual(snapshot(self.root), before)

    def test_invalid_explicit_folder_no_writes(self):
        invalid = self.root / "wrong"
        invalid.mkdir()
        before = snapshot(self.root)
        self.run_installer("y\n", invalid, expected=2)
        self.assertEqual(snapshot(self.root), before)

    def test_invalid_config_no_writes(self):
        game = self.game(self.root / "wrong config")
        (game / "lib/app/SemiSim.cfg").write_bytes(b"not an application config")
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=3)
        self.assertEqual(snapshot(self.root), before)

    def test_unsupported_version_no_writes(self):
        game = self.game(self.root / "other version")
        app = game / "lib/app"
        (app / JAR).rename(app / "SemiSim-2.3.0.jar")
        (app / "SemiSim.cfg").write_bytes(b"app.classpath=$APPDIR/SemiSim-2.3.0.jar\n")
        before = snapshot(self.root)
        output = self.run_installer("y\n", game, expected=4)
        self.assertIn("2.2.1", output)
        self.assertEqual(snapshot(self.root), before)

    def test_stale_supported_jar_but_active_wrong_version_no_writes(self):
        game = self.game(self.root / "stale jars")
        app = game / "lib/app"
        (app / "SemiSim-2.3.0.jar").write_bytes(b"other synthetic version")
        (app / "SemiSim.cfg").write_bytes(b"app.classpath=$APPDIR/SemiSim-2.3.0.jar\n")
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=3)
        self.assertEqual(snapshot(self.root), before)

    def test_manifest_conflicts_with_jar_version(self):
        game = self.game(self.root / "conflicting metadata")
        (game / "lib/app/.jpackage.xml").write_text('<app-version>2.3.0</app-version>')
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=3)
        self.assertEqual(snapshot(self.root), before)

    def test_manual_picker_cancel_no_writes(self):
        before = snapshot(self.root)
        self.run_installer("m\n\n")
        self.assertEqual(snapshot(self.root), before)

    def test_cancel_install_and_rollback_no_writes(self):
        game = self.game(self.install / "SemiSim")
        before = snapshot(self.root)
        self.run_installer("1\nn\n")
        self.assertEqual(snapshot(self.root), before)
        self.run_installer("1\ny\n")
        self.assert_installed(game)
        before = snapshot(self.root)
        self.run_installer("1\nn\n")
        self.assertEqual(snapshot(self.root), before)

    def test_install_then_rollback_restores_help_and_cfg_bytes(self):
        game = self.game(self.root / "Последняя проверка")
        app = game / "lib/app"
        cfg = (b"# comment ru-patch.jar stays intact\r\n" +
               CFG.replace(b"\n", b"\r\n") + b"app.mainclass=Main\r\n")
        (app / "SemiSim.cfg").write_bytes(cfg)
        (app / "README.html").write_bytes(b"old guide")
        (app / "examples.html").write_bytes(b"old examples")
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"new guide")
        (payload / "examples.html").write_bytes(b"new examples")
        before = snapshot(self.root)
        self.run_installer("y\n", game)
        self.assertEqual((app / "README.html").read_bytes(), b"new guide")
        self.assertEqual((app / "README.html.orig").read_bytes(), b"old guide")
        self.assertIn(b"app.classpath=$APPDIR/ru-patch.jar\r\n", (app / "SemiSim.cfg").read_bytes())
        self.run_installer("y\n", game)
        self.assertEqual(snapshot(self.root), before)

    def test_existing_cfg_temp_does_not_destroy_original_or_patch(self):
        game = self.game(self.root / "test conflict")
        app = game / "lib/app"
        (app / "SemiSim.cfg.tmp").write_bytes(b"unrelated user file")
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=1)
        self.assertEqual(snapshot(self.root), before)

    def test_existing_help_backup_keeps_original(self):
        game = self.game(self.root / "test backup conflict")
        app = game / "lib/app"
        (app / "README.html").write_bytes(b"original")
        (app / "README.html.orig").write_bytes(b"pre-existing backup")
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"translation")
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=1)
        self.assertEqual(snapshot(self.root), before)

    def test_multiple_candidates_choose_second(self):
        games = [self.game(self.install / "Game one"),
                 self.game(self.home / "Игра два")]
        # Discovery order starts at installer, then profile.
        before = snapshot(games[0])
        output = self.run_installer("2\ny\n")
        self.assertIn(f"1) {games[0]}", output)
        self.assertIn(f"2) {games[1]}", output)
        self.assertEqual(snapshot(games[0]), before)
        self.assert_installed(games[1])

    def windows_game(self, location, version="2.2.1", jar_name=None):
        app = location / "app"
        app.mkdir(parents=True)
        jar_name = jar_name or f"SemiSim-{version}.jar"
        (app / jar_name).write_bytes(b"synthetic original")
        (app / "SemiSim.cfg").write_bytes(
            b"[Application]\r\n" + f"app.classpath=$APPDIR\\{jar_name}\r\n".encode() +
            b"app.mainclass=Main\r\n")
        (app / ".jpackage.xml").write_text(f'<app-version>{version}</app-version>')
        (app / "README.html").write_bytes(b"original help")
        (app / "examples.html").write_bytes(b"original examples")
        return location

    def test_root_help_install_and_rollback_both_layouts(self):
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"RU readme")
        (payload / "examples.html").write_bytes(b"RU examples")
        for layout in ("app", "lib/app"):
            with self.subTest(layout=layout):
                game = (self.windows_game(self.root / "Windows с пробелами")
                        if layout == "app" else self.game(self.root / "Linux с пробелами"))
                app = game / layout
                # Actual Steam layout has the help at the root; ensure an
                # older copy beside the CFG is not incorrectly preferred.
                for name in ("README.html", "examples.html"):
                    (game / name).write_bytes(("EN root " + name).encode())
                    (app / name).write_bytes(("EN legacy " + name).encode())
                before = snapshot(self.root)
                self.run_installer("n\n", game)
                self.assertEqual(snapshot(self.root), before)
                self.run_installer("y\n", game)
                for name, translated in (("README.html", b"RU readme"),
                                         ("examples.html", b"RU examples")):
                    self.assertEqual((game / name).read_bytes(), translated)
                    self.assertEqual((game / (name + ".orig")).read_bytes(),
                                     ("EN root " + name).encode())
                    self.assertEqual((app / name).read_bytes(), ("EN legacy " + name).encode())
                    self.assertFalse((app / (name + ".orig")).exists())
                installed = snapshot(self.root)
                self.run_installer("n\n", game)
                self.assertEqual(snapshot(self.root), installed)
                self.run_installer("y\n", game)
                self.assertEqual(snapshot(self.root), before)

    def test_mixed_help_locations_restore_from_actual_backup(self):
        game = self.windows_game(self.root / "mixed help")
        app = game / "app"
        (game / "README.html").write_bytes(b"EN root readme")
        # examples.html only exists beside CFG (as on older layouts).
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"RU readme")
        (payload / "examples.html").write_bytes(b"RU examples")
        self.run_installer("y\n", game)
        self.assertEqual((game / "README.html").read_bytes(), b"RU readme")
        self.assertEqual((app / "examples.html").read_bytes(), b"RU examples")
        (game / "README.html").unlink()
        # A new root copy must not redirect restoration of the app backup.
        (game / "examples.html").write_bytes(b"unrelated newly created root")
        self.run_installer("y\n", game)
        self.assertEqual((game / "README.html").read_bytes(), b"EN root readme")
        self.assertEqual((app / "examples.html").read_bytes(), b"original examples")
        self.assertEqual((game / "examples.html").read_bytes(), b"unrelated newly created root")
        self.assertFalse((game / "README.html.orig").exists())
        self.assertFalse((app / "examples.html.orig").exists())

    def test_conflicting_help_backups_fail_without_writes(self):
        game = self.windows_game(self.root / "conflicting backups")
        app = game / "app"
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"RU")
        (game / "README.html").write_bytes(b"root")
        (game / "README.html.orig").write_bytes(b"root original")
        (app / "README.html.orig").write_bytes(b"app original")
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=1)
        self.assertEqual(snapshot(self.root), before)

    def test_windows_layout_discovery_selection_and_cancel(self):
        game = self.windows_game(self.install / "Windows игра")
        self.game(self.home / "Linux копия")
        before = snapshot(self.root)
        text = self.run_installer("1\nn\n")
        self.assertIn(str(game), text)
        self.assertIn("Linux копия", text)
        self.assertEqual(snapshot(self.root), before)

    def test_windows_layout_wrong_version_no_writes(self):
        game = self.windows_game(self.root / "Windows версия", version="2.3.0")
        before = snapshot(self.root)
        output = self.run_installer("y\n", game, expected=4)
        self.assertIn("2.3.0", output)
        self.assertIn("2.2.1", output)
        self.assertEqual(snapshot(self.root), before)

    def test_windows_layout_unversioned_jar_uses_xml(self):
        game = self.windows_game(self.root / "Windows xml", jar_name="SemiSim.jar")
        before = snapshot(self.root)
        self.run_installer("y\n", game)
        self.assertTrue((game / "app" / "ru-patch.jar").is_file())
        self.run_installer("y\n", game)
        self.assertEqual(snapshot(self.root), before)

    def test_both_layouts_in_same_game_fail_closed(self):
        game = self.windows_game(self.root / "ambiguous")
        self.game(game)
        before = snapshot(self.root)
        self.run_installer("y\n", game, expected=3)
        self.assertEqual(snapshot(self.root), before)

    def test_inactive_app_patch_not_treated_as_installed(self):
        game = self.windows_game(self.root / "inactive")
        (game / "app" / "ru-patch.jar").write_bytes(b"unowned existing file")
        before = snapshot(self.root)
        output = self.run_installer("y\n", game, expected=1)
        self.assertIn("Установить русский перевод", output)
        self.assertNotIn("Вернуть английский оригинал?", output)
        self.assertEqual(snapshot(self.root), before)

    @unittest.skipUnless(shutil.which("java"), "Java runtime required for actual classpath launch")
    def test_windows_layout_install_launch_rollback_real_jvm(self):
        game = self.windows_game(self.root / "Игра Windows с пробелами")
        app = game / "app"
        # Nee's exact finding: old unrelated patch in root, not in CFG.
        (game / "ru-patch.jar").write_bytes(b"old root patch; leave untouched")
        payload = self.install / "payload"
        payload.mkdir()
        (payload / "README.html").write_bytes(b"translated help")
        (payload / "examples.html").write_bytes(b"translated examples")
        # Use real tiny JARs made only from synthetic Java source.
        def make_jar(path, output):
            with tempfile.TemporaryDirectory() as work:
                source = Path(work) / "Main.java"
                source.write_text('public class Main {public static void main(String[] args) '
                                  '{System.out.println("' + output + '");}}')
                if shutil.which("javac"):
                    compiler = ["javac"]
                else:
                    compiler = ["java", "-m", "jdk.compiler/com.sun.tools.javac.Main"]
                subprocess.run([*compiler, "-d", work, str(source)], check=True,
                               capture_output=True, timeout=30)
                with zipfile.ZipFile(path, "w") as z:
                    z.write(Path(work) / "Main.class", "Main.class")

        make_jar(app / JAR, "ORIGINAL")
        make_jar(payload / "ru-patch.jar", "TRANSLATED")
        # Use freshly built installer without embedded dummy bytes in this test.
        shutil.copy2(self.binary, self.exe)

        def launch():
            entries = []
            main = None
            for line in (app / "SemiSim.cfg").read_text().splitlines():
                if line.startswith("app.classpath="):
                    value = line.split("=", 1)[1]
                    self.assertTrue(value.startswith(("$APPDIR/", "$APPDIR\\")))
                    entries.append(str(app / value[8:].replace("\\", "/")))
                elif line.startswith("app.mainclass="):
                    main = line.split("=", 1)[1]
            return subprocess.check_output(["java", "-cp", os.pathsep.join(entries), main],
                                           text=True, timeout=30).strip()

        before = snapshot(self.root)
        self.assertEqual(launch(), "ORIGINAL")
        self.run_installer("n\n", game)
        self.assertEqual(snapshot(self.root), before)
        output = self.run_installer("y\n", game)
        self.assertIn("Установить русский перевод", output)
        self.assertNotIn("Вернуть английский оригинал?", output)
        self.assertIn(b"app.classpath=$APPDIR\\ru-patch.jar\r\n", (app / "SemiSim.cfg").read_bytes())
        self.assertEqual((game / "ru-patch.jar").read_bytes(), before[str((game / "ru-patch.jar").relative_to(self.root))])
        self.assertEqual((app / JAR).read_bytes(), before[str((app / JAR).relative_to(self.root))])
        self.assertEqual(launch(), "TRANSLATED")
        installed = snapshot(self.root)
        self.run_installer("n\n", game)
        self.assertEqual(snapshot(self.root), installed)
        output = self.run_installer("y\n", game)
        self.assertIn("Вернуть английский оригинал?", output)
        self.assertEqual(launch(), "ORIGINAL")
        self.assertEqual(snapshot(self.root), before)

    def test_steam_libraries_current_legacy_and_dedup(self):
        steam = self.home / ".local/share/Steam"
        primary = self.game(steam / "steamapps/common/SemiSim")
        extra = self.root / "Steam библиотека"
        game = self.game(extra / "steamapps/common/SemiSim")
        legacy = self.root / "отдельная библиотека"
        third = self.game(legacy / "steamapps/common/SemiSim")
        (steam / "steamapps/libraryfolders.vdf").write_text(
            '"libraryfolders" {\n'
            f'"0" {{ "path" "{steam}" "apps" {{ "4864110" "0" }} }}\n'
            f'"1" {{ "path" "{extra}" }}\n'
            f'"2" "{legacy}"\n'
            f'"3" {{ "path" "{extra}" }}\n'
            '}\n', encoding="utf-8")
        before = snapshot(self.root)
        output = self.run_installer("\n")
        listed = re.findall(r"^  \d+\) (.*)$", output, re.MULTILINE)
        self.assertEqual(set(listed), {str(primary), str(game), str(third)})
        self.assertEqual(len(listed), 3)
        self.assertEqual(snapshot(self.root), before)
        before_primary, before_third = snapshot(primary), snapshot(third)
        self.run_installer(f"{listed.index(str(game)) + 1}\ny\n")
        self.assert_installed(game)
        self.assertEqual(snapshot(primary), before_primary)
        self.assertEqual(snapshot(third), before_third)


if __name__ == "__main__":
    unittest.main()
