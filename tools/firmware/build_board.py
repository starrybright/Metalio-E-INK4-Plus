#!/usr/bin/env python3
"""Build one profile or all registered boards in isolated directories."""

import argparse
import os
import re
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ALIASES = {"470": "metalio-e-ink4-plus", "397": "metalio-e-ink-4", "397-lite": "metalio-e-ink4-lite"}


def board_target(defaults):
    match = re.search(r'^CONFIG_IDF_TARGET="([a-z0-9]+)"$',
                      defaults.read_text(encoding="utf-8"), re.MULTILINE)
    if not match:
        raise ValueError("Board defaults must declare CONFIG_IDF_TARGET")
    return match.group(1)


def build_board(board, choices, idf, action, build_dir):
    taiwan = board.endswith("-tw")
    international = taiwan or board.endswith("-global")
    name = board[:-3] if taiwan else board.removesuffix("-global")
    directory = ALIASES.get(name, name)
    if not re.fullmatch(r"[a-z0-9][a-z0-9-]*", directory):
        raise ValueError("Invalid board directory name")
    selection = "CONFIG_BOARD_TYPE_" + directory.replace("-", "_").upper()
    if selection.removeprefix("CONFIG_") not in choices:
        raise ValueError("Board/product selection is not registered in Kconfig.projbuild")
    board_dir = ROOT / "main/boards" / directory
    target = board_target(board_dir / "sdkconfig.defaults")
    build = (build_dir or ROOT / "build" / board).resolve()
    defaults = [ROOT / "sdkconfig.defaults", board_dir / "sdkconfig.defaults"]
    build.mkdir(parents=True, exist_ok=True)
    marker = build / "board-profile.txt"
    if marker.exists() and marker.read_text(encoding="utf-8").strip() != board:
        raise ValueError("Build directory belongs to another board; choose a separate directory")
    config = build / "sdkconfig"
    if config.exists():
        lines = config.read_text(encoding="utf-8").splitlines()
        if selection + "=y" not in lines and selection + "_GLOBAL=y" not in lines:
            raise ValueError("Existing sdkconfig selects a different board or product variant")
    if not marker.exists():
        marker.write_text(board + "\n", encoding="utf-8")
    selected_defaults = build / "board-selection.defaults"
    selected_text = "".join("CONFIG_" + choice + "=y\n" if "CONFIG_" + choice == selection
                            else "# CONFIG_" + choice + " is not set\n" for choice in choices)
    selected_text += ("CONFIG_PRODUCT_GLOBAL=y\n# CONFIG_PRODUCT_DOMESTIC is not set\n" if international
                      else "CONFIG_PRODUCT_DOMESTIC=y\n# CONFIG_PRODUCT_GLOBAL is not set\n")
    selected_text += ("CONFIG_DEFAULT_LANGUAGE_ZH_TW=y\n" if taiwan
                      else "# CONFIG_DEFAULT_LANGUAGE_ZH_TW is not set\n")
    if not selected_defaults.exists() or selected_defaults.read_text(encoding="utf-8") != selected_text:
        selected_defaults.write_text(selected_text, encoding="utf-8")
    defaults.append(selected_defaults)
    command = [sys.executable, str(Path(idf) / "tools/idf.py"), "-B", str(build),
               "-D", "IDF_TARGET=" + target,
               "-D", "SDKCONFIG=" + str(config),
               "-D", "SDKCONFIG_DEFAULTS=" + ";".join(str(p) for p in defaults), action]
    return subprocess.call(command, cwd=ROOT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", nargs="?", default="all",
                        help="all (default), 470, 397, 397-lite, or a board directory; append -global for Global, -tw for Taiwan (Global with zh-TW default)")
    parser.add_argument("action", choices=["build", "reconfigure", "menuconfig"], nargs="?", default="build")
    parser.add_argument("--build-dir", type=Path)
    args = parser.parse_args()
    idf = os.environ.get("IDF_PATH")
    if not idf or not (Path(idf) / "tools/idf.py").is_file():
        parser.error("Activate ESP-IDF 6.1 before running this command")
    choices = re.findall(r"^\s*config (BOARD_TYPE_\w+)",
                         (ROOT / "main/Kconfig.projbuild").read_text(encoding="utf-8"), re.MULTILINE)
    choices = [choice for choice in choices if not choice.endswith("_GLOBAL")]
    if not choices:
        parser.error("No boards registered in Kconfig.projbuild")
    profiles = [args.board]
    if args.board == "all":
        if args.action != "build" or args.build_dir:
            parser.error("Select a single board for menuconfig, reconfigure or --build-dir")
        aliases = {directory: name for name, directory in ALIASES.items()}
        directories = [choice.removeprefix("BOARD_TYPE_").lower().replace("_", "-") for choice in choices]
        boards = sorted(aliases.get(directory, directory) for directory in directories)
        profiles = [profile for board in boards for profile in (board, board + "-global")]

    failed = []
    for profile in profiles:
        print(f"\n=== {profile} ===", flush=True)
        try:
            result = build_board(profile, choices, idf, args.action, args.build_dir)
        except (OSError, ValueError) as error:
            print(f"{profile}: {error}", file=sys.stderr)
            result = 1
        if args.board != "all":
            return result
        if result:
            failed.append(profile)
    print(f"\nBuilt {len(profiles) - len(failed)}/{len(profiles)} profiles")
    if failed:
        print("Failed: " + ", ".join(failed), file=sys.stderr)
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
