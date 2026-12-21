# Dumping your Mario Kart Wii disc

You need **a Wii or a Wii U**. Ordinary PC DVD drives can't read Wii discs, and the few old drive models that
once could are unreliable. The standard tool is **CleanRip**, a homebrew app that runs on the Wii, or on a Wii U
in Wii mode (vWii).

## What you need
- A Wii or Wii U with the Homebrew Channel. The current guide is wii.hacks.guide (Wii) or wiiu.hacks.guide (Wii U).
- An SD card for the Homebrew Channel and CleanRip.
- A USB stick or drive for the dump, formatted **FAT32** (CleanRip's choice), with at least 5 GB free.
- The disc. Check its region on the disc label: `RVL-RMCP` (Europe/PAL), `RVL-RMCE` (USA), `RVL-RMCJ` (Japan).
  WiiCompiled accepts these three, and its own code is written against **PAL**. USA and Japan go through an address
  map, so a PAL disc is the safest choice. Korean discs (RMCK) are not supported.

## Steps
1. Put CleanRip in `apps/CleanRip/` on the SD card and launch it from the Homebrew Channel.
2. Choose USB as the destination. When it asks, let it download the **Redump DAT** so it can check your dump.
3. Insert the disc and choose **New device per chunk: No**, chunk size **Max** (on FAT32 that means 4 GB pieces).
4. Wait. A full single-layer Wii disc takes roughly 10 to 20 minutes.

## What you'll get
| File | What it is |
|---|---|
| `RMCP01.part0.iso`, `RMCP01.part1.iso` | The disc image, split into two pieces because FAT32 cannot hold files over 4 GB (the ID matches your region) |
| `RMCP01-dumpinfo.txt` | MD5, SHA-1 and CRC32 of the whole disc, plus whether it matched Redump |
| `RMCP01.bca` | A tiny file with the disc's burst cutting area. Not needed |

- **Whole size:** a single-layer Wii disc image is **4,699,979,776 bytes** (about 4.38 GiB) once joined.
- **Join the parts** on the Mac: `cat RMCP01.part0.iso RMCP01.part1.iso > RMCP01.iso`, then check
  `shasum -a 1 RMCP01.iso` against the SHA-1 in the dumpinfo file. The dumpinfo file should also say the dump
  matched Redump.
- **Optional, smaller:** Dolphin can convert the ISO to **RVZ** (lossless), which WiiCompiled also accepts. Keep the
  verified ISO as your master copy anyway.
- **Moving it to the Mac:** use a stick formatted **exFAT** (FAT32 can't hold the joined 4.38 GiB file), or copy
  the two parts and join them on the Mac.

## Where it goes
**In `disc/`, at the top of the main project folder** (not in a worktree, which gets deleted). Git ignores that folder and
every disc image type, so it stays on this Mac. If a file is forced past that, `tools/verify_clean.py` (run before every
commit) and the pre-push hook refuse disc images and extracted game files.

**Keep a second copy of the verified dump elsewhere** (the USB stick, or the machine that joined it). `git clean -x` deletes ignored files, `disc/` included.

The builder will take the image's path as an argument. The image stays encrypted on disk; WiiCompiled's setup (nodtool) extracts
`main.dol`, `StaticR.rel` and the game files from it when it runs.
