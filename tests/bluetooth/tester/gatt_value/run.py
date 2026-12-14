# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Compile the tester GATT handlers with unit_testing headers on the host."""

import argparse
import json
import shlex
import subprocess
import sys
from pathlib import Path


def extract_helpers(output: Path) -> None:
    """Build the production UUID implementation and the required GATT read helpers."""
    zephyr = Path(__file__).resolve().parents[4]
    source = (zephyr / "subsys/bluetooth/host/gatt.c").read_text(encoding="utf-8")
    declarations = [
        ("struct gatt_chrc {", "\n} __packed;"),
        ("ssize_t bt_gatt_attr_read(", "\n}"),
        ("ssize_t bt_gatt_attr_read_service(", "\n}"),
        ("ssize_t bt_gatt_attr_read_chrc(", "\n}"),
        ("static bool gatt_conn_is_peer(", "\n}"),
        ("static struct bt_gatt_ccc_cfg *find_ccc_cfg(", "\n}"),
        ("ssize_t bt_gatt_attr_read_ccc(", "\n}"),
        ("ssize_t bt_gatt_attr_read_cep(", "\n}"),
    ]
    pieces = []
    for start, end in declarations:
        begin = source.index(start)
        finish = source.index(end, begin) + len(end)
        pieces.append(source[begin:finish])
    uuid_source = zephyr / "subsys/bluetooth/host/uuid.c"
    prefix = (
        "#include <zephyr/bluetooth/gatt.h>\n"
        "#include <zephyr/logging/log.h>\n"
        "#include <zephyr/sys/byteorder.h>\n"
        f'#include "{uuid_source}"\n'
        "bool bt_conn_is_peer_addr_le(const struct bt_conn *, uint8_t, const bt_addr_le_t *);\n"
        "LOG_MODULE_REGISTER(tester_gatt_read_helpers, 0);\n\n"
    )
    output.write_text(prefix + "\n\n".join(pieces) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--extract-only", action="store_true")
    parser.add_argument("--tester-source", type=Path)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    extract_helpers(build / "gatt_read_helpers.c")
    if args.extract_only:
        return 0

    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    test = Path(__file__).resolve().with_name("main.c")
    entry = next(item for item in commands if Path(item["file"]).resolve() == test)
    command = shlex.split(entry["command"])
    command = command[: command.index("-o")]
    # Only retained functions are linked; no kernel, transport, or BLE stack is started.
    command += ["-DGETTER_STANDALONE", "-O1", "-ffunction-sections", "-fdata-sections"]
    if sys.platform == "darwin":
        command += ["-Wl,-dead_strip"]
    else:
        command += ["-Wl,--gc-sections"]
    if args.tester_source is not None:
        command += [f'-DTESTER_GATT_SOURCE="{args.tester_source.resolve()}"']
    if args.sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    binary = build / "getter-regression"
    zephyr = test.parents[4]
    command += [
        str(test),
        str(build / "gatt_read_helpers.c"),
        str(zephyr / "lib/net_buf/buf_simple.c"),
        str(zephyr / "subsys/bluetooth/common/addr.c"),
        "-o",
        str(binary),
    ]
    print(shlex.join(command), flush=True)
    subprocess.run(command, check=True, cwd=build)
    return subprocess.run([str(binary)], cwd=build, check=False, timeout=30).returncode


if __name__ == "__main__":
    raise SystemExit(main())
