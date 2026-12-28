# Adding a texture pack

WiiCompiled can replace the game's textures with sharper ones, using packs made for the Dolphin emulator. **This project includes no textures and
hosts no packs.** Get one from the people who made it, and follow their terms.

Make sure the picture itself is sharp first: `resolution_multiplier = 4.0` in `Config.toml` makes a bigger difference than any pack, and
without it most of a pack's detail is lost.

## On the console
Close the game first.

1. In the pack, find the `.png` or `.dds` images whose names start with `tex1_`. In a Dolphin pack they are inside a folder named after the
   game, such as `RMC`, `RMCE01` or `RMCP01`.
2. Over FTP, copy that folder into `/data/ps5mkwii/WiiCompiled/texture_replacements/`. Folders inside it are searched too.
3. In `/data/ps5mkwii/WiiCompiled/Config.toml`, add this line under `[video]`:
   ```toml
   texture_replacements = true
   ```
4. Start the game. The newest `console.log` in `/data/ps5mkwii/WiiCompiled/Logs/` says how many textures it found:
   `Loaded 2030 texture replacement registrations`.

To go back, set `texture_replacements = false`. The images can stay.

## Good to know
- **Textures appear a moment late** the first time: they load in the background while the game runs.
- **Matching goes by the texture's contents**, not by the disc's region. Pictures with text in them can differ between regions, and then keep
  the original.
- **PNG packs** usually have no smaller versions of each texture for distant surfaces, which can make far-off
  track shimmer. None was seen with the pack below. DDS packs can include them.
- **Leave `texture_dumps` off.** It is for people who make packs: it also saves every frame of the film clips, over a gigabyte a minute.

## What was tried
[Anton Retro's texture pack](https://www.antonretro.com/guides/mario-kart-wii-texture-pack/) (PNG, 460 MB), at `resolution_multiplier = 4.0` on a
base PS5 with the US disc: races stayed at about 60 fps, the picture was very clear, and no shimmer was seen. Its images were copied as one flat folder.

## On your computer
`scripts/game_rehearsal.sh` can use a pack too, and logs each texture as it is loaded:
```bash
PS5MKWII_GAME_DIR=disc/RMCE01 PS5MKWII_TEXTURES_DIR=/path/to/pack scripts/dock.sh scripts/game_rehearsal.sh 60
```
