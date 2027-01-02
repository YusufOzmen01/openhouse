"""Exercise the two capture commands against fake HID devices and a full output file."""
import gzip
from pathlib import Path
import resource
import signal
import subprocess
import sys
import tempfile


def limit():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (1, 1))


with tempfile.TemporaryDirectory() as directory:
    output = Path(directory) / "out.lhraw"
    for command in (["capture"], ["haptics", "TEST", "--pulses", "1", "--duration", "0", "--capture"]):
        args = [sys.argv[1], *command]
        duration = ["0.03"] if command[0] == "capture" else []
        result = subprocess.run([*args, "", *duration], stderr=subprocess.PIPE, text=True)
        if result.returncode != 2 or (command[0] == "haptics" and "missing value for --capture" not in result.stderr):
            raise AssertionError(result)
        subprocess.run([*args, output, *duration], check=True)
        if gzip.decompress(output.read_bytes()) != b"LHRAW001":
            raise AssertionError(f"unexpected capture from {command}")
        result = subprocess.run([*args, output, *duration], preexec_fn=limit, stderr=subprocess.PIPE, text=True)
        if result.returncode != 1 or str(output) not in result.stderr or output.stat().st_size != 1:
            raise AssertionError(result)
