# Hand-tuned persona masters

`../generate_combos.sh` writes every `config_<P1>_<P2>.json` persona. The machine knowledge that is not a
generic default lives here, and the generator pulls it in on every run. A fresh clone therefore
regenerates exactly the personas that ship, and a board flashed from it still works in an MZ-2500 or a
PCW-9512.

Edit these masters, then run the generator. Never edit a generated `config_*.json`: the next run
overwrites it.

| Path | What it is | How the generator uses it |
|---|---|---|
| `partition/<GUI_NAME>.part` | A machine's tuned partition block (one `{ ... }` element of the `"z80"` array: core, memory and I/O maps, driver, interfaces). | Used for that machine in **every** Z80 combination, in place of the default `gen_partition` block. |
| `persona/config_<P1>_<P2>.json` | A whole persona, kept as written. | Copied verbatim in place of the generated file. |

`GUI_NAME` is the first field of the `MACHINES` table in the generator (`MZ-2500`, `PCW-9512`, `X1`, ...).
A machine without a `.part` file gets the default block (driver + its FDC interface, virtual).

The same-machine masters (`config_MZ-80A_MZ-80A.json` and so on) follow a convention:
- partition 1 = the machine with a virtual FDC (its tuned block, the same text as its `.part`);
- partition 2 = the machine with the physical FDC.

The MZ-700 carries two tuned cores. Basic and MZ-700 also carry their ESP32 settings. The two PCW
cross personas are masters too.

After changing a master:
1. Run `./generate_combos.sh` here, then copy the script, this folder and the changed personas to
   `../config/`.
2. Check that regenerating again changes nothing.
3. Keep a `.part` and partition 1 of its machine's same-machine master in step. They are the same
   block.

The 6502 and 6809 personas need no masters here: everything in them is written by the generator
itself, so edit them there.
