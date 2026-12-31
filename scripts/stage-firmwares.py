#!/usr/bin/env python3
"""Builds openhouse's firmware and puts it in a package's firmwares/ folder, where
openhouse-installer looks for it:

  firmwares/basestation/lhbs-<date>-<commit>.bin   1.0 base stations
  firmwares/dongle/<board>.zip                     one per Doorman dongle board (doorman/boards/<board>.json) and the
                                                   Index radio: board.json (the board and its firmware version), the
                                                   image its bootloader installs (install.uf2 / install.hex, image.bin
                                                   for the Index radio) and bank-a.bin / bank-b.bin, what a running
                                                   dongle updates itself with (doorman/tools/boards.py zip)
  firmwares/radio/doorman-radio-wm3.fw             every 2.0-era device (nRF52 radio)
  firmwares/radio/doorman-radio-neo.bin            VIVE Tracker 1.0 (nRF51 radio)
  firmwares/radio/valve-vr-radio-sync.bin          a synced NekoVR receiver's stock radio firmware (doorman/valve_radio),
                                                   what Restore puts back on its radios

usage: stage-firmwares.py PACKAGE_DIR      (needs arm-none-eabi-gcc with newlib)
With OPENHOUSE_FIRMWARES set to a firmwares/ folder already built (CI's firmware job, scripts/build-all.sh), that
folder is copied instead: every package then carries the same images. Set to "none", the package gets no firmware:
CI builds the packages alongside the firmware job and adds it afterwards (scripts/add-firmwares.py).
"""
import datetime
import shutil
import subprocess
import sys
from pathlib import Path

repo = Path(__file__).resolve().parent.parent
out = Path(sys.argv[1]).resolve() / 'firmwares'
shutil.rmtree(out, ignore_errors=True)
import os
prebuilt = os.environ.get('OPENHOUSE_FIRMWARES')
if prebuilt == 'none':
    print('No firmware staged (OPENHOUSE_FIRMWARES=none)')
    sys.exit(0)
if prebuilt:
    if not (Path(prebuilt) / 'dongle').is_dir():
        sys.exit(f'stage-firmwares: {prebuilt} isn\'t a firmwares folder')
    shutil.copytree(prebuilt, out)
    print(f'Staged firmware from {prebuilt} in {out}')
    sys.exit(0)
for sub in ('basestation', 'dongle', 'radio'):
    (out / sub).mkdir(parents=True)

def make(path, *args):
    # every image at once: each is one compiler run, its link (LTO) on one core
    subprocess.run(['make', '-s', f'-j{os.cpu_count() or 4}', '-C', str(repo / path), *args], check=True)

make('basestation_firmware')
image = repo / 'basestation_firmware/build/firmware.bin'
data = image.read_bytes()
if sum(int.from_bytes(data[i:i + 4], 'little') for i in range(0, 32, 4)) % 2**32:
    sys.exit('lhbs: bad vector checksum')
# The commit, from git, or (no checkout: the Nix flake) OPENHOUSE_BUILD_COMMIT.
import os
commit = os.environ.get('OPENHOUSE_BUILD_COMMIT', '').removesuffix('-dirty')
if not commit:
    try:
        commit = subprocess.check_output(['git', '-C', str(repo), 'rev-parse', '--short', 'HEAD'], text=True).strip()
    except (OSError, subprocess.CalledProcessError):
        commit = 'local'   # no checkout and no commit given (as the CMake version stamp says)
shutil.copy2(image, out / 'basestation' / f'lhbs-{datetime.date.today():%Y%m%d}-{commit}.bin')

# Test builds of only some firmware (quicker; never for a release):
#   OPENHOUSE_DONGLES="holyiot idx"   only these dongle boards (doorman/boards/<name>.json); "none" for no dongles
#   OPENHOUSE_RADIOS="htc idx"        only these device radios ("htc": doorman-radio-neo, "idx": doorman-radio-wm3)
dongles = os.environ.get('OPENHOUSE_DONGLES', '').replace(',', ' ').split()
radios = os.environ.get('OPENHOUSE_RADIOS', '').replace(',', ' ').split()
if (dongles or radios) and (os.environ.get('OPENHOUSE_RELEASE') or os.environ.get('OPENHOUSE_REQUIRE_SIGNING')):
    sys.exit('stage-firmwares: a release ships every firmware (unset OPENHOUSE_DONGLES / OPENHOUSE_RADIOS)')
if dongles or radios:
    print(f'stage-firmwares: TEST BUILD, only dongles {dongles or "all"}, radios {radios or "all"}', file=sys.stderr)

if dongles != ['none']:
    make('doorman/dongle-fw', *([f'DONGLES={" ".join(dongles)}'] if dongles else []))
# Every board's zip (a board file removed since can leave its old zip in build/zips: only current ones)
import json
for board in sorted((repo / 'doorman/boards').glob('*.json')):
    if json.loads(board.read_text()).get('kind') == 'check':
        continue
    if dongles and board.stem not in dongles:
        continue
    shutil.copy2(repo / f'doorman/dongle-fw/build/zips/{board.stem}.zip', out / 'dongle' / f'{board.stem}.zip')

if not radios or 'htc' in radios:
    make('doorman/radio-fw')
    shutil.copy2(repo / 'doorman/radio-fw/build/radio.bin', out / 'radio/doorman-radio-neo.bin')
if not radios or 'idx' in radios:
    make('doorman/radio-fw', 'TARGET=idx')
    shutil.copy2(repo / 'doorman/radio-fw/build-idx/radio_idx.fw', out / 'radio/doorman-radio-wm3.fw')
shutil.copy2(repo / 'doorman/valve_radio/valve_vr_radio_1619830293.bin', out / 'radio/valve-vr-radio-sync.bin')
# Signed when there's a key (the firmware above was built with its public key: scripts/ohsign.py header); a
# release build (OPENHOUSE_REQUIRE_SIGNING) never goes out unsigned.
if os.environ.get('OPENHOUSE_SIGNING_KEY', '').strip():
    subprocess.run([sys.executable, str(repo / 'scripts/ohsign.py'), 'sign-firmwares', str(out)], check=True)
elif os.environ.get('OPENHOUSE_REQUIRE_SIGNING'):
    sys.exit('stage-firmwares: a release build needs OPENHOUSE_SIGNING_KEY')
print(f'Staged firmware in {out}')
