# Making a release

The program is published as two zips, the Windows build and the Linux build (and the Linux
files once more as a `.tar.gz`, for RecompLauncher). Each contains
code translated from the game (like other recompilation ports), never the ROM, the BIOS, or
anything else read from them at run time; players bring their own.

## Once: the public repository

With GitHub Desktop, signed in as the publishing account (LinkFarore):

1. Name the folder exactly like the repository, `PH-PC-Recomp`: Desktop names the
   repository after the folder.
2. Rename `dot-github` to `.github` (the issue forms).
3. Desktop > File > Options: *Accounts* shows LinkFarore; *Git* has the name `LinkFarore`
   and the noreply address from GitHub > Settings > Emails ("Keep my email addresses
   private"), ending in `LinkFarore@users.noreply.github.com`.
4. File > **Add local repository**, choose the folder; Desktop says it isn't a repository
   yet: click **create a repository** and keep the name and path it fills in (changing the
   name makes a new empty folder inside this one). No README, Git ignore *None*, License
   *None*. **Create repository**.
5. **Publish repository**: name `PH-PC-Recomp`, untick *Keep this code private*.
6. On github.com, the repository's About (gear icon): a description and the topics
   `zelda`, `phantom-hourglass`, `nintendo-ds`, `recompilation`, `static-recompilation`,
   `pc-port`. Settings > General: Social preview = `docs/images/social-preview.jpg`;
   Features: Issues on, Discussions on, Wiki off.

The in-game updater asks `api.github.com/repos/LinkFarore/PH-PC-Recomp/releases/latest`
(`UPDATE_REPO` in `runtime/src/update.c`); if the repository gets another name, change it
there before building.

## Every release

1. Set the version in `VERSION` (e.g. `0.9.1`) and add its notes at the top of
   `CHANGELOG.md`.
2. Build and check:
   ```
   ./build.sh third_party/ph && python3 tools/harness/playthrough.py --out out/pt
   ./build_win.sh <decomp> <SDL2 mingw dir>
   PH_PORT=<wine wrapper> python3 tools/harness/playthrough.py --out out/pt-wine
   ```
   and run the Windows exe's self-test (`ph-native.exe --selftest`) under Wine or Windows.
   The European and Japanese programs come from your own dumps of those cartridges:
   ```
   PH_REL=eur ./build.sh third_party/ph && PH_REL=eur ./build_win.sh <decomp> <SDL2 mingw dir>
   PH_REL=jp  ./build.sh third_party/ph && PH_REL=jp  ./build_win.sh <decomp> <SDL2 mingw dir>
   ```
   (`build/native-eur`, `build/native-jp`, `build/win-eur`, `build/win-jp`; BUILDING.md has how each
   dump is set up in the decomp checkout). Each zip holds all three programs.
3. `tools/package_release.sh` (it needs all six programs built) writes `dist/release/Phantom-Hourglass-PC-v<version>-windows-x64.zip`
   and `...-linux-x64.zip` (the Linux build, stripped, from `build/native`). The Windows name must
   end in `-windows-x64.zip`: the updater looks for that. It also writes `...-linux-x64.tar.gz` (the
   Linux files again, for RecompLauncher, which takes a tarball on Linux). Attach all three to the
   release. Each holds `recomplauncher.json` (copied from the repo's top folder) next to the program. The
   Linux program needs the glibc of the machine it was built on or newer (built on Ubuntu 24.04:
   2.38); say so in the notes if that changes.
4. GitHub > Releases > **Draft a new release**: tag `v<version>` (the updater compares the
   tag with its own version), title `v<version>`, the CHANGELOG section as the notes, attach
   the zip, **Publish**.
5. Players get it from the Releases page or through Settings > Game > Updates.
6. Check `.recomp.json` at the top of the repository (read by recomp.board,
   https://recomp.fyi/spec). Keep it true: change `status` when the project's state changes
   (`released` while public builds are maintained, `paused` if work stops, `complete` when no
   more work is planned), and `notes`, `help` and `targets` when they no longer fit (for
   example a Linux download). A stale file is worse than none.
