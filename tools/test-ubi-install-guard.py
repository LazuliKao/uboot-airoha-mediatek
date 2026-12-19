#!/usr/bin/env python3
"""Exercise the install guard in a sandbox U-Boot with sandbox NAND.

The test DT must supply a blank sandbox nand0 that supports whole-page writes.
All commands run in one sandbox process against its temporary NAND backing file.
"""

import argparse
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("uboot", help="sandbox U-Boot executable")
    parser.add_argument("dtb", help="sandbox test DTB with nand0")
    args = parser.parse_args()

    commands = []
    expected = []

    def check(name, command, success=True):
        expected.append(name)
        passed, failed = ("PASS", "FAIL") if success else ("FAIL", "PASS")
        commands.append(
            f"if {command}; then echo GUARD_{passed}_{name}; "
            f"else echo GUARD_{failed}_{name}; fi"
        )

    check("ATTACH", "ubi part nand0")
    check("FIT_CREATE", "ubi create fit 4000 dynamic")
    check("FIP_CREATE", "ubi create fip 4000 dynamic")
    check("FIT_PRESENT", "ubi check fit")
    check("ENV_SETUP", "setenv ubi_prepare_rootfs 'if ubi check rootfs_data; then "
          "else if env exists rootfs_data_max; then ubi create rootfs_data "
          "$rootfs_data_max dynamic || ubi create rootfs_data - dynamic; "
          "else ubi create rootfs_data - dynamic; fi; fi'")
    check("OVERLAY_INITIAL", "ubi create rootfs_data 4000 dynamic")
    check("OVERLAY_STAGING", "ubi create overlay-ready 4000 dynamic")
    check("MARKER", "ubi rename rootfs_data oem-install")
    check("REATTACH", "ubi part nand0")
    check("MARKER_SURVIVES", "ubi check oem-install")
    check("BLOCK_FIT_READ", "ubi read 200000 fit 200", False)
    check("BLOCK_FIT_REMOVE", "ubi remove fit", False)
    check("BLOCK_FIP_REMOVE", "ubi remove fip", False)
    check("BLOCK_FIT_WRITE", "ubi write 100000 fit 200", False)
    check("BLOCK_OVERLAY_CREATE", "ubi create rootfs_data 4000 dynamic", False)
    check("BLOCK_FIT_RENAME_FROM", "ubi rename fit fit-saved", False)
    check("BLOCK_FIT_RENAME_TO", "ubi rename overlay-ready fit", False)
    check("BLOCK_OVERLAY_RENAME_TO", "ubi rename overlay-ready rootfs_data", False)
    check("BLOCK_SAVED_ENV", "run ubi_prepare_rootfs", False)
    check("SET_LIMIT", "setenv rootfs_data_max 4000")
    check("BLOCK_SAVED_ENV_FALLBACK", "run ubi_prepare_rootfs", False)
    # Reconstruct the post-Linux-install state without bypassing the guard:
    # clear the first test marker, prepare both volumes, then install a marker.
    check("CLEAR_FIRST_MARKER", "ubi remove oem-install")
    check("OVERLAY_READY", "ubi rename overlay-ready rootfs_data")
    check("SECOND_MARKER_SOURCE", "ubi create marker-source 4000 dynamic")
    check("SECOND_MARKER", "ubi rename marker-source oem-install")
    check("BLOCK_OVERLAY_RENAME_FROM", "ubi rename rootfs_data overlay-saved", False)
    check("BLOCK_READY_READ", "ubi read 200000 fit 200", False)
    check("BLOCK_OVERLAY_REMOVE", "ubi remove rootfs_data", False)
    check("OTHER_VOLUME_CREATE", "ubi create oem-data 4000 dynamic")
    check("REMOVE_MARKER", "ubi remove oem-install")
    check("POST_FIT_PRESENT", "ubi check fit")
    check("POST_OVERLAY_PRESENT", "ubi check rootfs_data")
    check("POST_OVERLAY_REMOVE", "ubi remove rootfs_data")
    check("POST_OVERLAY_CREATE", "ubi create rootfs_data 4000 dynamic")

    result = subprocess.run(
        [args.uboot, "-d", args.dtb, "-c", "; ".join(commands)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=180,
    )
    failures = [name for name in expected if f"GUARD_PASS_{name}" not in result.stdout]
    guard_messages = result.stdout.count("UBI: incomplete OEM installation; refusing operation on ")
    if result.returncode or failures or "GUARD_FAIL_" in result.stdout or guard_messages != 14:
        print(result.stdout)
        print(f"Guard test failed: exit={result.returncode}, missing={failures}, "
              f"guard messages={guard_messages}", file=sys.stderr)
        return 1
    for name in expected:
        print(f"GUARD_PASS_{name}")
    print("UBI_INSTALL_GUARD_SANDBOX_PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
