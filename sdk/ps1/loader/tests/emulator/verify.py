import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

parser = argparse.ArgumentParser(description="Exercise PS1 binaries in PCSX-Redux with a mocked SIO0 peer")
parser.add_argument("build", type=Path)
parser.add_argument("--emulator", type=Path, required=True)
parser.add_argument("--bios", type=Path, required=True)
parser.add_argument("--nm", default="llvm-nm")
parser.add_argument("--rom", action="store_true", help="boot the cartridge ROM instead of the EXE")
parser.add_argument("--variant", choices=("midboot", "preboot"), default="midboot",
                    help="cartridge variant (file names from the CMake build)")
parser.add_argument("--port", type=int, choices=(1, 2), default=1,
                    help="memory card port containing the mocked adapter")
parser.add_argument("--stack", type=lambda value: int(value, 0),
                    help="override the smoke EXE's initial stack for this test")
parser.add_argument("--adapt-bundled-openbios", action="store_true",
                    help="correct the known 2025 OpenBIOS guard in a temporary copy")
parser.add_argument("--timeout", type=int, default=30)
parser.add_argument("--scenario", choices=("devlink", "nohost", "bootexe", "shell"), default="devlink",
                    help="devlink: mocked adapter upload; bootexe: no adapter, smoke EXE as "
                         "BOOT.EXE on an emulated MMCE card in port 1; shell: no adapter and "
                         "no BOOT.EXE, the cartridge must resume the BIOS shell; nohost: adapter "
                         "without host must keep the loader waiting (no fallback)")
args = parser.parse_args()
build = args.build.resolve()


def symbol(file, name):
    lines = subprocess.check_output([args.nm, file], text=True).splitlines()
    return next(int(line.split()[0], 16) for line in lines if line.endswith(" " + name))


smoke = bytearray((build / "devlink-ps1-smoke.exe").read_bytes())
if args.stack is not None:
    struct.pack_into("<II", smoke, 0x30, args.stack, 0)
prefix = "devlink-ps1" if args.variant == "midboot" else "devlink-ps1-preboot"
monitor_name = "devlink-ps1-rom-monitor" if args.variant == "midboot" else "devlink-ps1-preboot-monitor"
launcher = build / (monitor_name + ".elf" if args.rom else "devlink-ps1.elf")
rom_elf = build / (prefix + "-rom.elf")
rom_file = build / (prefix + ".rom")
smoke_elf = build / "devlink-ps1-smoke.elf"
# Host messages: (command, kind, body); kind 0 = request, 2 = event. The
# upload streams UPLOAD_DATA events (219 file bytes each) like devlink.app.
REQUEST, EVENT, STEP = 0, 2, 219
data = [(0x100, REQUEST, struct.pack("<BII", 1, len(smoke), zlib.crc32(smoke)))]
data.extend((0x101, EVENT, struct.pack("<I", i) + smoke[i:i+STEP]) for i in range(0, len(smoke), STEP))
data += [(0x102, REQUEST, b""), (0x104, REQUEST, b"smoke\0")]
if args.scenario == "nohost":
    data = []
pre = "\nlocal messages = {\n"
for index, (command, kind, body) in enumerate(data, 1):
    raw = struct.pack("<HBBII", command, kind, 0, index, 1) + body
    pre += f"  {{ {command}, {kind}, unhex('{raw.hex()}') }},\n"
pre += "}\n"

root = Path(__file__).resolve().parent
lua = (root / "mock.lua").read_text()
lua = lua.replace("-- fixed input --", pre)
lua = lua.replace("EXCHANGE_ADDRESS", hex(symbol(launcher, "dl_ps1_sio0_exchange")))
lua = lua.replace("ADAPTER_SLOT", str(args.port - 1) if args.scenario in ("devlink", "nohost") else "-1")
lua = lua.replace("SCENARIO", json.dumps(args.scenario))
try:
    text_hook = symbol(launcher, "dl_text_emitted")
except StopIteration:
    text_hook = 0
lua = lua.replace("TEXT_HOOK_ADDRESS", hex(text_hook))
lua = lua.replace("DISPLAY_SMOKE_ADDRESS", hex(symbol(smoke_elf, "dl_display_init")))
lua = lua.replace("MARKER_ADDRESS", hex(symbol(smoke_elf, "devlink_smoke_seen")))
lua = lua.replace("SMOKE_ENTRY", hex(struct.unpack_from("<I", smoke, 0x10)[0]))
lua = lua.replace("SMOKE_STACK", hex(struct.unpack_from("<I", smoke, 0x30)[0]))
lua = lua.replace("TESTING_CARTRIDGE", "true" if args.rom else "false")
midboot = 0
if args.rom:
    try:
        midboot = symbol(rom_elf, "dl_cartridge_midboot")
    except StopIteration:
        pass
lua = lua.replace("MIDBOOT_ADDRESS", hex(midboot))
with tempfile.TemporaryDirectory(prefix="psx-devlink-") as directory:
    work = Path(directory)
    (work / "harness.lua").write_text(lua)
    metadata = {"SPU": {"Backend": "Null", "UseNullSync": True}}
    if args.rom:
        metadata["emulator"] = {"PIOConnected": True,
                                "EXP1Filepath": str(rom_file)}
    if args.scenario in ("bootexe", "shell"):
        if not args.rom:
            raise SystemExit("the fallback scenarios need --rom")
        card = work / "mmce1"
        card.mkdir()
        if args.scenario == "bootexe":
            (card / "BOOT.EXE").write_bytes(smoke)
        metadata["emulator"].update({"MMCE1Enabled": True, "MMCE1Root": str(card)})
    (work / "pcsx.json").write_text(json.dumps(metadata))
    bios = args.bios.resolve()
    if args.rom and args.adapt_bundled_openbios:
        data = bytearray(bios.read_bytes())
        guard = bytes.fromhex("c0 bf 02 3c 00 00 43 8c c0 bf 02 3c 10 00 62 14")
        if data[0x751c:0x752c] != guard:
            raise SystemExit("OpenBIOS does not match the known pre-boot test workaround")
        data[0x7528:0x752c] = bytes(4)
        bios = work / "openbios-preboot-test.bin"
        bios.write_bytes(data)
        print("Workaround for bundled OpenBIOS pre-boot detection guard", flush=True)
    launch = [str(args.emulator.resolve()), "-no-ui", "-interpreter", "-debugger", "-bios",
              str(bios), "-dofile", str(work / "harness.lua"),
              "-memcard1", str(work / "card1.mcd"), "-memcard2", str(work / "card2.mcd")]
    if not args.rom:
        launch += ["-loadexe", str(build / "devlink-ps1.exe")]
    env = dict(os.environ, HOME=directory, XDG_CONFIG_HOME=str(work / ".config"))
    launch += ["-run"]
    try:
        p = subprocess.run(launch, cwd=work, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, timeout=args.timeout)
    except subprocess.TimeoutExpired as error:
        print((error.stdout or b"").decode())
        if (work / "trace.log").exists():
            print((work / "trace.log").read_text()[-2500:])
        raise
    print(p.stdout)
    expected = {"shell": "DEV0_SHELL_RESUMED", "nohost": "DEVLINK_NOHOST_WAITING"}.get(
        args.scenario, "DEVLINK_SMOKE_EXECUTED")
    if p.returncode or expected not in p.stdout:
        raise SystemExit(f"PS1 {args.scenario} check failed")
    if args.rom and "DEV0_PREBOOT_ENTERED" not in p.stdout:
        raise SystemExit("DEV0 pre-boot entry was not observed")
    if midboot and "DEV0_MIDBOOT_ENTERED" not in p.stdout:
        raise SystemExit("DEV0 mid-boot entry was not observed")
