OUTLAST 2 CO-OP (2 players)

Play the Outlast 2 story together. Unofficial mod, not affiliated with Red Barrels.

REQUIREMENTS
- Windows 10 or 11 (64-bit), the Steam version of Outlast 2
- Both players need their own copy of the game and the same version of this mod

INSTALL
1. Extract the whole package to any folder.
2. Close Outlast 2, run InstallMod.bat and choose 1.
3. Your friend does the same.
To uninstall, run InstallMod.bat and choose 2.

Manual install: copy dinput8.dll and Outlast2Coop.ini to
Outlast 2\Binaries\Win64, next to Outlast2.exe. To uninstall, delete both files.

PLAY OVER STEAM
1. Both players start the game through Steam.
2. Host: press F1, "Host game", Connection: Steam, Start.
3. Host: invite your friend from the Co-op menu ("Invite a Steam friend").

PLAY OVER LAN OR VPN (Radmin VPN, ZeroTier, Tailscale; UDP port 27788)
1. Host: press F1, "Host game", Connection: LAN or VPN, Start.
2. Friend: press F1, "LAN games", select the game and click "Connect".
   If the list is empty, use "Join by address" (Tailscale always needs this).
   The host finds the address in the Co-op menu.

SAVES
When one of you loads a save, the other one loads the same chapter automatically.
The game then creates a new save for them with the starting inventory. Old saves are kept.
If you both load a save at the same time, the host's save is used.

KEYS
F1 menu    T chat    V microphone    G mark a spot    B / N give a battery / a bandage
F6 go to partner    F7 sync chapter    F8 summon partner
You can change G, B and N in Outlast2Coop.ini in the game folder.

LANGUAGE
The mod uses Polish on a Polish Windows and English everywhere else.
You can switch it in the Co-op menu: Settings, Language.

KNOWN LIMITATIONS
- Exactly 2 players.
- The Co-op menu works with mouse and keyboard only, not with a gamepad.
- Story keys you pick up are not added to your partner's inventory.
- If you load at different times, some enemies may be dead for one player and alive for the other.

PROBLEMS
Some antivirus programs do not like unsigned dinput8.dll files.
When reporting a bug, attach Outlast2Coop.log and Outlast2Coop_crash.log (if it exists)
from Outlast 2\Binaries\Win64, from both players. Copy them before starting the game again,
because the first one is cleared on every start. Logs can contain names and IP addresses,
so do not post them publicly.
