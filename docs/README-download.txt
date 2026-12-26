XIris - a modern graphics engine for Final Fantasy XI

This is a modified version (github.com/Kalrir/XIris), not made or supported by
KraturLabs. If you have the TrueFPS plugin, XIris leaves the frame rate to it.
Without TrueFPS, XIris's own frame rate settings are used.

INSTALL

XIris replaces dgVoodoo and other Direct3D 8 renderers. Back up and remove
any you have first.

This download is for Ashita. If you use Windower, you can install the Windower
version instead. It is in the original XIris download:
github.com/KraturLabs/XIris/releases

1. Close FFXI.
2. Extract the zip into your Ashita folder. The bootloader and addons folders
   go over the ones you have. (If your game loader is not in a bootloader
   folder, copy what is in the zip's bootloader folder beside it.)
3. Launch the game as usual and log in.
4. Load the addon and open the settings panel:
     /addon load xiris   then  /xiris

XIris runs without the addon too, but you need it to open the settings panel.

UPDATE

Close the game and copy the new files over the old ones. Your settings are
kept.

"THE GAME IS LIMITED TO 2 GB", OR ZONES STAY BLACK

The program that starts your game needs 4 GB support.

1. Close the game and back up pol.exe.
2. Set its large-address-aware flag with a 4 GB patch tool, or with Visual
   Studio's  editbin /LARGEADDRESSAWARE pol.exe
3. Do it again if the warning returns after a PlayOnline update.

MORE HELP

  Guides:           https://github.com/Kalrir/XIris#documentation
  Troubleshooting:  https://github.com/Kalrir/XIris/blob/main/docs/TROUBLESHOOTING.md
  The original:     https://github.com/KraturLabs/XIris

XIris is free software under the GNU General Public License, version 3 or
later. See the licenses folder. XIris contains no game files and is not
affiliated with Square Enix, NVIDIA or AMD. Check your server's rules before
using it.
