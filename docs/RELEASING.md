# Making a release

The program is published as a zip of the Windows build. It contains code translated from
the game (like other recompilation ports), never the ROM, the BIOS, or anything else read
from them at run time; players bring their own.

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
   ./build_win.sh <decomp> <unicorn include> <unicorn.dll dir> <SDL2 mingw dir>
   PH_PORT=<wine wrapper> python3 tools/harness/playthrough.py --out out/pt-wine
   ```
   and run the Windows exe's self-test (`ph-native.exe --selftest`) under Wine or Windows.
3. `tools/package_release.sh` writes `dist/release/Phantom-Hourglass-PC-v<version>-windows-x64.zip`.
   The name must end in `-windows-x64.zip`: the updater looks for that.
4. GitHub > Releases > **Draft a new release**: tag `v<version>` (the updater compares the
   tag with its own version), title `v<version>`, the CHANGELOG section as the notes, attach
   the zip, **Publish**.
5. Players get it from the Releases page or through Settings > Game > Updates.
