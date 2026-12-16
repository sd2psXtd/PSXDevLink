PSX DevLink connects a computer to a PS1 or PS2 through an adapter running DevLink firmware. Use [SD2PSX 2.0.0-rc2](https://github.com/sd2psXtd/firmware/releases/tag/2.0.0-rc2) and select the console bus in Boot Mode, then choose USB Mode → DevLink.

| Download | Use |
| --- | --- |
| `devlink-ps1.rom` | 128 KiB mid-boot ROM for compatible PS1 expansion cartridges |
| `devlink-ps1.exe` | Standalone PS-X EXE loader for PS1 |
| `devlink-loader.elf` | PS2 EE loader with the IOP module embedded |
| `devlink.irx` | Standalone PS2 IOP module for integration into other programs |
| `devlink-python.zip` | Python CLI, daemon, MCP server, simulator and setup instructions |
| `SHA256SUMS` | Checksums for the downloads, including the PS1 and PS2 license notices |

Extract the ZIP, enter `devlink-python` and try `python3 devlink_cli.py --sim ping hello`. For hardware, install `python3 -m pip install -r requirements-serial.txt`, start the console loader and run `python3 devlink_cli.py info`.

This prerelease adds session-bound transfers, a fresh connection check before state changes, and acknowledgement handling for PS2 ELF launch and reset. The PS2 module holds the SIO2 lock across each complete exchange. A receipt confirms acceptance, not successful program startup. Hardware validation of this build is pending.
