# Releasing RGS-DAW

1. Set the version in `project(RGS_DAW VERSION x.y.z ...)` in the root
   `CMakeLists.txt` and merge that to main.
2. Tag main and push the tag: `git tag vx.y.z && git push origin vx.y.z`.
3. The Release workflow builds, tests and packages on all three systems and
   publishes a GitHub release with:
   - `RGS-DAW-x.y.z-linux-x86_64.AppImage`
   - `RGS-DAW-x.y.z-macos.dmg` and `RGS-DAW-x.y.z-macos.zip` (universal: Apple
     Silicon and Intel, macOS 12+)
   - `RGS-DAW-x.y.z-windows-x64.zip` (Visual C++ runtime included)

A tag that doesn't match the project version fails the workflow before
anything is built.

The packages aren't signed yet. macOS warns on first open (right-click >
Open), Windows SmartScreen warns ("More info" > "Run anyway"). The release
notes say so.

The packaging scripts live in `packaging/`. Any push that changes them (or
the workflow, or the presets) builds the packages without publishing, as
artifacts of the Packages workflow run. To build them by hand from any
branch: Actions > Release > Run workflow.

The Linux AppImage includes the Windows-plugin bridge; it runs Windows
plugins when the system has the pinned Wine. Native plugin hosting on macOS
and Windows is in progress.
