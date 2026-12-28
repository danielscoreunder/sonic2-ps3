Sonic 2 for PS3 (homebrew, needs a console that runs unsigned .pkg files: CFW or HEN)

STATUS: not yet compiled for PS3 or run on one. Expect the first build to report errors; send build.log back.

Build without a computer
  1. Put the contents of this folder in a new GitHub repository (keep .github/).
  2. Actions tab > "PS3 build" > Run workflow. Download the "sonic2-ps3" result.

Install
  Install sonic2-ps3.pkg, start it once, then copy your Data.rsdk (and Scripts.zip if your data needs it) to
  /dev_hdd0/game/SONIC2PS3/USRDIR/

Controls
  Square + Triangle   multiplayer menu (D-pad move, Cross choose, L1/R1 lobby/chat, Circle close)
  Start + Select      dev menu
  Online names show [PS3].

Other platforms: copy updates/web/netplay.js to the website, and rebuild 3DS and Vita with the files in
updates/, so their room lists show the [PS3] tag properly.

Left out or unverified
  - Mod loader is switched off.
  - Graphics are drawn on the CPU (640x360, upscaled); speed on real hardware is unknown.
  - The base engine has not been audited for big-endian bugs (only netplay and audio are handled).
  - TLS random seed comes from CPU timing jitter, not a hardware generator.
