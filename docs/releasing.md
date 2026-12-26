# Releasing

Players start the game with the "Resident Evil Revelations Co-op" shortcut, which runs `coop\coop-launcher.ps1` (`tools/launcher.ps1`). Before the game starts it reads
`https://api.github.com/repos/dolbaras/revelations-coop/releases/latest` (the repository name is a constant at the top of `tools/launcher.ps1` and in its URL check)
and installs that release when its tag is newer than `coop\version.txt`. Publishing a full release therefore updates every player who uses the shortcut the next time
they start the game, so a release must be finished and tested before it goes up. Nothing is published from this workspace without the owner.

What the launcher already out there relies on, so every later release keeps it (the same protocol as the Revelations 2, Jericho and TimeShift mods of this workspace):

- **Tag** `v<major>.<minor>.<patch>` (parsed as a .NET `[version]`), a full release: drafts and pre-releases are not "latest" and are never installed.
- **Asset** named `revelations-coop-<version>.zip` (the first asset matching `revelations-coop-*.zip`), attached to that release, so its URL is under
  `https://github.com/dolbaras/revelations-coop/releases/download/`. The launcher checks the download against the `sha256:` digest GitHub gives for the asset
  (`"digest": "sha256:<64 hex>"` in the release JSON). The 0.0.x launchers install without a check when an asset has no digest; **from 0.1.0 on an asset without a
  digest is not installed at all**. GitHub gave a digest for every asset of this repository (v0.0.1, v0.0.2, read 2026-11-09): always upload the release's files fresh,
  never re-attach an old asset.
- **`coop-installer.ps1` and `coop-texts.ps1` at the root of the zip** (as `tools/package.ps1` builds them), the installer taking
  `-Game <folder> -AutoClose -NoShortcut`: install into that folder with the window, close it by itself after a successful install, exit code 0 on success and
  non-zero on failure; `-NoShortcut` refreshes only the shortcuts the install record lists.
- **`files\coop\version.txt`** holding the version without the `v`.
- **`<game>\coop\install.txt`**, the install record the next installer reads: `version=`, then one line per `file=`, `backup=`, `chain=` (from 0.1.0: a copy made for the
  player's ASI loader, also listed as `file=`) and `shortcut=` (several shortcuts on one line are split after each `.lnk`, empty ones dropped). Older installers ignore `chain=`.
- The mod's DLL carries the words `RE Revelations co-op proxy` (the installer tells it from a dinput8.dll of someone else's by them): keep the log line (`native/proxy.c`;
  `tools/package.ps1` refuses a DLL without it).

A change to any of these needs a launcher that copes with both the old and the new form, shipped one release before the old form is dropped. The update from 0.0.x to
0.1.0 is made by the 0.0.x launcher (the one on the player's PC): `tests\test_installer.ps1 -OldZip` runs exactly that with the published v0.0.2 zip.

## What the launcher does when something goes wrong

The game always starts (through Steam for a Steam copy), nothing half-installed stays behind, and `coop\launcher-log.txt` says why. Each line but "no network" is a
case of `tests\test_installer.ps1` (section 4), run against a small HTTP server on 127.0.0.1 (the same launcher code as the Revelations 2 mod's, 2026-11-06):

| Case | Behaviour (log line) |
|---|---|
| GitHub's rate limit (60 unauthenticated requests an hour; 403 or 429 with `X-RateLimit-Remaining: 0`) | `update: GitHub's rate limit is used up (resets HH:mm) [HTTP 403]: no update check this time` |
| No full release yet / missing file | `update: not found [HTTP 404] ...` |
| No network, no name lookup | `update: no network (<status>): ...` |
| The feed does not answer | `update: the feed did not answer in 6 seconds` (`GetResponseAsync` + `Wait(6000)`) |
| The feed sends its headers and stops | `update: no network (Timeout): ...` (6 s read timeout; at most 10 s and 1 MB in all) |
| A feed with a byte-order mark | read normally |
| A pre-release or draft in the feed | `refused: the release is a pre-release or a draft`, nothing downloaded |
| No `sha256:` digest on the asset | `refused: the release gives no usable checksum`, nothing downloaded |
| Wrong checksum | message box (the window is up), version stays |
| The download breaks off | `update: the download broke off (<got> of <total> bytes)` |
| The archive is missing (404) | `update: not found [HTTP 404] ...` |
| This folder's `rerev.exe` runs | `the game runs already`, nothing asked |
| A second launcher (a double-clicked shortcut) | `another launcher runs` (mutex `Local\Re1CoopLauncher`) |
| The update | `downloaded <n> bytes from <scheme://host after the redirect>`, `checksum ok <sha256>`, `installer exit 0`; the temp folder is removed after a success and after every failure |

## Building

```
sh native/build.sh                                      # native\build\dinput8.dll (32-bit, Zig)
OUT=build-x/dinput8.dll sh native/build.sh              # the same into native\build-x\ (another agent may use native\build)
powershell -File tools\package.ps1 -Version 0.1.0       # dist\revelations-coop-0.1.0.zip
powershell -File tools\package.ps1 -Version 0.1.0 -Exe  # + dist\revelations-coop-setup-0.1.0.exe (workspace tools\mkinstaller; unsigned)
powershell -File tools\package.ps1 -Version 0.1.0 -Exe -Dll native\build-x\dinput8.dll -Dist <folder>   # another DLL, another output folder
```

In a worktree (`work\wt-*`) set `ZIG=<workspace>/tools/zig/zig-x86_64-windows-0.16.0/zig.exe` and `ENET=<workspace>/tools/enet/enet-1.3.18` for `native/build.sh` (its defaults
are relative to `mod\`); `package.ps1` finds `<workspace>\tools\log-collector` and `tools\mkinstaller` from `mod\` and from a worktree (the first `tools\<name>` above the
repository). **`package.ps1` refuses a DLL whose `R1_VERSION` is not `-Version`** (the DLL holds the version as a string of its own; `-AnyDllVersion` for tests and dry runs of
a coming version): `coop\version.txt` is what the launcher compares, the DLL's version is what the log, the lobby and the network hello say (another mod version is refused).
The zip is written by .NET's `ZipArchive` with every entry name using "/" (Compress-Archive of Windows PowerShell 5.1 wrote `files\coop\...`, as in the published 0.0.1 zip:
`unzip` then warns "appears to use backslashes as path separators" and exits 1).

**The release DLL is built from the exported public tree, not from `mod\`** (`lab/export_public.sh` of the lab, outside this repository; below). The lab branches carry `notes/`
(the agents' resume files and lab notes) and their history; neither goes public: the public repository gets one new commit per release with the exported tree.

The zip holds `Install Co-op.bat`, `coop-installer.ps1`, `coop-texts.ps1` (the 13 languages of the game; shared by the installer and the launcher), `README-COOP.txt`,
`LICENSE.txt` and `files\` (`dinput8.dll`, `coop\coop-launcher.ps1`, `coop\coop-installer.ps1`, `coop\coop-texts.ps1`, `coop\README.txt`, `coop\version.txt`,
`coop\collect-logs.ps1` + `coop\log-profiles\*.psd1` + `coop\Collect logs.bat` (the bug-report collector, below), `coop\payload.txt` = the list of every payload file
that the installer checks before it touches the game). `README-COOP.txt` and `coop\README.txt` are `docs\release-readme.txt` with `@VERSION@` filled in. The package sets no
environment variable and the shortcut's launcher sets none: `REV1_ACHBLOCK` (Steam unlocks blocked) is a lab default only, so a player's game passes every achievement call
through to Steam.

## Bug reports: Collect logs.bat

`package.ps1` takes the bug-report collector every co-op mod of the workspace shares from `<workspace>\tools\log-collector` (`collect-logs.ps1` and one profile per
game, all of them, so that `-All` also takes the other co-op mods found on a PC; `-LogCollector <folder>` for a clone placed elsewhere) and writes
`coop\Collect logs.bat` (`collect-logs.ps1 -Mod revelations1`). A double-click puts `revelations-coop-report-<date>-<time>.zip` on the desktop: `report.txt` (mod
version, SHA-256 of `rerev.exe`, `dinput8.dll` and a chained `dinput8_real.dll`, install record summary, Windows and its UI language, graphics adapters and drivers,
memory, CPU, display modes), `logs\rev1_coop*.log`, `coop\install.txt`, `install-log.txt`, `version.txt`, `launcher-log.txt`, `settings\rev1_coop.ini` and the
game's `config.ini` (`%LOCALAPPDATA%\CAPCOM\RESIDENT EVIL REVELATIONS`), `temp\re1-coop-install.log`, `files.txt` (names and sizes of `coop\` and of the game folder's
top level). Cleaned out: user, computer and domain names, the profile, Documents and game paths, any `<drive>:\Users\<x>`, `name=` of the ini, the Steam names the log quotes
(own and the partner's: `you are <id> "<name>"`, `linked with`, the session lines) and Steam's account names, Steam IDs, public IPv4 / IPv6 addresses (LAN kept),
e-mails, MACs; nothing is uploaded. The uninstaller removes it with `coop\`. Tests: `tests\test_installer.ps1` (the payload has it, it is installed and in the record,
the installed script writes its zip, uninstall removes it) and the shared `tools\log-collector\tests\test-collect.ps1`.

## What the installer does

- Finds the game: its own folder, the Steam uninstall key of app 222480, every Steam library (`libraryfolders.vdf` and the `appmanifest_222480.acf` installdir), common
  folders, or the player picks it. **It checks that `rerev.exe` is the Steam build 13298487** (SHA-256 `1573b79e...48aa`, the same constant as `R1_EXE_SHA256` in
  `native/r1.h`, whose first 8 bytes the DLL sends as the exe tag of the network hello) and refuses any other exe in the player's language; `-AnyExe` or
  `RE1_COOP_ANYEXE=1` skip the check (tests only).
- Refuses while a `rerev.exe` runs from that folder. A folder Windows protects is installed by an elevated copy of the installer (Windows asks the player).
- Keeps a `dinput8.dll` of someone else's (an ASI loader, a graphics fix) in `<game>\coop-backup`, once; its own DLL of an older version is never kept as the original. A
  `dinput8_real.dll` the player placed (the mod's chain rule) and every other file are left alone.
- **When that `dinput8.dll` is an Ultimate ASI Loader** (32-bit, exports `IsUltimateASILoader` and winmm's `timeGetTime`) and the game folder has no `winmm.dll`, a copy of it
  is made as `winmm.dll`, and the loader's `dinput8.ini` (if any) as `winmm.ini`: a name the loader serves and `rerev.exe` imports (`WINMM.dll`, after `DINPUT8.dll`; the
  mod's DLL imports winmm too), so Windows loads it from the game folder at the start and it loads its plugins (`scripts\*.asi`) as before, next to the mod's `dinput8.dll`.
  The record lists the copies as `chain=` and `file=` lines (written before the copies are made); reinstall and update keep them, the uninstaller removes a copy only while
  it still equals its source and then puts the loader back as `dinput8.dll`. Not `dinput8_real.dll`: the loader knows itself only by its file name and under that name shows
  "This library isn't supported." and closes the game (its source: `proxy::Load` of v10.0.2, `LoadOriginalLibrary` of v7.8.0); the proxy never loads such a loader, nor a
  copy of the mod, as `dinput8_real.dll` (`native/chain_logic.h`, log line `chain: dinput8_real.dll is an Ultimate ASI Loader: not loaded ...`). Any other
  `dinput8.dll`, or a loader next to a `winmm.dll` of someone else's, stays off while co-op is installed; the result page says which of the two happened.
- **A `dinput8.dll` another mod put over the co-op one after the install** (it is not the mod's DLL by `DLL_MARK` while the record lists `dinput8.dll` as the mod's): an
  install or update (also the launcher's) keeps it in `coop-backup\dinput8.dll` as the original (it replaces an older one there; copies made from the older one are removed
  and made again from it, the record is written at once) and puts the co-op DLL back; the uninstaller leaves it in place and does not put the older original over it
  (`overcoop`, `leftin`, `leftnote` in 13 languages). Before (0.0.1, 0.0.2): the update overwrote it without a copy, the uninstaller deleted it.
- Other mods' proxy DLLs (`d3d9.dll` of DXVK / ReShade, `dsound.dll` + ini, `version.dll`, `xinput1_3.dll`) and plugin folders are not in the payload: never touched.
- Copies the payload, writes `coop\install.txt` (`coop\version.txt` last: the launcher reads it, an update that broke off is tried again at the next start), the
  desktop and Start menu shortcuts (the game's own icon with a co-op badge, `coop\coop.ico`), and `Uninstall Co-op.bat` at the game folder's root.
- The shortcut starts the game through Steam (`steam://rungameid/222480`, found from the library's `appmanifest_*.acf`; a copy outside a Steam library starts `rerev.exe`).
- Removal (`Uninstall Co-op.bat`, or the installer again with "Remove co-op"): deletes what the record lists, puts the backed-up files back, removes the shortcuts, `coop`
  and `coop-backup`, the mod's logs next to `rerev.exe` (`rev1_coop.log`, `rev1_coop.N.log`) and `rev1_coop\shots` + `rev1_coop\` when they are empty (screenshots stay; from
  0.1.0 the DLL makes these folders at the first screenshot, before it made them at every game start). The game's saves, the co-op save `rev1_coop_save\COOP0.DAT` and `rev1_coop.ini` (the lobby's settings,
  `%LOCALAPPDATA%\CAPCOM\RESIDENT EVIL REVELATIONS`) are not touched.
- Texts in 13 languages (en ru de fr it es pt pt-br nl pl ja zh-cn zh-tw; the game's own set), chosen by Windows' language, `-Lang` or the list in the window. The first page
  names where co-op starts (the "Co-Op Play" row), what is covered (split screen and network: the campaign), both network ways (Steam friends; IP address with UDP
  28410 and the firewall) and the co-op save (round 15: a network game keeps its own save on each PC, the solo save is not changed); the launcher's update window carries the network line.

## Other mods' dinput8.dll: the DLL side

Ultimate ASI Loader v10.0.2 (`source/loader/startup/startup.cpp` HookEntryPoints / RestoreSlots, read for the Revelations 2 mod on 2026-11-08) patches the exe's kernel32
slots of about 30 functions in its DllMain, records the value it saw and writes every one back at the exe's first such call, before it loads its plugins. A loader as
`winmm.dll` always initialises before the mod (the mod's DLL imports winmm). Of the mod's import hooks the loader can write back only kernel32 ones that `rerev.exe` imports:
`GetProcAddress`, `LoadLibraryA`, `LoadLibraryW` (the `dyn:` log lines of `native/testmode.c`, log-only). Every hook the co-op needs stays: `ExitProcess`,
`d3d9!Direct3DCreate9`, the XInput glue (`XINPUT1_3` #2-#5), the `steam_api` hooks. `tests/ual_test.sh` (in `tests/build.sh`) shows it without the game: a stand-in loader
written from that source as `winmm.dll`, a stand-in exe with the hooked imports, the mod's DLL with `REV1_ANYEXE=1`: 3 slots written back, every product hook in place; and
the guard: the stand-in loader as `dinput8_real.dll` is not loaded. Not covered: a loader the player names `xinput1_3.dll` (it initialises after the mod and would rewrite the
XInput ordinal slots, i.e. the pad glue; the installer never makes that name). Not seen live with a real loader next to Revelations 1 (no ASI mod for this game is known;
the Revelations 2 mod ran the Fusion Fix's loader live this way on 2026-11-07).

## Tests

`powershell -File tests\test_installer.ps1 [-RealGame <folder with a COPY of the real rerev.exe>] [-OldZip <released zip>] [-Online] [-Keep]` (everything in a temp folder, no game is
started; without `-Online` no network but 127.0.0.1). The same cases as the Revelations 2 mod's test plus this mod's (2026-11-09: 266 checks with `-OldZip`, see "Release status"):
- the package: the zip's layout, every entry name with "/", the payload list, the log collector in it, the DLL version gate (another version refused, the same one taken); the
  0.1.0 package's readme (its own version, UDP 28410, the firewall, the whole campaign, no "known problems" list and no pre-release wording), `R1_VERSION`, the "Full release" section here;
- the installer: a fake exe is refused without a trace; install over a game with a foreign dinput8.dll (backup, record, two shortcuts, every other game file untouched, a
  `dinput8_real.dll` and a plugin folder of the player survive, the result says the foreign DLL is off); reinstall; uninstall (byte for byte); a game without dinput8.dll (the
  mod's logs and an empty `rev1_coop\` go too); a path with spaces and an apostrophe (a screenshot and a look-alike log stay); the installed log collector writes its zip;
- an Ultimate ASI Loader as the foreign dinput8.dll (made-up PE files, never run): the `winmm.dll` / `winmm.ini` copies, the record, the result text, reinstall + update, uninstall
  byte for byte; a `winmm.dll` the player changed, a foreign `winmm.dll`, a 64-bit loader, a loader without `dinput8.ini`, a DLL that only names the loader; other mods' proxies
  untouched; another mod's dinput8.dll put over co-op's (uninstall leaves it, an update keeps it as the original, the same over an older loader); the result texts fit their label;
- the launcher (section 4): every case of the table above, the feeds made from `tests\fixtures\github-release-v0.0.2.json` (the real v0.0.2 entry of the releases API, author /
  uploader / body trimmed), the update through a redirect, backup and shortcuts kept; the start line (`steam://rungameid/222480` for a Steam library folder, `rerev.exe` otherwise;
  `-NoStart`). The game-running case is skipped while any `rerev` runs on the PC (a lab instance must not see a second one);
- `-OldZip work\dist-pre2c\revelations-coop-0.0.2.zip` (the published v0.0.2 asset, sha256 `f2139927...0192`): that release installed, ITS launcher updates it to a 0.1.0 package of
  this tree (record, collector files, this tree's launcher, backup kept, uninstall clean); the same over an ASI loader (the update makes the `winmm.dll` copy);
- `-Online` (read only, plus ONE download of the published v0.0.2 zip, 315 KB): `releases/latest` of this repository (404 while only pre-releases exist, else the protocol's
  shape), of `jericho-coop` and `timeshift-coop`; this tree's launcher, fed a local copy of the real v0.0.2 entry marked as a full release, installs the real asset over a
  stand-in 0.0.1 (TLS, github.com's redirect, GitHub's digest), uninstall clean;
- no shipped script sets or names a lab variable; the feed constants; the installer's exe hash equals the mod's own gate; the 13 texts (same keys, same placeholders, translated, no
  Revelations 2 name or build, the network lines) and the language choice.

`powershell -File tests\test_update_real.ps1 [-Report <file>]` is the update test against the real GitHub, without publishing anything: it reads the GitHub API and the assets of the
published pre-releases only (nothing is written to GitHub), installs the published `v0.0.1` into a stand-in game folder under `%TEMP%` (never the repository, never a real game), and
runs `coop-launcher.ps1 -Feed https://api.github.com/repos/dolbaras/revelations-coop/releases/tags/v0.0.2 -NoStart -NoWindow`: once with the launcher that 0.0.1 installed (what
players really have) and once with the launcher of this tree. It needs internet; the unauthenticated GitHub API allows 60 requests an hour per address.

The installer's WINDOW is checked by `lab\inst_window_test.ps1` of the lab (pictures of the window itself, on a second monitor): test-only variables `RE1_COOP_UI_POS=x,y` (window at
that position WITHOUT taking the focus), `RE1_COOP_UI_SHOTS=<folder>`, `RE1_COOP_UI_LANGS=en,ru`, `RE1_COOP_UI_TAG`, `RE1_COOP_UI_AUTO=install|remove` (clicks the button, only for
the folder in `RE1_COOP_UI_ONLY`; a player never sets them). `coop-launcher.ps1 -Feed <url> -NoStart` (or `RE1_COOP_FEED=<url>` for a start through the shortcut) points the
launcher at another feed; with a feed of its own the launcher skips the download-URL check. New shortcuts go to `-ShortcutDir <folder>` in tests, never to the desktop.

## Versions and pre-releases

The launcher installs only `releases/latest` of the repository, and only when its tag parses as a .NET `[version]` that is HIGHER than `coop\version.txt` of the installed copy.
GitHub never reports a pre-release as "latest", so a pre-release is never installed by the shortcut: a tester installs the zip or the setup exe by hand.

| What | Version / tag | Notes |
|---|---|---|
| Pre-release 1 | `0.0.1`, tag `v0.0.1`, GitHub "pre-release" | published 2026-11-05 |
| Pre-release 2 | `0.0.2`, tag `v0.0.2`, GitHub "pre-release" | published 2026-11-06 (`R1_VERSION` was `0.0.2-pre2`) |
| First full release | `0.1.0` (tag `v0.1.0`, NOT a pre-release) | higher than any `0.0.N`, so every tester who installed a pre-release is updated by the shortcut at the next start |
| Second full release | `0.2.0` (tag `v0.2.0`, NOT a pre-release) | published 2026-11-12 from public commit `58a0d02`: network co-op over all episodes (no setting), give to partner, the Genesis for the second player, HUNK in 2-2, the split aim fix; `R1_VERSION` in `native/r1.h` is `0.2.0` |
| Fix release | `0.2.1` (tag `v0.2.1`, NOT a pre-release) | published 2026-11-13 from public commit `de5e123`: the zone hand-over of an enemy between the PCs, the partner's real guns on the puppet, the guest's start kit, the start of the shared world with the own level, the save panel, the guns of the host's save for an unarmed guest, the fall-out guard of enemy copies (`rguard`); `R1_VERSION` in `native/r1.h` is `0.2.1` |
| Fix release | `0.2.2` (tag `v0.2.2`, NOT a pre-release, Latest) | published 2026-11-15 from public commit `5f5fc9b`: split screen: the second player's own action button (doors, items, every object); network: the key-item flags of every episode, the object flags of Episodes 2-12, levers, the partner's door / pickup motions, lockers and weapon boxes as a picture, movies start together and are skipped only by both players, the stale stock freeze of the partner's character released; `R1_VERSION` in `native/r1.h` is `0.2.2` |
| Fix release | `0.2.3` (tag `v0.2.3`, NOT a pre-release) | published 2026-11-18 from public commit `ca6112d`: split screen: the second player's shots follow his own camera (`native/aimray1.h`), movies / in-engine cutscenes in the whole view (`native/split.c` scene rule), the exe+1396 guard in the split screen; `R1_VERSION` in `native/r1.h` is `0.2.3` |
| Fix release | `0.2.4` (tag `v0.2.4`, NOT a pre-release) | published 2026-11-21 from public commit `6a2a01f`: network play with the keyboard and the mouse (world-frame pad records, protocol 4), the lobby's address field; `R1_VERSION` in `native/r1.h` is `0.2.4` |
| Fix release | `0.2.5` (tag `v0.2.5`, NOT a pre-release) | published 2026-11-21 from public commit `9b735e8`: ONE release for the supported Steam build 13298487 AND the older repack build (2019-02-23): the installer picks the DLL by the exe's SHA-256 (`tools/variants.json`), a generated old-build DLL (`tools/portgen.py` + `port/b2019-0223.json`), the consent window for unknown exes (13 languages), `coop\anyexe.txt`; `R1_VERSION` in `native/r1.h` is `0.2.5` |
| Fix release | `0.2.6` (tag `v0.2.6`, NOT a pre-release) | published 2026-11-23 from public commit `ba31e50`: split-screen fixes of player reports (the second player's own prompts, the second HUD set taken down before a section change, fall rescue, HUD fit at 1280x720, the repeating short scene), the partner gate, Downed / revive in split screen, keyboard + mouse and ONE gamepad, the third game build `B90005AF...58EA`; `R1_VERSION` is `0.2.6` |
| Fix release | `0.2.7` (tag `v0.2.7`, NOT a pre-release) | published 2026-11-27 from public commit `df7d325` (`rel027z`): split screen: keyboard + mouse and one gamepad, second player's scope/torch/collision/ammunition/descent/unlock, HUD/item screen/scanner at 1080p and in player's half, pause Co-Op page, title label, documents/examine per half |
| Fix release | `0.2.8` (tag `v0.2.8`, NOT a pre-release, Latest once published) | PREPARED 2026-11-30, NOT published (needs the owner's word); branch `rel028e` = `rel028d` + docs and the port table: second player's weapon box (9-2), kneel revive pose, prompt ownership (`ia_busy`, two-person doors left alone), ground sub weapons (+0x94 list), grey of low health per half, keyboard / mouse network sender (facing loop, AboutFace, hit reactions, Genesis hold, pause flag), item menu no longer freezes the other human (`menuworld`), P1 keyboard + mouse during the second human's Genesis (`kbx scheme`), HUNK for the second player in the solo story parts 1-3, 3-2, 4-1, 10-1, 10-2 (`hunk2_game.inc`); `R1_VERSION` is `0.2.8`, `CP_PROTO_VERSION` stays 4 |
| Fix release | `0.2.9` (tag `v0.2.9`, NOT a pre-release, Latest) | PUBLISHED 2026-12-02 (needed the owner's word); branch `rel029b` = `rel029a` + the Campaign-menu row, version and the port table: issue #3 items (the 2-1 prompt-list crash, 2-2 Parker, HUNK's doors, the two-person door in split screen and over the network, the second player's ammunition / herbs between sections, the model near the first player, the second sound listener, his own low-health cue, revive by herb, held human, optional self get-up, the partner's heading for gamepad senders) and the `Co-Op Play` row in the Campaign menu; `R1_VERSION` is `0.2.9`, `CP_PROTO_VERSION` stays 4 (one added message `CP_W1_D2P`) |
| Fix release | `0.3.0` (tag `v0.3.0`, NOT a pre-release) | PUBLISHED 2026-12-03 (public commit 3d6012e); branch `rel030` (from `rel029b`): the exit crash in steamclient.dll (the net thread against `SteamAPI_Shutdown`: `net1_exit_once`), the partner's animations by one mechanism (pmot: lower state index + layer 0/1 motions, now also the traversal states 7..16, swim actions, get-up 61), the partner's vertical aim for keyboard / mouse senders; `R1_VERSION` in `native/r1.h` is `0.3.0` |
| Fix release | `0.3.1` (tag `v0.3.1`, NOT a pre-release, Latest once published) | PREPARED 2026-12-03/04, NOT published (needs the owner's word); branch `rel031` (from `rel030`): the story's walk of the second human counts as arrived (`capture.c` `hook_arrived`, 0x6B1D10: Episode 2-1 "Jessica helps Chris up"), the second player's low-health look = the stock look (stock blood of the second HUD set + the stock grey matrix by an own in-frame pass, `d3d.c` `p2fx_inframe`); `R1_VERSION` in `native/r1.h` is `0.3.1` |
| Fix release | `0.3.2` (tag `v0.3.2`, NOT a pre-release, Latest once published) | PREPARED 2026-12-04, NOT published (needs the owner's word); branch `rel032` (from `rel031`): the story's lock of the second human kept 3 s (`capkeep1.h` `ck_unlock_wanted`: Episode 2-1 help-up), the walk arrival 20 s / 350 u, the zone result word per zone class (`ck_zone_result`: Episode 3-1 Hunters), the lift's who-is-inside hook (`capture.c` `hook_elev`, 0x64F3A0: Episode 3-1 elevator); `R1_VERSION` in `native/r1.h` is `0.3.2` |
| Fix release | `0.3.3` (tag `v0.3.3`, NOT a pre-release, Latest once published) | PREPARED 2026-12-06, NOT published (needs the owner's word); branch `rel033` (from `rel032`): the story's equip of the Genesis no longer starts the second human's split exchange (`scan1.h` `sc_cur_sample`, `scan1.c` `cur_pass` / `unit_in_genesis_s`: Episode 1-3, issue #3); `R1_VERSION` in `native/r1.h` is `0.3.3` |
| Feature release | `0.3.4` (tag `v0.3.4`, NOT a pre-release, Latest once published) | PREPARED 2026-12-11, NOT published (needs the owner's word); branch `rel034` (from `rel033`): the Campaign page's "Episode Select" row and screen (`native/episel1.h` model, `menu.c` glue, `lobby1_text.c` texts, `warp.c` episode record override `warp_episode_arm`); `R1_VERSION` in `native/r1.h` is `0.3.4` |
| Fix + feature release | `0.3.5` (tag `v0.3.5`, NOT a pre-release, Latest once published) | PUBLISHED 2026-12-13 (v0.3.5, Latest; public commit 9a609ec; zip sha256 85c4e964..., setup 98e6e1e8..., Steam DLL 268bfc05...); branch `rel035` (from `rel034`): the roller shutter uOMShutterBill joins the two-person door list (`interact1.h` `ia_is_door2p_vt`, port entry), Episode Select change places (`episel1.h`, `menu.c` `eps_commit_role`) |
| Fix + feature release | `0.3.6` (tag `v0.3.6`, NOT a pre-release, Latest once published) | PUBLISHED 2026-12-22 (v0.3.6, Latest; public commit e89e84d; zip sha256 f1802618..., setup c4933910..., Steam DLL 02da3411...); branch `rel036` (from `rel035`): the 3-1 list-assert crash (`elist1.h`, `capture.c` `el_clear_unit` / `hook_eli`), the Campaign Lobby (`episel1.h`, `overlay.c` `draw_campaign`, `menu.c` `eps_back_try`), the lab-only soft-correction glide (`puppet1.c` `p1_glide_step`, off by default); `R1_VERSION` is `0.3.6` |

Rules: never publish a full release with a version below `0.1.0`; never mark `v0.1.0` or higher as a pre-release while it should reach players; no "RC" wording anywhere (title,
notes, tag message, README). Both players need the same package: the network hello carries the mod version (`R1_VERSION`) and refuses another one with a reason; a release that
changes a message layout also bumps `CP_PROTO_VERSION` (`native/coop_proto.h`).

## 0.3.5 (fix + feature release; published 2026-12-13)

- **Number:** `0.3.5`: branch `rel035` of the lab (worktree `work\wt-rel035`, never pushed) from `rel034` d8f50f0. `R1_VERSION` is `0.3.5`; `CP_PROTO_VERSION` stays 4 (no new message). New game address: the vtable `0x01037BA0` of `uOMShutterBill` (`port/b2019-0223.json`: `0x1037BA0` -> `0x103BFF0`).
- **Package and checks:** see `lab\publish-0.3.5-checklist.md`.

## 0.3.7 (network fix release; published 2026-12-26, v0.3.7, Latest)

- **What:** guest walk after the story's "wait" lock, smooth correction of the partner (on by default, `REV1_GLIDE=0` off), partner's turns with keyboard and mouse on the receiving PC, Downed / revive from the pause menu, Remove partner during a game, start kit for Episode Select New Game starts (episodes 4, 5, 7, 8, 9, 11), second-session input, repeated session-end message, slow "Join game". Protocol 5, unchanged.
- **Assets (SHA-256):** zip `3b6df00cceae191422b4208611c057608999e60ff8822019ceadeee167c481c5`, setup `7838cb88f6e4a61bbef22bc4bb720352984b68d069e578c406cb5a3bdd9d3b1a`; DLL `a80f7bca...` (Steam), `bb8b17a4...` (older build).
- **After publishing:** update from the real feed 0.3.6 -> 0.3.7, 6 of 6.
- **Not verified:** see the release notes (grab, normal playthrough, real internet link, human eye on motion).

## 0.3.6 (fix + feature release; published 2026-12-22)

- **Number:** `0.3.6`: branch `rel036` of the lab (worktree `work\wt-rel036`, never pushed) from `rel035` 5cfbb64. `R1_VERSION` is `0.3.6`; `CP_PROTO_VERSION` is **5** (0.3.5 was 4): the PAD relay moved to ENet channel 2 and the WORLD relay to channel 3 (issue #5 claim 5), `CP_PROTO_MIN` 5, both players must update. Port table (`port/b2019-0223.json`): the list insert / erase (`0x6A70D0` -> `0x6A7F60`, `0x8AF920` -> `0x8BE600`), the list vtables (`0x100EBC8` -> `0x1069E3C`, `0xFEAC00` -> `0xFEEC00`) and the menu.c byte array line.
- **Package and checks:** see `lab\publish-0.3.6-checklist.md`.

## 0.3.4 (feature release; prepared 2026-12-11, not published)

- **Number:** `0.3.4`: branch `rel034` of the lab (worktree `workwt-rel034`, never pushed) from `rel033` 7623e6b. `R1_VERSION` is `0.3.4`; `CP_PROTO_VERSION` stays 4 (no new message: the host's story start already sends the section's start triple). No new game address: the episode record lookup 0x726B70 is already in `port/b2019-0223.json`, the AddItem of the Campaign page (0x82A590) too.
- **Episode Select (owner request 2026-12-10, tester idea 2026-12-07):** a second native row on the Campaign page (Title bank messages 40 / 41, label and help), a screen drawn by the lobby's overlay (model `episel1.h`: Episode Off / 1..12, Equipment = the stock rows the page has, Start / Done). Start arms `warp_episode_arm(0x91EE0100)` (a detour of the episode record lookup by scene id, swapped while armed, disarmed when the section has loaded / the Campaign menu is left / co-op goes off) and then presses the chosen stock row through the game's own input (keyboard Enter or pad A on the first pad, whichever confirmed the screen: a direct call of the decide handler wedges the rows that open a sub page). The game itself asks the confirm question, the save slot and the difficulty. Co-op save only, solo save never written. Network: host chooses, guest read-only, follows by the existing start triple. `REV1_EPSELECT=0` removes the row.
- **Not changed:** Parker's melee weapon (Episode 10-1 split, second player as Parker: the pack holds uWpKnfParker, the game's own axe of that Parker, as the stock start gives it; the tester's video shows the axe on him; no mod fault found; investigation notes in `notes/release-034-prep.md`).
- **Package and checks:** see `labpublish-0.3.4-checklist.md`.

## 0.3.3 (fix release; prepared 2026-12-06, not published)

- **Number:** `0.3.3`: branch `rel033` of the lab (worktree `work\wt-rel033`, never pushed) from `rel032` e9459f1. `R1_VERSION` is `0.3.3`; `CP_PROTO_VERSION` stays 4 (no new message). No new address: `port/b2019-0223.json` unchanged.
- **Episode 1-3 Genesis (tester, issue #3):** the story's AddWeapon + equip leaves the second human's bag current slot (+0xD4) at 14 (the Genesis); the old enter rule took that for his own use (`p2_hold = hold button || cur == 14`) and the leave rule (`unit_in_genesis`: cur == 14 or the aim state) never ended it. The first human's pad context stayed on the other slot for the exchange's whole life (his action button dead, both halves swapped). Now: hold schemes (0 / 1, keyboard) = the hold button starts it and only the Genesis aim state keeps it; toggle schemes (2 / 3 / 5, `FUN_00888780`, the game's logical button bit 4 of `Pad[user]+0x15C` = D-pad up) = the Genesis in his hand counts only if his own toggle press put it there (`sc_cur_sample`: a press within 600 ms of the change; a first sight of a bag or a change with no press = the story). Log line `split: the second human's bag now has the Genesis in his hand ...`. Lab: the 1-3 warp, `scan status`, `scan enterin`, `bag <slot> equip e`, `w32` on PadData+0x10 (the scheme).
- **Not changed:** Parker's melee weapon (investigation only), the four 0.3.2 carry-over items.
- **Package and checks:** see `lab\publish-0.3.3-checklist.md`.

## 0.3.2 (fix release; prepared 2026-12-04, not published)

- **Number:** `0.3.2`: branch `rel032` of the lab (worktree `work\wt-rel032`, never pushed) from `rel031` 70dd922. `R1_VERSION` is `0.3.2`; `CP_PROTO_VERSION` stays 4 (no new message).
- **Episode 2-1 help-up (tester, issue #3):** the scene's `FsmLockPlayer` locks both humans and its camera starts about 1 s later; the split view's unlock rule (`lock_pass`) lifted the second human's lock inside that second, so the scene's motion 3861 was overwritten by his idle and the script's `mPcsIsMotionEnd` wait never ended. `ck_unlock_wanted` takes the lock's age (`CK_LOCK_GRACE_MS` 3000); the walk arrival rule waits 20 s and places him only when near (350 u) or at the time-up. Lab switch: `cap mtrace` (motion log).
- **Episode 3-1 Hunters:** the story's zone test is `mEventCollisionHitPlayer == 4` (Parker's class bit); `ia_zone_alias` added the other human's class bit (4 -> 12). `ck_zone_result` (`capkeep1.h`) with the zone's own class mask (`ia_zone_mask`, shape + 0xBC) keeps the single class of a one-class zone.
- **Episode 3-1 elevator:** `FUN_0064F3A0` (who is inside, `uTerragrigiaElevator + 0xFC8`) tells player from partner by the unit's kind (+0xE30 == 2); `capture.c` `hook_elev` sets the second human's kind to 2 around the call (`cap ia elev 0|1`).
- **Port table:** new address 0x64F3A0 -> 0x64FFD0 in `port/b2019-0223.json` (the older build's function with the same shape; its 12 prologue bytes also match 0x657A80, which is a different function).
- **Not changed (not reproduced):** the 3-1 start door, the 2-2 double-door prompt, the second player's Genesis button with the knife, break-free from a grip; see the release notes.
- **Package and checks:** see `lab\publish-0.3.2-checklist.md`.

## 0.3.1 (fix release; prepared 2026-12-03/04, not published)

- **Number:** `0.3.1` (single-digit scheme): branch `rel031` of the lab (worktree `work\wt-rel031`, never pushed) from `rel030` 3af2188. `R1_VERSION` is `0.3.1`; `CP_PROTO_VERSION` stays 4 (no new message).
- **Jessica helps Chris up (tester, issue #3):** the tail of the demo `21_060_0_main` (not a prompt): the story's `PcsMainCharacterMove` (0x770750 start / 0x770970 update / 0x770a60 end) walks the partner with the AI mover (unit + 0x1630, goal at mover + 0x3E0, arrival flag mover + 0x150 bit 7) and waits for `0x6B1D10(unit, end range)`; with the end range 0.0 the engine answers true only from the mover's own flag. The mod refuses the story's `setKind(2)` on the second human (`hook_setkind`), so the mover never runs and node n42 (move chara 1 to (5554,-1837,1642)) waits for ever. Fix: `native/capture.c` `hook_arrived` (hook of 0x6B1D10, its only caller is 0x770a3d): for a captured human whose story walk was refused (`th_t0`), arrived when within 250 units of the mover's goal or after 8 s (`cap arrive 0|1`).
- **Low-health look:** the second HUD set already draws the stock blood for him (its `uGUI_Damage` child follows his vital object, unit + 0x1364); `d3d.c` `p2fx_draw` no longer draws the red vignette, and the grey is the stock first-player matrix (diagonal 0.4863, off-diagonal 0.2568, constant: log `hudfit: stock low-health grey`) by an own pass (`p2fx_desat`: StretchRect of the viewport into a render-target texture + a ps_2_0 compiled at run time with d3dcompiler_47.dll) run in-frame at his first GUI draw (`p2fx_inframe` from `hf_SetVSC`); fallback: the old grey wash in Present. `split p2fx 0|1`, env `REV1_P2FX_DBG=1` (lab).
- **Port table:** the new game address 0x6B1D10 is in `port/b2019-0223.json` (-> 0x6B2CA0: the same function, the unique match of its 23 code bytes in the older exe); the colour constant 0x909090 is in `ignore_values`; the D3D code uses device slots only. The older build's walk hook was not run live.
- **Package and checks:** see `lab\publish-0.3.1-checklist.md`.
- **Story walk also places him (SD DOOR, 2026-12-04):** `hook_arrived` writes the goal into the human's position (teleport byte [[unit+0xE88]+0x2B4] = 1, +0x40..0x48, +0x4C = 0, velocity [mover+0x2B8] = 0) when it answers 'arrived'. Without it the demo `92_039_0` (9-2, scenario flags 37409 / 37410, Genesis hint scene: n4 walk of chara 1 to (313.5,-1250,1787.9), then n11 Transfer + motion with mIsIgnoreMove) sent the second human sliding along his heading at ~1500 u/s for the whole scene (lab SD DOOR failed three times); the lab SD slot now marks 37409 seen before the DOOR step (`SD_PRESEEN`, default 1).
- **Full-screen GUI quads (owner 2026-12-04):** `d3d.c` `hf_DP` (DrawPrimitive hook, slot 81): while the last register 10 was a half's GUI projection (`hf_g10 == 1`) a strip of 2 triangles whose first 4 vertices (vertex buffer read-only lock) span about 1280 x 710..730 units (the damage blood / choke quads, +-640 x +-360) is drawn with register 10 as the engine set it (`hf_o10`, the GUI space on the WHOLE viewport) instead of the HUD box (`hf_s10`), then the box is restored. `split guifull 0|1`, env `REV1_GUIFULL=0`; lab `split guidraw N` logs N GUI draws (viewport, texture, shaders, vertices). Not changed: the Genesis scanner frame and the sniper scope (not full-screen quads), a single screen.
- **Not done:** ultrawide (not reproducible on the test PCs: the back buffer is the game's config.ini 1280x720), the scanner / scope boxes, see the release notes.

## 0.3.0 (fix release; PUBLISHED 2026-12-03)

- **Number:** `0.3.0` (single-digit scheme, owner 2026-12-02: no 0.2.10): branch `rel030` of the lab (worktree `work\wt-rel030`, never pushed) from `rel029b`. `R1_VERSION` is `0.3.0`; `CP_PROTO_VERSION` stays 4 (no new message: the pmot tags 64 + index and the record's `ry` use existing fields; the hello refuses another mod version anyway).
- **Exit crash (owner's two crashes, 0.2.7 and 0.2.9, `steamclient.dll`):** found by a real Steam pair (host account on the N100, guest account on the main PC): the net thread (`coop_net.c`, threaded = 1) kept calling `NetworkingMessages002` slot 1 (`ReceiveMessagesOnChannel`) while the game ran `SteamAPI_Shutdown` at exit (the owner's route: Quit). `native/steam.c` hooks `SteamAPI_Shutdown` through the IAT and `ExitProcess` (`proxy.c` `r1_on_exit`): `net1_exit_once` closes the link, leaves the lobby and joins the net thread first; `cst_real_mark_down` makes every later real-Steam call return at once. The crash handler logs the crashing thread and the return chain through every module. No game address is involved: the port table is unchanged.
- **Partner animations:** `native/pmot1.h` / `pmot1_game.inc`: every lower state of the game's table (0x1137498, 72 entries, `notes/motion-catalogue-030.md`) that plays a motion of its own is mirrored by its index (tag 64 + index): 1, 7..49, 59..61, 68..71 (7..16 traversal and 61 / 68..71 are new, the traversal states were behind `world set pmtrav` before and never ran). Lab commands: `world pmreq <index>` (the own human is asked for that lower state on the logic thread), `net pad aimlog <ms>`.
- **Vertical aim:** `native/puppet1.c` `p1_ry_from_rot`: the sender's processed right stick Y (unit + 0x1144) goes as `ry` of a world-frame record (keyboard / mouse senders; a pad sender's stick was replayed already), the receiver keeps it.
- **Package and checks:** see `lab\publish-0.3.0-checklist.md` (hashes, the offline results, the package proof on the test PCs).
- **Not run before the release:** see the "Known limits / not verified" list of the release notes (the slope of Episode 2-1 was not located, the other two-person doors, item use, the swim actions, real hardware, the 0.2.9 list).

## 0.2.9 (fix release; PUBLISHED 2026-12-02)

- **Number:** `0.2.9`: branch `rel029b` of the lab (worktree `work\wt-rel029b`) = `rel029a` (the issue #3 work: crash, 2-2 Parker, HUNK's doors, two-person doors, carry of ammunition / herbs, the model near the first player, the sound listener, the second player's low-health cue, revive rules) + the Campaign-menu row, the version, the b2019 port table, the installer texts. `R1_VERSION` is `0.2.9`; `CP_PROTO_VERSION` stays 4 (one added world message `CP_W1_D2P` = 31 for the two-person door; older peers ignore it, the hello refuses another mod version anyway).
- **Co-Op Play row (owner decision 2026-12-02, tester's request in issue #3):** `native/menu.c` adds the row to the CAMPAIGN page (the page's own AddItem, label ids 0x12 / 0x13 / 0x10 / 0x11 / 0x14 = Continue / Load Game / New Game / New Game+ / Select outfit; a page whose stock rows are all of these, New Game among them, is the Campaign page; the row is placed under the last stock row with the page's own spacing, 30 units for a page with one row); the main page gets no row any more. The ready gate (a network link that waits for the partner) holds the story rows of the Campaign page (Continue / Load Game / New Game / New Game+), not the main page's Campaign row: the lobby is inside the Campaign menu now. Two parts: the decide handler detour (`hook_act`) and, because New Game with an autosave opens the game's question and the difficulty page WITHOUT the decide handler (found in the first pair run), `gate_blocks_confirm`: while the gate holds and the cursor is on a story row, Enter / A of pad 1 or 2 freezes the page and the manager update for that frame. The first decides of a session are logged (`menu: decide page ...`, 40 lines) for questions of that kind. F6 / BACK work from every title page as before. The label and help texts (13 languages) are the same. The installer texts (`tools/coop-texts.ps1`) say "Campaign, then Co-Op Play" in all 13 languages. Offline: `tests/test_menu.c` (sizes 1 .. 5 of the Campaign page, the main page and foreign pages get nothing, the gate on the story rows).
- **Older build (`port/b2019-0223.json`):** new address literals of this version: the three functions of the LAB prompt-manager probe (`0x6A7C20`, `0x6B3350`, `0x78EEA0`, mapped by the compat function map: exact matches), the two-person-door DTI and vtables (`0x1175FA4` -> `0x117BFA4`, `0x1037950` -> `0x103BDA0`, `0x103792C` -> `0x103BD7C`: the rule of the neighbouring entries and the compat address votes), the sound pointer `0x11E0A34` -> `0x11E6A34` (354 votes); IDENTITY entries (the older image holds other bytes there, so the byte checks fail and the feature stays off): the camera fade of the second player (`0x6CCC07`, `0x6CCC08`, `0x4A24A0`) and the second sound listener (`0x9FE240`, `0xA01980`, `0xA05F10`, `0x109AA50`). Two colour constants are in `ignore_values`; the line numbers of four byte arrays (`rolebarrier1_game.c`, `menu.c`) moved with the sources: re-check them (`python tools/portgen.py port/b2019-0223.json <dir>` must print no problem) after every edit of those files.
- **Package and checks:** see `lab\publish-0.2.9-checklist.md` (hashes, the offline results, the package proof on the test PCs).
- **Not run before the release:** see the "Known limits / not verified" list of the release notes (real hardware, two real players, 1080p / ultrawide, the real story ways of the 2-2 reunion and the 1-3 doors, a real grab, melee prompt, custom parts at the item box, the carry of resources over the network, hearing the sound change).

## 0.2.8 (fix release; PUBLISHED 2026-12-01, v0.2.8, Latest)

- **Number:** `0.2.8`: branch `rel028e` of the lab (worktree `work\wt-rel028e`) = `rel028d` (dccf9f3) + this documentation and the port table. `rel028d` contains `rel028c` and `rel028b`, which contain `fix028` (ffe0f00: the second player's `uWeaponBox` in 9-2, the kneel revive pose `0x134` / `0x133`, the strip of the solo story segment). `R1_VERSION` is `0.2.8`, `CP_PROTO_VERSION` stays 4 (the STATE fields `aim` / `aimv` / `elev` and the PMOT tags are reused; an older peer ignores them, but the hello refuses another mod version anyway).
- **What is in it (the full list with the proof level of each item is `notes\releases\relnotes-rev1-028-github.md`; the lab notes are `notes\rel028b.md`, `rel028c.md`, `rel028d.md`, `release-028-prep.md`):** `ia_busy` (`native/interact1.h`, `capture.c ia_scan`), the ground weapons list `sArrange +0x94`, `split greyfix` (`d3d.c hf_SetPSC`, `split.c split_view_danger`), `split menuworld` (`split.c menu_world_frame`, `downed1_protect`), `cap kbx scheme` (`capture.c`), the network STATE facing + heading loop (`puppet1.c`, `puppet_game.c`), the by-index lower-state mirror (`pmot1.h`, `pmot1_game.inc`), the sIDCockpit pointer fix of the pause flag, `native/hunk2_game.inc` (HUNK made in the middle of a section; `#include`d by `world1_game.c`, it is NOT in the `.c` list of `native/build.sh`: `lab/export_public.sh` exports every committed file, so the public tree has it).
- **Older build (`port/b2019-0223.json`):** the port build needs every game address literal of the sources in the table, else `tools/portgen.py` fails. Added for this release: the eight engine functions of `hunk2_game.inc` (`0x8E1190`, `0x8A2D60`, `0x8A2CA0`, `0x8A2C30`, `0x8CB0E0`, `0x9B51D0`, `0x9B4F00`, `0x467120`) as IDENTITY entries on purpose: the older image holds other code at those addresses (checked in `work\compat\old.bin`: the first 8 bytes differ from every signature of `hk2_sig_check`), so the byte check fails and HUNK stays OFF on the older build (the solo parts keep the whole view and the strip); they are NOT mapped to the older build's real functions (the compat function map has exact matches for them, but that would turn an untested feature on). `0x117A914` (the DTI of `AboutFaceState`, `pmot1.h`) -> `0x1180914`: the data shift +0x6000 holds for all neighbouring DTIs of the table and for the compat vote; NOT run on the older build. Every other new feature of 0.2.8 is "not run on the older build" as well (the notes say so).
- **Package:** `work\dist-028e` (zip, setup exe, `dll-public\dinput8.dll`, `dll-public\dinput8-b2019-0223.dll`), hashes in `lab\publish-0.2.8-checklist.md`. The earlier `work\dist-028` / `dist-028b` (fix028 only) are superseded and must not be published.
- **Published 2026-12-01:** public commit 70a1988 (one export commit, noreply identity), tag/release `v0.2.8` (full release, not pre-release, not draft). Asset digests as published: zip `e5d10542dbf9e4db068948503c7b9ec85a3f2d7372609cd7725412e40952ac45`, setup exe `ceab1166dffb63b06ed04d58ec5476e5e1c138a07e2da17fa40f811456f89dcc` (Steam DLL `fc2de899...`, b2019 DLL `47ddfafc...`). Checks after publishing: `releases/latest` = v0.2.8; `tests	est_installer.ps1 -Online` 320 of 320; `tests	est_update_real.ps1` 36 of 36; the self-update rehearsal 0.2.7 -> 0.2.8 (8 of 8) ran before publishing against a local feed. Issues #2 and #3 answered. The hub PR and the install into the owner's Steam copy are not done yet.
- **Release steps (the lead, after the owner's word):** `lab\publish-0.2.8-checklist.md` (the steps of "Full release" below with `0.2.8`); the notes body is `notes\releases\relnotes-rev1-028-github.md` (English, then Russian after the `---` line: the same body goes into the release). After publishing: the checks of step 7 and the real-feed update 0.2.7 -> 0.2.8 (step 8), then a commit that adds the hashes and the checks to this file.
- **Not run before the release:** see the "Not verified" list of the release notes (real hardware, two real players, the older build, 1920x1080 for the new parts, the real story triggers of the solo parts).


## 0.2.7 (split-screen release; prepared 2026-11-26, not published)

- **Number:** `0.2.7`: branch `rel027y` of the lab (worktree `work\wt-rel027y`) = the published 0.2.6 (`rel026` 772c0d2) + `rel027` (kbpad pad assignment, issue #2 diagnostics and repeat guard) + `rel027h` (HUD at 1080p, item screen and scanner in the player's half, the unit-owner rule for prompts) + `pausenative` (the Co-Op page of the game's pause menu, the title label) + `rel027p` (the release of a locked second player) + `rel027t` (pad aim curve and Options sensitivity, free ammunition) + `rel027u` (the chapter 2 descent) + `rel027s` (the second player's rifle scope) + `rel027y` (the torch on by default, the NPC collision mirror) + `rel027z` (the owner's findings on the first 0.2.7 package: documents and examine in the opener's half, the second player's scanner exchange timing and camera targets, the chapter 2 descent camera and the 45 s grace). `CP_PROTO_VERSION` stays 4 (the network messages are unchanged; two places of the network code let the host change the Downed / revive rule while playing); `R1_VERSION` is `0.2.7`: 0.2.6 and 0.2.7 refuse each other at the hello (version string), the shortcut updates 0.2.6 by itself.
- **Same package layout as 0.2.5 / 0.2.6:** `revelations-coop-0.2.7.zip` with `files\dinput8.dll` (the supported Steam build and the third build B90005AF with the Steam layout) and `files\coop\variants\dinput8-b2019-0223.dll` (the older build, generated by `tools\portgen.py` from `port\b2019-0223.json`, which got 34 more addresses and one array line for the new code: `lab\compat\addport.py`, the pairs from the function map of `work\compat`, the vtables by `lab\compat\vtfind.py`; none of it was run on the older build). The exe gate, `tools\variants.json` and the installer's consent window are unchanged.
- **Release steps (the lead, after the owner's word):** the steps of "Full release" below with `0.2.7`; `lab\export_public.sh` (without `DRYRUN`) puts the export into `pub\`, the public README is `lab\pub-README.md`, the notes body is `notes\releases\relnotes-rev1-027-github.md` (English, then Russian after the `---` line: the same body goes into the release). After publishing: the checks of step 7 and the real-feed update 0.2.6 -> 0.2.7 (step 8), then a commit that adds the hashes and the checks to this file.
- **Title label and the pause page:** the label text is built from `R1_PRODUCT`, `R1_VERSION` and `R1_URL` in `native/r1.h` (one constant, no second literal); the pause page's first row shows the same text.
- **Not run before the release:** see the "Not verified" list of the release notes (real hardware, two PCs, other resolutions, the older build, the player's exact story spot).

## 0.2.5 (compatibility release; published 2026-11-21)

- **Number:** `0.2.5`: the 0.2.4 code (fix024) plus the compatibility work of the branch `compat-rev1`, merged on `rel-025` (worktree `work\wt-rel025`). `CP_PROTO_VERSION` stays 4 (network unchanged), `R1_VERSION` 0.2.5: 0.2.4 and 0.2.5 refuse each other at the hello (version string), the shortcut updates 0.2.4 by itself.
- **One package, two DLLs:** `revelations-coop-0.2.5.zip` holds `files\dinput8.dll` (the supported Steam build) and `files\coop\variants\dinput8-b2019-0223.dll` (the older build, generated from the same `native\` by `tools\portgen.py`, built by `native\build_port.sh`, kept in the export by `lab\export_public.sh`). The installer (`tools\installer.ps1`) hashes rerev.exe and looks the hash up in `variants.json` (also in `native\variants.h`, generated by `tools\gen_variants.py`, checked by a test): supported -> `dinput8.dll`, ported -> the variant DLL, anything else -> the window "Install anyway on an untested game version?" (13 languages, `tools\coop-texts.ps1`); a yes writes `coop\anyexe.txt` (hash and date) and installs the supported DLL, whose every patch checks its bytes first. `-Quiet` never asks (error with the hash) unless `-AcceptUntested`.
- **The supported-build DLL is not byte-identical to 0.2.4's** (the proxy's gate, the variant table and the version changed); its behaviour on the supported exe is what the regression rows of `lab\publish-0.2.5-checklist.md` compare. The old-build DLL is a separate file; the porting method and the address table are in `notes\compat-oldbuild.md` / `compat-oldbuild-table.md` (private) and `port\b2019-0223.json`.
- **Network tag:** both builds send the supported build's tag (`CP_REF_BUILD`), so a supported-build PC and an old-build PC can join each other; an exe the user allowed by consent sends its own hash and is refused by a PC of another build.
- **Caveat everywhere (README, release notes, installer window):** "A licensed copy is recommended; on other versions stable work is not guaranteed."
- **Before publishing:** `lab\publish-0.2.5-checklist.md` and the owner's word; the update feed is the same GitHub `releases/latest` (0.2.4 -> 0.2.5 is a plain version increase; the 0.2.4 launcher runs the 0.2.5 installer from the zip, which already holds the variant logic).

## 0.2.4 (fix release; published 2026-11-21)

- **Number:** `0.2.4`, player reports #1 (network, keyboard / mouse: "characters teleport, nothing synced"; the address field: Backspace) and #2 (split screen, Episode 1 after the scene 11_10c_0: open, not reproduced in the lab; `notes/p2-fix024.md`). `CP_PROTO_VERSION` and `CP_PROTO_MIN` 4: a CP_PAD of a keyboard / mouse player ends with the frame byte CP_PAD_FRAME_WORLD (the records carry the world move of the human, aim, the shot pulse, run); a gamepad player's CP_PAD is the protocol-3 packet byte for byte. 0.2.3 and 0.2.4 refuse each other at the hello (version string and protocol).
- **Published:** tag `v0.2.4` (full release, Latest at that time) on public commit `6a2a01f`, 2026-11-21. Assets: `revelations-coop-0.2.4.zip` sha256 `79cdb75b...`, `revelations-coop-setup-0.2.4.exe` sha256 `24317b13...`, `dinput8.dll` in the zip `3cf041a3...` (the DLL of the final regression).
- **Checks after the publication (2026-11-21):**
  - The release is neither a draft nor a pre-release, and each asset's `digest` equals the local SHA-256. `releases/latest` = `v0.2.4`.
  - `tests\test_installer.ps1 -Online`: 286 of 286.
  - The real update through the real feed (no `-Feed`) on a stand-in folder: the published 0.2.3 launcher logged `installed 0.2.3, latest v0.2.4`, `downloaded 809352 bytes`, `checksum ok 79CDB75B...`, `installer exit 0`; `version.txt` read 0.2.4 and the installed `dinput8.dll` was `3cf041a3...`. A second start installed nothing. The uninstall put the stand-in back byte for byte (19 of 19).
- **Before publishing:** `lab\publish-0.2.4-checklist.md`.

## 0.2.3 (fix release; published 2026-11-18)

- **Published:** tag `v0.2.3` (full release, Latest) on public commit `ca6112d`, 2026-11-18. Assets: `revelations-coop-0.2.3.zip` sha256 `f0916859...`, `revelations-coop-setup-0.2.3.exe` sha256 `0794e716...`, `dinput8.dll` in the zip `7677b4bd...` (the DLL of the final regression).
- **Checks after the publication (2026-11-18):**
  - The release is neither a draft nor a pre-release, and each asset's `digest` equals the local SHA-256. `releases/latest` = `v0.2.3`.
  - `tests\test_installer.ps1 -Online`: 286 of 286.
  - The real update through the real feed (no `-Feed`) on a stand-in folder: the published 0.2.2 launcher logged `installed 0.2.2, latest v0.2.3`, `downloaded 786436 bytes`, `checksum ok F0916859...`, `installer exit 0`; `version.txt` read 0.2.3 and the installed `dinput8.dll` was `7677b4bd...`. A second start installed nothing. The uninstall put the stand-in back byte for byte.
- **Number:** `0.2.3`, split-screen fixes of a player's report (2026-11-17): the second player's shots missed (his shot ray was built from the first player's camera:
  `native/aimray1.h`, the three loads of the camera root in FUN_005EBC10 / FUN_005EE350 / FUN_005EFAC0 call a stub that hands his weapons a stand-in root with manager 1 and
  viewport 2's size) and cutscenes stayed split (`native/split.c` scene rule: the movie player's state, a scene-manager slot running a `demo\` resource together with the
  event camera of manager 0; 400 ms hold, 240 s cap per cutscene slot). The exe+1396 guard (`native/guards1.h` EXIT) is written while a split screen is up.
  `R1_VERSION` = `0.2.3`; 0.2.2 and 0.2.3 refuse each other in a game by the hello's version string, with the reason. `CP_PROTO_VERSION` stays `3` (network unchanged).
- **Before publishing:** `lab\publish-0.2.3-checklist.md` (the release-DLL regression slot by slot) and the owner's word.

## 0.2.2 (fix release; published 2026-11-15)

- **Published:** tag `v0.2.2` (full release, Latest) on public commit `5f5fc9b`, 2026-11-15. Assets: `revelations-coop-0.2.2.zip` sha256 `efc74c06...`, `revelations-coop-setup-0.2.2.exe` sha256 `9e656a88...`, `dinput8.dll` in the zip `32af6fb6...` (the DLL of the final regression).
- **Checks after the publication (2026-11-15):**
  - The release is neither a draft nor a pre-release, and each asset's `digest` equals the local SHA-256. `releases/latest` = `v0.2.2`.
  - `tests\test_installer.ps1 -Online`: 286 of 286.
  - The real update through the real feed (no `-Feed`) on a stand-in folder: the published 0.2.1 launcher logged `installed 0.2.1, latest v0.2.2`, `downloaded 775943 bytes`, `checksum ok EFC74C06...`, `installer exit 0`; `version.txt` read 0.2.2 and the installed `dinput8.dll` was `32af6fb6...`. A second start installed nothing. The uninstall put the stand-in back byte for byte.
- **Number:** `0.2.2`: the split-screen fix of the second player's action button (`native/interact1.h`) and the network additions (`native/sf1.c` key-item flags of every episode, `native/sfobj1.h` object flags of Episodes 2-12, `native/objsync1.h` levers, `native/pmot1.h` the partner's interaction motions, `native/lid1.h` lockers / weapon boxes as a picture, `native/cut1.h` movies start together and are skipped only when both players pressed). `R1_VERSION` = `0.2.2`; 0.2.1 and 0.2.2 refuse each other in a game by the hello's version string, with the reason. `CP_PROTO_VERSION` stays `3` (the new world messages 27-30 and the session event 0x146 are additions; no message layout changed).
- **Before publishing:** `lab\publish-0.2.2-checklist.md` (the final regression on the release DLL, slot by slot, each with its positive markers) and the owner's word.

## 0.2.1 (fix release; published 2026-11-13)

- **Published:** tag `v0.2.1` (full release, Latest) on public commit `de5e123`, 2026-11-13. Assets: `revelations-coop-0.2.1.zip` sha256 `ccec18ef...`, `revelations-coop-setup-0.2.1.exe` sha256 `7bc68917...`, `dinput8.dll` in the zip `8d01f1d3...` (the DLL of the final regression).
- **Checks after the publication (2026-11-13):**
  - The release is neither a draft nor a pre-release, and each asset's `digest` equals the local SHA-256. `releases/latest` = `v0.2.1`.
  - `tests\test_installer.ps1 -Online`: 286 of 286.
  - The real update through the real feed (no `-Feed`) on a stand-in folder: the published 0.2.0 launcher logged `installed 0.2.0, latest v0.2.1`, `downloaded 738699 bytes`, `checksum ok CCEC18EF...`, `installer exit 0`; `version.txt` read 0.2.1 and the installed `dinput8.dll` was `8d01f1d3...`. A second start installed nothing. The uninstall put the stand-in back byte for byte.
- **Number:** `0.2.1`, fixes of the network game only. `R1_VERSION` = `0.2.1`; 0.2.0 and 0.2.1 refuse each other in a game by the hello's version string, with the reason. `CP_PROTO_VERSION` stays `3`.
- **Before publishing:** `lab\publish-0.2.1-checklist.md` (the final regression on the release DLL, slot by slot, each with its positive markers) and the owner's word.

## 0.2.0 (all episodes; published 2026-11-12)

- **Published:** tag `v0.2.0` (full release, Latest) on public commit `58a0d02`, 2026-11-12. Assets: `revelations-coop-0.2.0.zip` sha256 `4f11e223...`, `revelations-coop-setup-0.2.0.exe` sha256 `a29132ba...`, `dinput8.dll` in the zip `95653832...` (the DLL of the final regression).
- **Checks after the publication (2026-11-12):**
  - The release is neither a draft nor a pre-release, and each asset's `digest` equals the local SHA-256. `releases/latest` = `v0.2.0`.
  - `tests\test_installer.ps1 -OldZip work\dist-010-r17\revelations-coop-0.1.0.zip -Online`: 294 of 294.
  - The real update through the real feed (no `-Feed`) on a stand-in folder: the published 0.1.0 launcher logged `installed 0.1.0, latest v0.2.0`, `downloaded 728322 bytes`, `checksum ok 4F11E223...`, `installer exit 0`, and `version.txt` read 0.2.0. A second start installed nothing. The uninstall put the stand-in back byte for byte.

- **Number:** `0.2.0` (the first release that changes what the network game does between the sections; 0.1.x would hide that). `R1_VERSION` = `0.2.0`; the package, tag and `coop\version.txt` all say `0.2.0`.
- **How it is built in:** `native/r1.h` `#define R1_VERSION "0.2.0"`; `package.ps1 -Version 0.2.0` refuses a DLL that does not hold the string `0.2.0` (the DLL holds it as a string of its own between two zero bytes), `README-COOP.txt` and `coop\version.txt` get it from `-Version`.
- **0.1.0 -> 0.2.0 by the shortcut:** the 0.1.0 launcher (the one on the player's PC, `coop\coop-launcher.ps1`) asks `releases/latest` at the start of the game, sees a tag that parses as a higher .NET `[version]`, downloads the zip, checks it against the digest of the release JSON and runs the new installer (the protocol above: record, backup, chain).
  `tests\test_installer.ps1 -OldZip work\dist-010-r17\revelations-coop-0.1.0.zip` (the PUBLISHED v0.1.0 asset, sha256 starts `17f3348f...`, the digest recorded below) runs exactly that: ITS launcher updates a stand-in game folder to the 0.2.0 package of this tree through the local feed (268 of 268, 2026-11-11).
- **0.1.0 meets 0.2.0 in a game:** the hello carries the mod version string (`coop_session.c`: `mod_mismatch`, refusal `CP_REF_MODVER`): the host refuses the other version with the text `co-op mod X on the host, Y here: both need the same version (the Co-op shortcut updates it)` (the lobby shows it in the game's language), in both directions, before any section message is sent. So the 0.1.0 guest
  that rejects a SECTION outside Episode 1 (`ep1_only`) never gets one: nothing desyncs, a player simply updates. `CP_PROTO_VERSION` stays `3`: no message layout changed (RBM_SECTION / RBM_EPDONE are the 0.1.0 layouts; only which sections are allowed changed).
- **Before publishing:** the checklist of the full release below (the 0.2.0 version of it: `lab\publish-0.2.0-checklist.md`), `notes\allep-live.md` (verdict table), `lab\release-notes-0.2.0-draft.txt` (what is verified, what is not, what to check by hand) and the owner's word.

## Full release (every player's shortcut installs it)

A full release is what `releases/latest` returns, so the launcher of every installed 0.0.x copy updates to it at the next start. Create it only when the whole release checklist of
the plan is closed and the owner has given the word ("публикуй"); it cannot be quietly taken back once players have installed it.

Tools: `gh` is the portable one at `<workspace>\tools\gh\bin\gh.exe` with `$env:GH_CONFIG_DIR=<workspace>\tools\gh\config` (PowerShell); identity: the noreply address of the
owner's GitHub account. `<dist>` is the output folder (`work\dist-010`).

1. **Freeze:** the release branch merged, `git -C mod status --short` empty, `R1_VERSION` in `native/r1.h` is `0.1.0`; `sh tests/build.sh`, `sh tests/build_menu.sh` and
   `powershell -File tests\test_installer.ps1 -OldZip work\dist-pre2c\revelations-coop-0.0.2.zip -Online` green on that commit; `tests\test_update_real.ps1` green.
2. **Export dry run and the release DLL:** `DRYRUN=1 PUB=<scratch folder> DLL=<dist>\dinput8.dll ZIG=<zig.exe> ENET=<enet folder> TESTS=1 sh lab/export_public.sh` (exports the
   committed HEAD of `mod/`, `SRC=work/wt-<x>` for a worktree; drops `notes/`; names the lab's static-query folder without its drive path; greps for private paths, names, account
   ids, SteamIDs, any e-mail address and any "RC" wording; builds and tests the public tree; keeps its DLL).
3. `powershell -File mod\tools\package.ps1 -Version 0.1.0 -Exe -Dll <dist>\dinput8.dll -Dist <dist>` (refuses the DLL if its `R1_VERSION` is not 0.1.0). Record the SHA-256 of the
   zip, the setup exe and the DLL. Unzip the zip into a scratch folder (`unzip -t` exit 0) and grep it, the exe and the DLL with the export's pattern (only the generic
   `Users\<name>` of the collector's comments may match).
4. Install the zip (setup exe) on BOTH test PCs for the acceptance runs (outside this file: `notes\release-0.1.0-plan.md` section 6).
5. **The public commit:** `git clone https://github.com/dolbaras/revelations-coop games\re-revelations\pub` once; `sh lab/export_public.sh` (working tree in `pub\`), review
   `git -C pub diff --stat`; `git -C pub add -A`, `git -C pub commit -m "Resident Evil Revelations Co-op 0.1.0"` (with the Co-Authored-By trailer), then push `pub` main
   (`git -C pub -c credential.helper= -c "credential.helper=!'<gh.exe>' auth git-credential" push origin main`). Never push a lab branch: its history holds `notes/`.
6. `gh release create v0.1.0 --repo dolbaras/revelations-coop --target main --latest --title "Resident Evil Revelations Co-op 0.1.0" --notes-file <relnotes body> <dist>\revelations-coop-0.1.0.zip <dist>\revelations-coop-setup-0.1.0.exe`
   (no `--prerelease`, no `--draft`; the tag is made by the command on the pushed main; the notes carry the three SHA-256 and the honest scope: network co-op for Episode 1, one
   person per PC; split screen on one PC in the whole campaign).
7. Check at once: `gh release view v0.1.0 --repo dolbaras/revelations-coop --json isPrerelease,isDraft,tagName,assets` (both false, both assets there, the zip's and the exe's
   digest equal the recorded SHA-256) **and** `gh api repos/dolbaras/revelations-coop/releases/latest --jq .tag_name` prints `v0.1.0` (before the release it is a 404);
   `tests\test_installer.ps1 -Online` passes its shape check against it. Do not tell anybody before both are right.
8. Check the update on the N100 (plan H24): a test copy with the pre-release 0.0.2 installed, start the shortcut (the owner's scheduled task), see the update window, the new
   `coop\version.txt` (0.1.0) and the lobby; a second start installs nothing.
9. Tell the players. The v0.0.x pre-releases stay as they are.

**If a check fails after publishing:** take the release away at once so the shortcut stops offering it: `gh release delete v0.1.0 --repo dolbaras/revelations-coop --yes --cleanup-tag`
(or `gh release edit v0.1.0 --prerelease` first if it must stay visible), confirm that `releases/latest` no longer returns it, fix everything the failure showed, and release again
under the same version only if no player could have installed it, else under the next one.

## Pre-releases (history; for testers, never installed by the shortcut)

Pre-releases were published from `mod\` main directly (`git push origin main`, `git tag -a v0.0.N`, `gh release create v0.0.N --prerelease --title "Pre-release N (0.0.N)" ...`;
`releases/latest` stays 404). A further pre-release before 0.1.0 is not planned; if one is ever needed it uses the export of step 5 above and `--prerelease`, never `--latest`.

## Release status

Public packages so far: **pre-release 1 (0.0.1)** and **pre-release 2 (0.0.2)**, both GitHub pre-releases, and the first full release **0.1.0** (tag `v0.1.0`, `--latest`,
published 2026-11-10 from the public commit `6394f13`, an export of rev1-int `3cfa42e`; zip `17f3348f...`, setup exe `453c35dd...`, `dinput8.dll` `486dc173...`).
Checked after the publication (2026-11-10, throw-away copies, no window): `tests\test_installer.ps1 -Online` 264 of 264; the 0.0.2 launcher of a copy with 0.0.2 installed,
through the real feed (`-NoStart -NoWindow`, no `-Feed`): `installed 0.0.2, latest v0.1.0`, `checksum ok 17F3348F...8B71`, `installer exit 0`, `version.txt` 0.1.0, one shortcut,
the uninstall byte for byte back to the copy before 0.0.2; the setup exe from the release page with `-Quiet`: exit 0, the launcher then says `installed 0.1.0, latest v0.1.0`.
Not checked: the player's window path (progress window, installer window), a start through Steam, SmartScreen on a browser download.

Verified offline for 0.1.0 (2026-11-09, no game started, no window shown):
- `tests\test_installer.ps1 -OldZip work\dist-pre2c\revelations-coop-0.0.2.zip -Online`: 271 of 271 (the game-running case skipped: a lab game ran). The same test on the
  0.0.2-era installer / launcher / texts stops at the first ASI-loader case (no `winmm.dll` copy).
- `tests\test_update_real.ps1`: 38 of 38 against the real GitHub (read only): the 0.0.1 launcher updates to the published v0.0.2 through `releases/tags/v0.0.2`; this tree's
  launcher refuses that feed (a pre-release) and installs the same real entry marked as a full release (`downloaded 315009 bytes from https://release-assets.githubusercontent.com`,
  `checksum ok F2139927...0192`).
- `tests/build.sh` and `tests/build_menu.sh` green, `test_chain` 19 of 19, `ual_test` 21 of 21.
- The export dry run (`lab/export_public.sh`, `DRYRUN=1 TESTS=1`): the public tree has no `notes/`, no private path, name, account or SteamID, no e-mail; it builds and its tests pass;
  the package built from its DLL has 18 entries, all with "/", `unzip -t` exit 0, and the stub's self-test passes. The SHA-256 of the zip, the setup exe and the DLL are recorded
  when the release package is built (step 3 above); builds are not byte-reproducible (PE time stamp, debug id).

Not verified live by these tests: the installer's window with the new texts (13 languages), a real Ultimate ASI Loader next to Revelations 1, the shortcut starting the game through
Steam, the first real `releases/latest` update (only the publication shows it; step 8).
- **Published 2026-12-02:** public commit e57cab9 (one export commit, noreply identity), tag/release `v0.2.9` (full release, not pre-release, not draft, Latest). Asset digests as published: zip `c021ea650a09fde25983d061e0f128b93ed93500c3e6c5c33df313d96f7f94c0`, setup `abe0296003f1fbad0ea9e663efbb65033603976d3654a10f7b653bcd80953642`; Steam DLL in the zip `60b5eb5a6846cd5137ed42473217b63b11ffac3d3ab92956bcfdba37ff62f428`, older-build DLL `dfded9e68aad0396b47faff753635b475454895603f3c86b8e8beec457a7fa0c`. Checks after publishing: `releases/latest` = v0.2.9; test_installer -Online 320 of 320; test_update_real 36 of 36; real-feed update of the 0.2.8 package to 0.2.9 (6 of 6 checks, the second start installs nothing). Issues #3 and #2 answered.
