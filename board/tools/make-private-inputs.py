#!/usr/bin/env python3
"""Generate the private kernel inputs (vendor firmware turned into headers / images) from files you supply.

Run from an assembled workspace (scripts/assemble.sh). Every input is checked against the SHA-256 in
proprietary-files.txt of the repository; nothing here is downloaded and nothing produced may be committed.

  python3 native/meizu21/tools/make-private-inputs.py            # write the inputs into the workspace
  python3 native/meizu21/tools/make-private-inputs.py --check DIR # compare the byte arrays with another tree's headers
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

WS = Path(__file__).resolve().parents[3]
BOARD = WS / 'native/meizu21'
KDIR = WS / 'native/xnu-meizu21/iokit/Kernel'
VF = WS / 'inputs/stock-flyme-12.6.0.0A/vendor-firmware'
AMP = WS / 'inputs/vendor-amp'
BT = WS / 'inputs/bt-firmware'
WIFI = WS / 'inputs/wifi-fw/ath12k'

PINS = {
    VF / 'gmu_gen70900.bin': '9685f62c42543befcaee68d25355e16bf55cdb0d573bddcc9f6633f59eec3f72',
    VF / 'gen70900_sqe.fw': 'f756bafe5f69a87161c7c53385386374a791861a574c244e845baba677993842',
    VF / 'gen70900_aqe.fw': '25237c161d727b8ea92b4beb837a31651b44ea78bfc34d95672af8f346a45825',
    VF / 'gen70900_zap.mbn': '708678531be893356bec70c7a75ccd4a85215378ecd7017564a16b3a325fab52',
    VF / 'haptic_config.bin': '7cc9d827002e25d77fc111e499a8cfaf24ac25c7ab94c59e0cddd537eaf855f8',
    VF / '100_Haptic.bin': 'a24a71ca7976194427fdf9aa81896072cea9461be1f52c8ca34c79296133df72',
    VF / '101_Haptic.bin': '02e64290c9c7ad7194f28044191219d17072f7ec22201489932461d273174937',
    AMP / 'm2461-cs35l43-dsp1-spk-prot.wmfw': 'bcddaf83e276b49815eeed283e8aacdd30a819447122a27d118445c5c97d21e7',
    AMP / 'SPK-m2461-cs35l43-dsp1-spk-prot.bin': '8b65642332075f2c582f000f0b9051ac08543f606def5633381728b79982893d',
    AMP / 'RCV-m2461-cs35l43-dsp1-spk-prot.bin': 'ffd4fee1842dcbb4580e8236a8df6836496a37ca89b4eb73dbaf663bd3972411',
    AMP / 'SPK-m2461-cs35l43-delta-music-spk-prot.bin': '13b0d6120e1c5c0250b90d34833808dc0af1b8f5d3bc792f50737643114a2597',
    AMP / 'RCV-m2461-cs35l43-delta-music-spk-prot.bin': 'c94b21d44358a5a19ca56ac7efc2140e598418741e4237d28059b18fc3220d8a',
    BT / 'hmtbtfw20.tlv': 'f1c00f4640a5c4e5dc36a2574d3d1d0afcfd1ab58a84f217dce4b1bb73cba981',
    BT / 'hmtnv20.bin': 'c26b340bbc8b617304610c774627ac4879194705eea7a7c7b13e3593903befd9',
    WIFI / 'amss.bin': '43aadfd3df887f27de74020273aee484bac6a31dd53068f91baf2a9b094d6a68',
    WIFI / 'm3.bin': '0e72f44df7defc269fe92dcea25d4d409046c04b77d41c510c52879b3dfc1055',
    WIFI / 'board-2.bin': '6a98237c743d864773a547e81e23f0c6dc721dcd7331926bee7381e2152e00fd',
    WIFI / 'bdf_ref.bin': '4e865a00e1331d6f5ebe8aa75cc5e56ea7ddd06bf6c44d0d72477284957b77de',
    WIFI / 'bdf255.bin': 'd4f92e9f11bc530d7287f346b96ad3f7e56e6ad6c12f2a0977b267a0ee274a6a',
    WIFI / 'regdb255.bin': 'ada3f31b2e57af3e7a9afd3eab7b26a8067a0132cbad3212e02bb3f1f218c459',
}

def c_array(decl, data, per_line=24):
    rows = [' ' + ','.join('0x%02x' % b for b in data[i:i + per_line]) + ',' for i in range(0, len(data), per_line)]
    return decl + ' = {\n' + '\n'.join(rows) + '\n};\n'

def arrays(path):
    text = Path(path).read_text(errors='replace')
    out = {}
    for m in re.finditer(r'(\w+)\s*\[\s*\d*\s*\]\s*=\s*\{([^}]*)\}', text):
        out[m.group(1)] = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{1,2})\b', m.group(2)))
    return out

OUTPUTS = [
    'meizu21-ufs-root/Meizu21GmuFirmwareImage.h', 'meizu21-ufs-root/Meizu21CpFirmwareImages.h',
    'meizu21-ufs-root/MeizuZapAssets.h', 'meizu21-ufs-root/MeizuHapticData.h',
    'meizu21-ufs-root/MeizuAmpFw.h', 'arm/MeizuBtFw.h',
]

def check(other):
    bad = 0
    for rel in OUTPUTS:
        a, b = arrays(KDIR / rel), arrays(Path(other) / rel)
        same = list(a.values()) == list(b.values())
        print(('same  ' if same else 'DIFF  ') + rel, [len(v) for v in a.values()])
        bad += not same
    img = KDIR / 'meizu21-ufs-root/battery/wifi-fw-boot.img'
    with tempfile.TemporaryDirectory() as t:
        for name, src in (('new', img), ('old', Path(other) / 'meizu21-ufs-root/battery/wifi-fw-boot.img')):
            subprocess.run(['mcopy', '-s', '-n', '-i', str(src), '::/ath12k', f'{t}/{name}'], check=True)
        for f in sorted(os.listdir(f'{t}/old')):
            same = Path(f'{t}/old/{f}').read_bytes() == Path(f'{t}/new/{f}').read_bytes()
            print(('same  ' if same else 'DIFF  ') + 'wifi-fw-boot.img:ath12k/' + f)
            bad += not same
    return bad

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--check', metavar='KERNEL_DIR', help='iokit/Kernel directory of a tree to compare with')
    a = ap.parse_args()
    if a.check:
        sys.exit(1 if check(a.check) else 0)
    missing = [str(p.relative_to(WS)) for p in PINS if not p.is_file()]
    if missing:
        sys.exit('missing inputs (see proprietary-files.txt):\n  ' + '\n  '.join(missing))
    for p, h in PINS.items():
        if hashlib.sha256(p.read_bytes()).hexdigest() != h:
            sys.exit(f'hash mismatch: {p.relative_to(WS)}')
    k = KDIR / 'meizu21-ufs-root'
    # GPU GMU / SQE / AQE microcode
    subprocess.run([sys.executable, str(BOARD / 'make-firmware-headers.py'), '--gmu', str(VF / 'gmu_gen70900.bin'),
                    '--sqe', str(VF / 'gen70900_sqe.fw'), '--aqe', str(VF / 'gen70900_aqe.fw'), '--output', str(k)], check=True)
    # GPU zap shader (signed, unchanged) and haptic waveforms
    (WS / 'evidence/native-gpu').mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, str(BOARD / 'prepare-zap-assets.py')], check=True)
    shutil.copy2(BOARD / 'components/MeizuZapAssets.h', k / 'MeizuZapAssets.h')
    subprocess.run([sys.executable, str(BOARD / 'gen-haptic-data.py')], check=True)
    # CS35L43 amplifier protection firmware and tunings (phone's own /vendor/firmware)
    amp = '// Amplifier protection firmware and tunings from the phone\'s own /vendor/firmware. Generated; do not edit or publish.\n#pragma once\n'
    for name, f in [('apFwWmfw', 'm2461-cs35l43-dsp1-spk-prot.wmfw'), ('apFwSpkBin', 'SPK-m2461-cs35l43-dsp1-spk-prot.bin'),
                    ('apFwRcvBin', 'RCV-m2461-cs35l43-dsp1-spk-prot.bin'), ('apFwSpkMusic', 'SPK-m2461-cs35l43-delta-music-spk-prot.bin'),
                    ('apFwRcvMusic', 'RCV-m2461-cs35l43-delta-music-spk-prot.bin')]:
        d = (AMP / f).read_bytes()
        amp += c_array(f'static const uint8_t {name}[{len(d)}]', d)
    (k / 'MeizuAmpFw.h').write_text(amp)
    # WCN7850 Bluetooth rampatch and NVM (linux-firmware qca/)
    bt = '/* WCN7850 Bluetooth firmware from linux-firmware qca/ (hmtbtfw20.tlv, hmtnv20.bin). Generated; do not publish here. */\n'
    for name, f in [('mz_bt_patch', 'hmtbtfw20.tlv'), ('mz_bt_nvm', 'hmtnv20.bin')]:
        d = (BT / f).read_bytes()
        bt += c_array(f'static const unsigned char {name}[]', d, 12) + f'static const unsigned int {name}_len = {len(d)};\n'
    (KDIR / 'arm/MeizuBtFw.h').write_text(bt)
    # WCN7850 Wi-Fi firmware as the 17 MiB FAT16 image the kernel carries (.incbin in Meizu21FirmwareUfs.inc)
    img = k / 'battery/wifi-fw-boot.img'
    img.unlink(missing_ok=True)
    subprocess.run(['mkfs.fat', '-F', '16', '-C', '-n', 'WIFIFW', '-S', '512', '-s', '8', str(img), str(34816 // 2)], check=True,
                   stdout=subprocess.DEVNULL)
    subprocess.run(['mmd', '-i', str(img), '::/ath12k'], check=True)
    for f in sorted(WIFI.iterdir()):
        subprocess.run(['mcopy', '-i', str(img), str(f), '::/ath12k/' + f.name], check=True)
    print('private inputs written; GpuZapAssets.h (legacy zap path) is not generated, see proprietary-files.txt')

if __name__ == '__main__':
    main()
