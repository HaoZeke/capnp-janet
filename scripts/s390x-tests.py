"""Run every Meson case except the two executed by the s390x kernel."""

import json
import subprocess
import sys
from pathlib import Path


def user_cases(build: Path) -> list[str]:
    fixtures = Path(__file__).resolve().parents[1] / "test/fixtures/schema-parity"
    guest = {
        "clear_zero": [str(build / "test_clear_zero")],
        "schema_parity": [str(build / "test_schema_parity"), str(fixtures)],
    }
    guest_timeout = {"clear_zero": 30, "schema_parity": 120}
    inventory = build / "meson-info/intro-tests.json"
    cases = json.loads(inventory.read_text(encoding="utf-8"))
    names = [case["name"] for case in cases]
    if len(names) != len(set(names)) or not guest.keys() < set(names):
        raise ValueError("expected distinct Meson names and both kernel tests")
    for case in cases:
        name = case["name"]
        if name in guest and (
            case["cmd"] != guest[name]
            or case["timeout"] != guest_timeout[name]
            or case["protocol"] != "exitcode"
            or case["env"]
            or case["workdir"]
        ):
            raise ValueError(f"update the guest command to match {name}")
    selected = [name for name in names if name not in guest]
    print(f"{len(selected)} user + {len(guest)} kernel = {len(names)} tests", flush=True)
    return selected


if __name__ == "__main__":
    directory = Path(sys.argv[1]).resolve()
    # The C++ parity cases start the compiler once per input. Use the same
    # multiplier as the full-system tests for the cost of emulation.
    subprocess.run(
        [
            "meson",
            "test",
            "-C",
            directory,
            "--print-errorlogs",
            "--timeout-multiplier",
            "8",
            *user_cases(directory),
        ],
        check=True,
    )
