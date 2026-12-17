"""Refuses every target that could write to the reader over USB.

The default upload also writes a bootloader and CrossPoint's partition table, which does not match the X4 Pro's
factory table. Pocket OS is installed from the SD card, from inside CrossPoint."""
import sys

Import("env")  # noqa: F821

BLOCKED = {"upload", "uploadfs", "uploadfsota", "program", "erase", "erase_upload", "bootloader"}
hit = BLOCKED & {str(t) for t in COMMAND_LINE_TARGETS}  # noqa: F821
if hit:
    sys.stderr.write("\nBLOCKED: '%s' can overwrite the bootloader or partition table on the X4 Pro.\n"
                     "Install Pocket OS from the SD card instead. See docs/RECOVERY.md.\n\n" % ", ".join(sorted(hit)))
    env.Exit(1)  # noqa: F821
env.Replace(UPLOADCMD="echo BLOCKED: install from the SD card; exit 1", UPLOADER="false")  # noqa: F821
