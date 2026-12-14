# SPDX-FileCopyrightText: Copyright The Zephyr Project Contributors
# SPDX-License-Identifier: Apache-2.0

"""Run production Tester/ATT observation code with bounded host transport substitutes."""

import argparse
import hashlib
import json
import shlex
import subprocess
import sys
from pathlib import Path


def extract(source: str, start: str, end: str = "\n}") -> str:
    """Return a complete verbatim declaration/function for compilation, not assertions."""
    begin = source.index(start)
    finish = source.index(end, begin) + len(end)
    return source[begin:finish]


def extract_helpers(build: Path) -> None:
    """Compile real private types, queue/send functions and fault identity/status readers."""
    root = Path(__file__).resolve().parents[4]
    btp = (root / "tests/bluetooth/tester/src/btp.c").read_text(encoding="utf-8")
    registry = [
        extract(btp, "static struct {\n\tconst struct btp_handler *handlers;", "\n} vendor_handler;"),
        extract(btp, "void tester_register_vendor_command_handlers("),
        extract(btp, "static const struct btp_handler *find_handler("),
        extract(btp, "static const struct btp_handler *find_btp_handler("),
        extract(btp, "uint16_t tester_supported_commands("),
    ]
    (build / "production_btp.inc").write_text("\n\n".join(registry) + "\n", encoding="utf-8")
    att = (root / "subsys/bluetooth/host/att.c").read_text(encoding="utf-8")
    gatt = (root / "subsys/bluetooth/host/gatt.c").read_text(encoding="utf-8")
    fault = (root / "subsys/bluetooth/host/att_fault.inc").read_text(encoding="utf-8")
    types = [
        extract(att, "typedef enum __packed {", "\n} att_type_t;"),
        extract(att, "enum {\n\tATT_CONNECTED,", "\n};"),
        extract(att, "struct bt_att_tx_meta_data {", "\n};"),
        extract(att, "struct bt_att_chan {", "\n};"),
        extract(att, "struct bt_att {", "\n};"),
        extract(fault, "struct fault_slot {", "\n};"),
        extract(fault, "enum fault_phase {", "\n};"),
    ]
    (build / "production_types.h").write_text("\n\n".join(types) + "\n", encoding="utf-8")
    functions = [
        extract(att, "static bool att_chan_is_br("),
        extract(att, "static struct bt_l2cap_chan *att_chan_get_l2cap("),
        extract(att, "static uint16_t att_chan_get_tx_cid("),
        extract(att, "static uint16_t att_chan_get_tx_mtu("),
        extract(att, "static bool bt_att_is_enhanced("),
        extract(att, "static bool att_chan_can_carry("),
        extract(att, "static att_type_t att_op_get_type(uint8_t op)\n{"),
        extract(att, "static bool att_chan_matches_chan_opt("),
        extract(att, "static int chan_send("),
        extract(att, "static struct net_buf *get_first_buf_matching_chan("),
        extract(
            att, "static int bt_att_chan_send(struct bt_att_chan *chan, struct net_buf *buf)\n{"
        ),
        extract(att, "static int process_queue("),
        extract(att, "static void att_send_process("),
        extract(att, "int bt_att_send("),
        extract(att, "void bt_att_set_tx_meta_data("),
        extract(att, "void bt_att_increment_tx_meta_data_attr_count("),
        extract(att, "bool bt_att_tx_meta_data_match("),
    ]
    (build / "production_att.inc").write_text("\n\n".join(functions) + "\n", encoding="utf-8")
    functions = [
        extract(gatt, "struct gatt_chrc {", "\n} __packed;"),
        extract(gatt, "ssize_t bt_gatt_attr_read("),
        extract(gatt, "static bool gatt_conn_is_peer("),
        extract(gatt, "static struct bt_gatt_ccc_cfg *find_ccc_cfg("),
        extract(gatt, "ssize_t bt_gatt_attr_read_ccc("),
        extract(gatt, "bool bt_gatt_is_subscribed("),
        "#if defined(CONFIG_BT_GATT_NOTIFY_MULTIPLE)",
        extract(gatt, "static struct net_buf *nfy_mult[CONFIG_BT_MAX_CONN]", ";"),
        extract(gatt, "static int gatt_notify_mult_send("),
        extract(gatt, "static void notify_mult_process("),
        extract(gatt, "K_WORK_DELAYABLE_DEFINE(nfy_mult_work,", ";"),
        extract(gatt, "static int gatt_notify_flush("),
        extract(gatt, "static void cleanup_notify("),
        extract(gatt, "static void gatt_add_nfy_to_buf("),
        "#if CONFIG_BT_GATT_NOTIFY_MULTIPLE_FLUSH_MS != 0",
        extract(gatt, "static int gatt_notify_mult("),
        "#endif\n#endif",
        extract(gatt, "bool bt_gatt_test_notify_batching("),
        extract(gatt, "static int gatt_notify("),
    ]
    (build / "production_gatt.inc").write_text("\n\n".join(functions) + "\n", encoding="utf-8")
    functions = [
        extract(fault, "bool bt_att_fault_identity_get("),
        extract(fault, "static uint8_t fault_evidence_pending("),
        extract(fault, "static uint32_t fault_remaining("),
        extract(fault, "static void fault_encode_status("),
    ]
    (build / "production_fault.inc").write_text("\n\n".join(functions) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--extract-only", action="store_true")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument(
        "--wire-fixture",
        type=Path,
        help="export deterministic C handler payloads and source hashes after regression passes",
    )
    args = parser.parse_args()
    if args.extract_only and args.wire_fixture is not None:
        parser.error("--wire-fixture cannot be combined with --extract-only")
    build = args.build_dir.resolve()
    extract_helpers(build)
    if args.extract_only:
        return 0
    test = Path(__file__).resolve().with_name("main.c")
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    entry = next(item for item in commands if Path(item["file"]).resolve() == test)
    command = shlex.split(entry["command"])
    command = command[: command.index("-o")]
    command += ["-DNOTIFY_STANDALONE", "-O1", "-ffunction-sections", "-fdata-sections"]
    command += ["-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"]
    if args.sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    root = test.parents[4]
    binary = build / "notification-observation-regression"
    command += [
        str(test),
        str(root / "lib/net_buf/buf_simple.c"),
        str(root / "subsys/bluetooth/common/addr.c"),
        str(root / "subsys/bluetooth/host/uuid.c"),
        "-o",
        str(binary),
    ]
    print(shlex.join(command), flush=True)
    subprocess.run(command, check=True, cwd=build)
    result = subprocess.run([str(binary)], check=False, cwd=build, timeout=30)
    if result.returncode != 0 or args.wire_fixture is None:
        return result.returncode
    capture = subprocess.run(
        [str(binary), "--wire-fixture"],
        check=True,
        cwd=build,
        timeout=30,
        stdout=subprocess.PIPE,
        text=True,
    )
    sources = (
        "tests/bluetooth/tester/notification_observation/main.c",
        "tests/bluetooth/tester/notification_observation/run.py",
        "tests/bluetooth/tester/notification_observation/prj.conf",
        "tests/bluetooth/tester/src/btp.c",
        "tests/bluetooth/tester/src/btp_gatt.c",
        "tests/bluetooth/tester/src/btp_fixture_attestation.c",
        "tests/bluetooth/tester/src/notify_observation.inc",
        "tests/bluetooth/tester/src/btp/btp_notify_observation.h",
        "subsys/bluetooth/host/att.c",
        "subsys/bluetooth/host/gatt.c",
        "subsys/bluetooth/host/att_fault.inc",
        "subsys/bluetooth/host/att_notify_observer.h",
        "subsys/bluetooth/host/att_notify_observer.inc",
    )
    document = {
        "schema": "zephyr-notification-observation-crossing-v1",
        "producer": "notification_observation/main.c --wire-fixture",
        "scope": "production C handlers; substituted kernel/transport; no RF",
        "sources_sha256": {
            name: hashlib.sha256((root / name).read_bytes()).hexdigest() for name in sources
        },
        "samples": [json.loads(line) for line in capture.stdout.splitlines()],
    }
    args.wire_fixture.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
    print(f"wire fixture: {len(document['samples'])} samples -> {args.wire_fixture}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
