#!/usr/bin/env python3
"""Run the real HL202 UBI transaction on temporary sandbox NAND."""

import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("uboot")
    parser.add_argument("dtb")
    args = parser.parse_args()
    checks = []
    install = "hl202_install_test 200000 2000 210000 2000"

    def check(label, command, success=True):
        checks.append((label, command, success))

    check("ATTACH", "ubi part nand0")
    for name in ("fit", "fip", "factory"):
        check(name.upper(), f"ubi create {name} 4000 dynamic")
    check("FULL", "ubi create rootfs_data - dynamic")
    check("TOO_LARGE", "hl202_install_test 200000 380000 210000 2000", False)
    check("UNCHANGED", "ubi check rootfs_data")
    check("NO_MARKER", "ubi check oem-install", False)
    check("FILL_FIT", "mw.b 200000 2e 2000")
    check("FILL_SEED", "mw.b 210000 a7 2000")
    for stage in ("marker", "shrink", "fit", "overlay"):
        check(f"SET_{stage}", f"setenv hl202_test_stop {stage}")
        check(f"STOP_{stage}", install, False)
        check(f"REATTACH_{stage}", "ubi detach && ubi part nand0")
        check(f"MARKER_{stage}", "ubi check oem-install")
        check(f"GUARDED_{stage}", "ubi read 220000 fit 1", False)
    check("ALTER", "mw.b 200001 78 1")
    check("DIFFERENT_FIT_REJECTED", install, False)
    check("ORIGINAL", "mw.b 200001 2e 1")
    check("CLEAR_STOP", "setenv hl202_test_stop")
    check("COMMIT", install)
    check("REATTACH_FINAL", "ubi detach && ubi part nand0")
    for name in ("fit", "fip", "factory", "rootfs_data", "oem-ready", "oem-fit", "oem-data"):
        check(f"FINAL_{name}", f"ubi check {name}")
    for name in ("oem-install", "oem-fit.tmp", "oem-data.tmp", "oem-overlay.tmp"):
        check(f"NO_{name}", f"ubi check {name}", False)
    check("REPEAT_REFUSED", install, False)

    script = []
    for label, command, success in checks:
        yes, no = ("PASS", "FAIL") if success else ("FAIL", "PASS")
        script.append(f"if {command}; then echo HL202_{yes}_{label}; "
                      f"else echo HL202_{no}_{label}; fi")
    with tempfile.TemporaryDirectory() as temp:
        dtb = Path(temp) / "nand.dtb"
        shutil.copyfile(args.dtb, dtb)
        # Stock test.dtb injects ECC errors on every read, including blank PEBs.
        subprocess.run(["fdtput", "-t", "u", dtb, "/nand-controller/nand@0",
                        "sandbox,err-count", "0"], check=True)
        result = subprocess.run([args.uboot, "-d", dtb, "-c", "; ".join(script)],
                                cwd=temp, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=180)
    lines = set(result.stdout.splitlines())
    missing = [label for label, _, _ in checks if f"HL202_PASS_{label}" not in lines]
    for code, count in ((-4, 4), (-28, 1), (-74, 1), (-17, 1), (0, 1)):
        if result.stdout.count(f"HL202 install result: {code}\n") != count:
            missing.append(f"result {code} x{count}")
    if result.returncode or missing:
        print(result.stdout)
        raise SystemExit(f"HL202 sandbox transaction failed: {missing}")
    print("HL202_UBI_INSTALL_SANDBOX_PASS")


if __name__ == "__main__":
    main()
