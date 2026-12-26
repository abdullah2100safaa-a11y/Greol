# Jungle Chase 3D (v4)

An original infection-tag game for a jailbroken PS4 (OpenOrbis toolchain, GoldHEN). Gorillas run; the Ripper hunts and rips them apart; ripped gorillas return as Rippers. **Untested on a real PS4.**

## Menus
- **Solo**: pick your character, the map, how many gorillas and how many monsters (up to 12 players in total; you count on your side).
- **Multiplayer > LAN > Create Game / Join Game**: the screens are in, but there is **no networking code yet**. Create Game can start a match with bots instead; Join Game finds nothing.
- **Settings**: blood, default view, look speed, invert Y, round time, rounds, bot speed, draw distance. They reset when the game restarts.

## Maps
Jungle, Backrooms (random maze), **Level 0 Lobby** and **Factory**. The last two are built from floor plans (`tools/gen_maps.py` -> `game/maps_data.h`).

## Look
Dark, misty forest: textured ground (generated in code, no image files), tall trunks with root flares, dark canopies, rock boulders. Level 0 has damp carpet and the Factory has cracked concrete and gravel.

## Controls
Left stick move, right stick look, Cross jump, R2/L2 sprint (see HUD), L1 first/third person, Options pause.
Ripper: Square punch, Circle grab and rip apart (5 s cooldown).

## Building a .pkg
Push this folder to GitHub, open Actions > "Build PKG" > Run workflow, then download the `jungle-chase-pkg` artifact. If it fails, download the `build-log` artifact (or copy the failing step's text) and send it to me.
Put the `.pkg` in `/user/data/pkg` over FTP and install it from GoldHEN.
Text uses `game/font_data.h` (a font baked by `tools/gen_font.py`, Anton, SIL Open Font License).
If it runs slowly, set `RENDER_SCALE` to 3 at the top of `game/main.cpp`.
