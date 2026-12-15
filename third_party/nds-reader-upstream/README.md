# NdsImageCreator

NdsImageCreator is a Nintendo DS-mode homebrew utility for creating a full-size `.nds` image from a Nintendo DS Game Card inserted in Slot-1.

This project is intended for personal archival use with cartridges you own. Do not distribute copyrighted game images.

## Features

- Runs as a DS-mode `.nds` homebrew application.
- Reads Slot-1 Game Card metadata and writes a full-size `.nds` file to the SD card.
- Uses DMA-backed 512-byte reads for the main data area.
- Reads and logs the 0x1000-byte cartridge header area.
- Writes a text log containing cartridge/header details.
- Uses large stdio buffers and chunked file writes to reduce SD/FAT overhead.

## Requirements

- devkitPro / devkitARM
- libnds
- libfat for NDS
- A console or launcher capable of running DS-mode homebrew with Slot-1 access.
- BIOS file ([BIOS] Nintendo DS ARM7 Boot ROM (World).bin)

For Nintendo 3DS via TWiLight Menu++, the following settings may be required:

- Slot-1 Launch Method: Direct
- SCFG access in Slot-1: On

## Building

Open devkitPro MSYS2 in the project directory and run:

```sh
make clean
make
```

The resulting `.nds` file is created in the project directory.

## Usage

1. Copy the built `.nds` file to your SD card.
2. Run it from your DS-mode homebrew launcher.
3. Insert the DS Game Card to dump.
4. Press `A` to start dumping.
5. Press `START` to exit.

The output file is written to the SD card root using the cartridge title and game code, for example:

```text
TITLE_CODE.nds
TITLE_CODE.txt
```

The `.txt` file is the debug/header log.

## Notes and limitations

- The tool is focused on DS Game Cards in Slot-1.
- Output size is based on the cartridge header's device capacity field.
- 3DS-native cartridges are not supported by this DS-mode program.
- If repeated dumps are performed without rebooting, reinsert the cartridge before pressing `A` again if the Slot-1 bus appears to stay in a previous state.

## Source references

The register names and protocol behavior used by this project were checked against public hardware documentation, primarily GBATEK, and against devkitPro/libnds public headers for build-time compatibility.

## License

This project is licensed under the Apache License, Version 2.0. See `LICENSE`.
