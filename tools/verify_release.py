"""Validate the exact set of DevLink release assets and write SHA256SUMS."""
import hashlib
from pathlib import Path
import struct
import sys
import zipfile


def require(condition, reason):
    if not condition:
        raise SystemExit(reason)


def verify(directory, version):
    names = ['devlink-ps1.rom', 'devlink-ps1.exe', 'devlink.irx', 'devlink-loader.elf',
             'devlink-python.zip', 'PS1-LICENSES.txt', 'PS2SDK-LICENSE.txt']
    files = {name: (directory / name).read_bytes() for name in names}
    require(all(files.values()), 'Empty release asset')
    require({p.name for p in directory.iterdir()} - {'SHA256SUMS'} == set(names),
            'Unexpected files in release directory')
    rom = files['devlink-ps1.rom']
    exe = files['devlink-ps1.exe']
    require(len(rom) == 131072 and struct.unpack_from('<I', rom, 0x80)[0] == 0x1f000100,
            'Invalid cartridge size or vector')
    require(exe.startswith(b'PS-X EXE') and len(exe) % 2048 == 0
            and struct.unpack_from('<I', exe, 0x1c)[0] == len(exe) - 2048,
            'Invalid PS-X EXE')
    for name, kind in [('devlink.irx', 0xff80), ('devlink-loader.elf', 2)]:
        image = files[name]
        require(image.startswith(b'\x7fELF\x01\x01\x01') and
                struct.unpack_from('<HH', image, 16) == (kind, 8), f'Invalid MIPS image: {name}')
    require(files['devlink.irx'] in files['devlink-loader.elf'], 'Embedded IRX differs from standalone IRX')
    for name in ('devlink-ps1.rom', 'devlink-ps1.exe', 'devlink-loader.elf'):
        require(version.encode() in files[name], f'Missing {version} in {name}')
    with zipfile.ZipFile(directory / 'devlink-python.zip') as archive:
        require(archive.testzip() is None, 'Corrupt host ZIP')
        for script in ('devlink_cli.py', 'devlink_daemon.py', 'devlink_mcp.py'):
            archive.getinfo('devlink-python/' + script)
    (directory / 'SHA256SUMS').write_text(''.join(
        f'{hashlib.sha256(files[name]).hexdigest()}  {name}\n' for name in sorted(files)),
        encoding='ascii')


if __name__ == '__main__':
    verify(Path(sys.argv[1]), sys.argv[2])
