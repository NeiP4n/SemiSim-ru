#!/usr/bin/env python3
"""Тесты проверки версии в установщиках (src/setup.c и setup_ru.sh).

Собирает установщик для Linux из src/setup.c и запускает его на временных
копиях игры; те же сценарии проверяет для setup_ru.sh. Файлы игры в
репозитории не используются: все папки игр — синтетические, во временном
каталоге.

Сценарии:
  положительный: версия 2.2.1 — перевод ставится, JAR игры не меняется;
  положительный: повторный запуск — откат, JAR игры не меняется;
  отрицательные: 2.3.0, 2.2.0, версия только в .jpackage.xml,
                 неизвестная версия (SemiSim.jar без .jpackage.xml),
                 два JAR игры, папка без игры, автопоиск без игры.
В отрицательных сценариях установщик обязан вернуть ошибку и не изменить
ни одного файла. Отсутствие игры и несовместимость — разные коды возврата.
"""

import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SETUP_SRC = ROOT / "src" / "setup.c"

EXIT_OK = 0
EXIT_NO_GAME = 2
EXIT_UNKNOWN_VER = 3
EXIT_BAD_VER = 4

PATCH_BYTES = b"RU-PATCH-TEST-PAYLOAD"
HELP_README = b"<html>RU README</html>"
HELP_EXAMPLES = b"<html>RU EXAMPLES</html>"
ORIG_README = b"<html>ORIGINAL README</html>"
ORIG_EXAMPLES = b"<html>ORIGINAL EXAMPLES</html>"
ORIGINAL_JAR = b"ORIGINAL-GAME-JAR-CONTENT"

failures = []


def check(name, cond, detail=""):
    if cond:
        print(f"  ok   {name}")
    else:
        print(f"  FAIL {name}: {detail}", file=sys.stderr)
        failures.append(name)


def snapshot(path: Path):
    """Карта относительный путь -> sha256 для всех файлов папки."""
    result = {}
    for p in sorted(path.rglob("*")):
        if p.is_file():
            result[str(p.relative_to(path))] = hashlib.sha256(p.read_bytes()).hexdigest()
    return result


def make_game(root: Path, version=None, jar_name=None, xml_version=None,
              with_cfg=True, with_xml=True):
    app = root / "lib" / "app"
    app.mkdir(parents=True, exist_ok=True)
    if jar_name is None:
        jar_name = f"SemiSim-{version}.jar" if version is not None else "SemiSim.jar"
    (app / jar_name).write_bytes(ORIGINAL_JAR)
    if with_cfg:
        (app / "README.html").write_bytes(ORIG_README)
        (app / "examples.html").write_bytes(ORIG_EXAMPLES)
        (app / "SemiSim.cfg").write_text(
            "[Application]\n"
            "app.classpath=$APPDIR/SemiSim.jar\n"
            "app.mainclass=electrodynamics.SemiSim\n"
        )
    if with_xml:
        v = xml_version if xml_version is not None else version
        if v is not None:
            (app / ".jpackage.xml").write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<jpackage-state version="1">\n'
                f'  <app-version>{v}</app-version>\n'
                '</jpackage-state>\n'
            )
    return root


def run_setup(exe: Path, args, stdin_text="y\n\n"):
    return subprocess.run(
        [str(exe)] + [str(a) for a in args],
        input=stdin_text,
        capture_output=True,
        text=True,
        timeout=30,
    )


def out(res):
    return (res.stdout or "") + (res.stderr or "")


def main() -> int:
    if not SETUP_SRC.is_file():
        print(f"ПРОВАЛ: нет {SETUP_SRC}", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="semisim-ver-") as tmp:
        work = Path(tmp)
        run_dir = work / "run"
        (run_dir / "payload").mkdir(parents=True)
        exe = run_dir / "setup-linux"

        build = subprocess.run(
            ["gcc", "-O2", "-Wall", "-Wextra", "-o", str(exe), str(SETUP_SRC)],
            capture_output=True, text=True,
        )
        if build.returncode != 0:
            print("ПРОВАЛ: src/setup.c не собрался:", file=sys.stderr)
            print(build.stdout + build.stderr, file=sys.stderr)
            return 1

        (run_dir / "payload" / "ru-patch.jar").write_bytes(PATCH_BYTES)
        (run_dir / "payload" / "README.html").write_bytes(HELP_README)
        (run_dir / "payload" / "examples.html").write_bytes(HELP_EXAMPLES)

        # --- положительный сценарий: 2.2.1 ---
        print("== положительный: игра 2.2.1 ==")
        game = make_game(work / "games" / "ok", version="2.2.1")
        jar = game / "lib" / "app" / "SemiSim-2.2.1.jar"
        jar_before = hashlib.sha256(jar.read_bytes()).hexdigest()
        res = run_setup(exe, [game])
        app = game / "lib" / "app"
        cfg = (app / "SemiSim.cfg").read_text()
        check("код 0", res.returncode == EXIT_OK, f"код {res.returncode}: {out(res)}")
        check("сообщает версию игры и поддерживаемую", "2.2.1" in out(res), out(res))
        check("ru-patch.jar установлен",
              (app / "ru-patch.jar").is_file()
              and (app / "ru-patch.jar").read_bytes() == PATCH_BYTES)
        check("classpath перевода первым",
              cfg.splitlines()[1] == "app.classpath=$APPDIR/ru-patch.jar", cfg)
        check("JAR игры не изменён",
              hashlib.sha256(jar.read_bytes()).hexdigest() == jar_before)
        check("справка заменена, оригинал в .orig",
              (app / "README.html").read_bytes() == HELP_README
              and (app / "README.html.orig").read_bytes() == ORIG_README
              and (app / "examples.html").read_bytes() == HELP_EXAMPLES
              and (app / "examples.html.orig").read_bytes() == ORIG_EXAMPLES)

        print("== положительный: откат ==")
        res = run_setup(exe, [game])
        cfg = (app / "SemiSim.cfg").read_text()
        check("код 0", res.returncode == EXIT_OK, f"код {res.returncode}: {out(res)}")
        check("ru-patch.jar удалён", not (app / "ru-patch.jar").exists())
        check("строки перевода в cfg нет", "ru-patch.jar" not in cfg, cfg)
        check("JAR игры не изменён",
              hashlib.sha256(jar.read_bytes()).hexdigest() == jar_before)

        # --- отрицательные сценарии: неизменность игры ---
        negatives = [
            ("новая версия 2.3.0", dict(version="2.3.0"),
             EXIT_BAD_VER, ["2.3.0", "2.2.1"]),
            ("старая версия 2.2.0", dict(version="2.2.0"),
             EXIT_BAD_VER, ["2.2.0", "2.2.1"]),
            ("версия только в .jpackage.xml",
             dict(jar_name="SemiSim.jar", xml_version="2.3.0"),
             EXIT_BAD_VER, ["2.3.0", "2.2.1"]),
            ("неизвестная версия: SemiSim.jar без .jpackage.xml",
             dict(jar_name="SemiSim.jar", with_xml=False),
             EXIT_UNKNOWN_VER, ["2.2.1"]),
            ("несколько JAR игры",
             dict(version="2.2.1"),
             EXIT_UNKNOWN_VER, ["2.2.1"]),
        ]
        for idx, (title, kwargs, expect_code, needles) in enumerate(negatives):
            print(f"== отрицательный: {title} ==")
            g = make_game(work / "bad" / f"case{idx}", **kwargs)
            if title.startswith("несколько"):
                (g / "lib" / "app" / "SemiSim-2.1.0.jar").write_bytes(ORIGINAL_JAR)
            before = snapshot(g)
            res = run_setup(exe, [g])
            after = snapshot(g)
            check(f"{title}: код {expect_code}",
                  res.returncode == expect_code,
                  f"код {res.returncode}: {out(res)}")
            check(f"{title}: ни один файл не изменён", before == after,
                  f"до {sorted(before)}\nпосле {sorted(after)}")
            for needle in needles:
                check(f"{title}: сообщение содержит {needle}",
                      needle in out(res), out(res))

        # --- положительный: версия берётся из .jpackage.xml ---
        print("== положительный: SemiSim.jar + .jpackage.xml 2.2.1 ==")
        g = make_game(work / "games" / "xml_ok", jar_name="SemiSim.jar",
                      xml_version="2.2.1")
        res = run_setup(exe, [g])
        check("код 0", res.returncode == EXIT_OK, f"код {res.returncode}: {out(res)}")
        check("ru-patch.jar установлен",
              (g / "lib" / "app" / "ru-patch.jar").is_file())

        # --- отсутствие игры отличается от несовместимости ---
        print("== отрицательный: папка без игры ==")
        empty = work / "not_a_game"
        (empty / "lib" / "app").mkdir(parents=True)
        (empty / "lib" / "app" / "readme.txt").write_text("no game here")
        before = snapshot(empty)
        res = run_setup(exe, [empty])
        after = snapshot(empty)
        check("код отсутствия игры", res.returncode == EXIT_NO_GAME,
              f"код {res.returncode}: {out(res)}")
        check("сообщение: игра не найдена", "не найдена" in out(res).lower(), out(res))
        check("ни один файл не изменён", before == after)

        print("== отрицательный: автопоиск без игры ==")
        fake_home = work / "home"
        fake_home.mkdir()
        env = dict(os.environ, HOME=str(fake_home))
        res = subprocess.run([str(exe)], input="", capture_output=True, text=True,
                             timeout=30, cwd=str(work), env=env)
        check("код отсутствия игры", res.returncode == EXIT_NO_GAME,
              f"код {res.returncode}: {out(res)}")
        check("сообщение: игра не найдена", "не найдена" in out(res).lower(), out(res))

        # --- не наш файл не считается JAR игры ---
        print("== отрицательный: в lib/app только ru-patch.jar и .orig ==")
        g = work / "only_ru"
        app = g / "lib" / "app"
        app.mkdir(parents=True)
        (app / "SemiSim.cfg").write_text("app.classpath=$APPDIR/SemiSim.jar\n")
        (app / "ru-patch.jar").write_bytes(PATCH_BYTES)
        (app / "SemiSim-2.2.1.jar.orig").write_bytes(ORIGINAL_JAR)
        before = snapshot(g)
        res = run_setup(exe, [g])
        after = snapshot(g)
        check("код неизвестной версии, не отсутствия игры",
              res.returncode == EXIT_UNKNOWN_VER,
              f"код {res.returncode}: {out(res)}")
        check("ни один файл не изменён", before == after)

        # --- скрипт setup_ru.sh: те же проверки версии ---
        print("== setup_ru.sh: проверка версии ==")
        shell_root = work / "shell"
        (shell_root / "out").mkdir(parents=True)
        (shell_root / "help").mkdir()
        (shell_root / "out" / "SemiSim-2.2.1-ru.jar").write_bytes(PATCH_BYTES)
        (shell_root / "help" / "README.html").write_bytes(HELP_README)
        (shell_root / "help" / "examples.html").write_bytes(HELP_EXAMPLES)
        src_script = ROOT / "setup_ru.sh"
        shell_setup = shell_root / "setup_ru.sh"
        shell_setup.write_bytes(src_script.read_bytes())
        # без графического диалога: zenity "подтверждает" вопрос
        bin_dir = work / "bin"
        bin_dir.mkdir()
        zenity = bin_dir / "zenity"
        zenity.write_text("#!/bin/sh\nexit 0\n")
        zenity.chmod(0o755)
        shell_env = dict(os.environ)
        shell_env["PATH"] = str(bin_dir) + os.pathsep + shell_env.get("PATH", "")

        def run_shell(args):
            return subprocess.run(
                ["bash", str(shell_setup)] + [str(a) for a in args],
                input="", capture_output=True, text=True, timeout=30,
                cwd=str(shell_root), env=shell_env,
            )

        neg_root = work / "shell_neg"
        for idx, (title, kwargs) in enumerate([
            ("новая версия 2.3.0", dict(version="2.3.0")),
            ("неизвестная версия", dict(jar_name="SemiSim.jar", with_xml=False)),
        ]):
            g = make_game(neg_root / f"c{idx}", **kwargs)
            before = snapshot(g)
            res = run_shell([g])
            after = snapshot(g)
            check(f"setup_ru.sh {title}: ошибка", res.returncode != 0,
                  f"код {res.returncode}: {out(res)}")
            check(f"setup_ru.sh {title}: файлы не изменены", before == after)
            check(f"setup_ru.sh {title}: сообщает 2.2.1", "2.2.1" in out(res), out(res))

        g = make_game(work / "shell_missing_parent" / "not_game", with_cfg=False,
                      with_xml=False, jar_name="notes.txt")
        before = snapshot(g)
        res = run_shell([g])
        after = snapshot(g)
        check("setup_ru.sh без игры: ошибка и файлы не изменены",
              res.returncode != 0 and before == after, out(res))
        check("setup_ru.sh без игры: сообщение про игру",
              "не папка игры" in out(res).lower(), out(res))

        g = make_game(work / "shell_ok", version="2.2.1")
        jar = g / "lib" / "app" / "SemiSim-2.2.1.jar"
        jar_before = hashlib.sha256(jar.read_bytes()).hexdigest()
        res = run_shell([g])
        app = g / "lib" / "app"
        check("setup_ru.sh 2.2.1: код 0", res.returncode == EXIT_OK,
              f"код {res.returncode}: {out(res)}")
        check("setup_ru.sh 2.2.1: оригинал сохранён в .orig",
              (app / "SemiSim-2.2.1.jar.orig").is_file()
              and hashlib.sha256((app / "SemiSim-2.2.1.jar.orig").read_bytes()).hexdigest()
              == jar_before and jar.read_bytes() == PATCH_BYTES)

    if failures:
        print(f"\nИТОГ: провалено проверок: {len(failures)}", file=sys.stderr)
        return 1
    print("\nИТОГ: проверка версии прошла все сценарии.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
