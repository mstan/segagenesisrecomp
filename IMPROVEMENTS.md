# Improvements still to do

Ideas not done yet for this fork's local side: the drag-and-drop tool (`dragdrop/genesis_dragdrop.py`), the runner's
player features (`runner/main.c`, `local_states.c`, `pause_menu.cpp`, `input_map.c`) and checking them. Upstream's own
plans are in `docs/` (the ENGINE_* notes) and `AGENTS.md`; widescreen work for the Sonic titles is in
`WIDESCREEN_ISSUES.md`; bugs being chased go in `KNOWN_ISSUES.md`; what is done is in `LOCAL_CHANGES.md`. Already
done: drag-and-drop ports, the ESC menu, settings.ini, rapid fire per button, frame pacing and the performance
overlay, HD rendering, the F7 save state browser and F8 rewind (with the mouse), hold-to-load, and state messages.

## Cartridges drag and drop cannot make yet

- **Games over 4 MiB.** `genesis_dragdrop.py` stops at 4 MiB (`MAX_ROM`, no bank mapper): Super Street Fighter II
  (5 MiB, the Sega mapper at $A130F3-$A130FF) cannot be made. Model the mapper in the bus and let the recompiler
  sweep every bank.
- **Serial EEPROM saves.** Battery SRAM is mapped (`runner/video/genesis_bus.c`), but the I2C EEPROM some carts keep
  their saves in is not: NBA Jam, Wonder Boy in Monster World, Megaman: The Wily Wars, Evander Holyfield's Boxing,
  Rings of Power. They play, but forget their saves. Keep the EEPROM in `saves/` as SRAM is.
- **Say what a ROM needs before building.** A 32X, Sega CD or Master System image is refused; a game needing the
  EEPROM, the J-Cart or the SVP (Virtua Racing) builds and then misbehaves. Check the header and the known titles
  and stop with the reason, as the CPS and ST-V tools do with their catalogues.

## Controls

- **Four players.** Neither the Team Player nor EA's 4 Way Play is modelled (Gauntlet IV, the EA sports games);
  nor the J-Cart's two extra ports (Micro Machines 2, Micro Machines Turbo Tournament 96).
- **The Mega Mouse and the Menacer.** Neither is modelled (the Menacer 6-game cartridge, T2: The
  Arcade Game). The window already gets mouse events (the ESC menu and the state browser use them).

## Rebuilding and testing ports

- **No ports on this machine.** `.local/ports` is empty and no title repository is checked out, so the runner's
  local changes since 19 Dec (the state browser's mouse, the ESC menu's colours) have only been compiled (the menu's colours
  also as an offline render), never run in a game.
  Make one port (any plain 68000 cartridge) to try runner changes in a window, as the sibling projects do.
- **One command to rebuild every port.** After a change to `runner/`, each port has to be recompiled by
  dropping its ROM again (`recompile`, which also reruns the refine pass). Add `rebuild`, reusing each port's build
  tree, as the siblings' `rebuild.bat` does.

## Frame time

- **Thumbnails only when needed.** `genesis_local_states_note_frame` makes a thumbnail of every frame (box-filtered
  on a snapshot frame). Make it only on a snapshot frame, and when a slot is saved or F7 opens.
- **Rewind capture without malloc.** Each snapshot allocates its picture (`presentation`) besides the ring's own
  storage (`local_states.c`). Keep the pictures in a preallocated ring as well.
