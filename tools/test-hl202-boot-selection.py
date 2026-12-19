#!/usr/bin/env python3
"""Run HL202 default boot selection in U-Boot sandbox, without booting Linux."""

import argparse
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("uboot")
    parser.add_argument("dtb", help="sandbox test DTB with nand0")
    args = parser.parse_args()

    env = Path(__file__).resolve().parents[1] / "defenvs/en7523_h3c_hl202-du-c_env"
    variables = dict(line.split("=", 1) for line in env.read_text().splitlines()
                     if line and not line.startswith("#"))
    variables["ubi_read_oem"] = variables["ubi_read_oem"].replace(
        "ubi part ubi", "ubi part nand0", 1)
    commands = [f"setenv {name} '{variables[name]}'" for name in
                ("hl202_boot_target", "ubi_read_oem", "boot_oem", "boot_ubi")]
    commands += [
        "setenv bootargs 'console=ttyS0 root=/test rootwait'",
        "setenv boot_production 'echo ACTION_OPENWRT; printenv bootargs'",
        "setenv boot_tftp_forever 'echo ACTION_RECOVERY'",
        "setenv boot_oem_image 'echo ACTION_OEM; if env exists bootargs; "
        "then echo ACTION_LEAK; fi; test 0 = 1'",
        "echo CASE_DEFAULT", "run boot_ubi",
        "echo CASE_UNKNOWN", "setenv hl202_boot_target invalid", "run boot_ubi",
        "echo CASE_NOT_READY", "setenv hl202_boot_target oem", "run boot_ubi",
        "echo CASE_MISSING_DATA", "ubi create oem-ready 4000 dynamic", "run boot_ubi",
        "echo CASE_MISSING_FIT", "ubi create oem-data 4000 dynamic", "run boot_ubi",
        "echo CASE_INSTALLING", "ubi create oem-install 4000 dynamic", "run boot_ubi",
        "echo CASE_BOOT_RETURNS", "setenv ubi_read_oem 'echo ACTION_OEM_READ'", "run boot_ubi",
        "echo CASE_DONE",
    ]
    result = subprocess.run([args.uboot, "-d", args.dtb, "-c", "; ".join(commands)],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, timeout=180, check=False)
    output = result.stdout
    cases = ("DEFAULT", "UNKNOWN", "NOT_READY", "MISSING_DATA", "MISSING_FIT",
             "INSTALLING", "BOOT_RETURNS")
    try:
        assert result.returncode == 0
        for case, next_case in zip(cases, (*cases[1:], "DONE")):
            section = output.split(f"CASE_{case}\n", 1)[1].split(f"CASE_{next_case}\n", 1)[0]
            actions = [line for line in section.splitlines() if line.startswith("ACTION_")]
            expected = ["ACTION_OPENWRT", "ACTION_RECOVERY"]
            if case == "BOOT_RETURNS":
                expected[:0] = ["ACTION_OEM_READ", "ACTION_OEM"]
            assert actions == expected, (case, actions)
            assert "bootargs=console=ttyS0 root=/test rootwait" in section, case
            assert ("OEM installation incomplete" in section) == (case == "INSTALLING"), case
            assert ("OEM boot unavailable" in section) == (case not in cases[:2]), case
        assert "CASE_DONE\n" in output
    except (AssertionError, IndexError) as error:
        print(output)
        print(f"Boot selection test failed: {error}")
        return 1
    print("HL202_BOOT_SELECTION_SANDBOX_PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
