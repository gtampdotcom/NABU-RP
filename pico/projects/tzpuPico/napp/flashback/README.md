# Flashback

This plugin plays the DOS version of Flashback: The Quest for Identity on the NABU. The game itself is not here: you need your own copy of its files.

- `rs/` is [REminiscence](https://github.com/cyxx/REminiscence) 0.5.6 by Gregory Montoir, who wrote it and holds its copyright. His repository does not state a licence, so neither do we: ask him if you want to use it for something else. Our changes to his files are marked `NABU:`. The files whose names begin with `nabu_` are ours.
- `NabuFlash.c`, `flashback.c` and `fb_port.h` are the NABU's side of it: the picture, the sound, the keys and the SD card. They are under the GNU GPL v3, like the rest of this project.

Flashback is a game by Delphine Software. This plugin is not made or approved by its owners.

Build it with `bash build.sh flashback Flashback flashback/flashback.c` in the folder above.
