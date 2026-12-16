#!/usr/bin/env python3
"""Put Sheila's firmware on the board, with the details of your own backend.

  python flash.py path/to/sheila-backend/outputs.json
  python flash.py --log                 show what the board is doing
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIELDS = ("Region", "UserPoolId", "DeviceClientId", "WebSocketUrl")
ESPRESSIF_USB = 0x303A


def find_port():
    from serial.tools import list_ports
    ports = [p.device for p in list_ports.comports() if p.vid == ESPRESSIF_USB]
    if len(ports) != 1:
        sys.exit("Couldn't find the board. Check that the USB cable carries data, or put the board in download mode:"
                 "\nhold BOOT, press and release RESET, then release BOOT." if not ports else
                 f"Found several boards. Pick one with --port: {', '.join(ports)}")
    return ports[0]


def backend_image(path):
    try:
        outputs = json.loads(Path(path).read_text())["SheilaBackend"]
        details = {name: outputs[name] for name in FIELDS}
    except (OSError, ValueError, KeyError) as error:
        sys.exit(f"Couldn't read the backend details from {path}: {error!r}")
    # None of these are secret. The pool ID and client ID only name your backend.
    data = json.dumps(details).encode()
    if len(data) > 4095:
        sys.exit("The backend details are too long.")
    return data.ljust(4096, b"\0")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("outputs", nargs="?", help="outputs.json from the backend deployment")
    parser.add_argument("--port", help="for example /dev/cu.usbmodem101")
    parser.add_argument("--app", default=HERE / "prebuilt", type=Path, help="folder with the .bin files")
    parser.add_argument("--yes", action="store_true", help="skip the question about the security key")
    parser.add_argument("--log", action="store_true", help="show the board's log (Ctrl+] to stop)")
    args = parser.parse_args()
    if not args.outputs and not args.log:
        parser.error("give the path to outputs.json, or --log")

    if args.outputs:
        image = backend_image(args.outputs)
        if not args.yes:
            print("On its first start, the firmware makes a security key inside the chip to encrypt your Wi-Fi"
                  "\npassword and sign-in. This permanently uses one of the chip's six key slots (slot 0)."
                  "\nYou can still put any other firmware on the board afterwards.\n")
            if input("Type yes to go ahead: ").strip().lower() != "yes":
                sys.exit("Stopped. The board wasn't changed.")
        port = args.port or find_port()
        with tempfile.TemporaryDirectory() as folder:
            backend = Path(folder) / "backend.bin"
            backend.write_bytes(image)
            result = subprocess.run([
                sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", port, "--baud", "460800",
                "write-flash", "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "16MB",
                "0x0", str(args.app / "bootloader.bin"), "0x8000", str(args.app / "partition-table.bin"),
                "0x10000", str(backend), "0x20000", str(args.app / "sheila.bin")])
        if result.returncode:
            sys.exit("\nThat didn't work. Put the board in download mode and try again:"
                     "\nhold BOOT, press and release RESET, then release BOOT.")
        print("\nDone. If the screen stays dark, press RESET.")
    if args.log:
        port = args.port or find_port()
        subprocess.run([sys.executable, "-m", "serial.tools.miniterm", "--raw", port, "115200"])


if __name__ == "__main__":
    main()
