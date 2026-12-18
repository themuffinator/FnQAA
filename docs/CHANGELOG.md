# Changelog

This is the player-facing release-note queue for the next FnQAA release, kept
the way FnQL keeps its own (`scripts/changelog.py`, `scripts/manual_release.py`).

Add short user-facing entries under `Unreleased` as changes land, in the
category that fits. The release notes publish this queue as written:
`Highlights` entries lead, then every other entry under its category. Write
each entry as a complete sentence for players and server operators; indent
wrapped lines so they stay part of the entry. If `Highlights` is empty, the
first entry of each category is promoted. When a release needs editorial
control, add curated notes under [`releases/`](./releases/README.md). Highlights
made from the commit subjects are used only when this queue is empty. After a
published release, the release workflow resets `Unreleased` for the next
cycle (`python scripts/changelog.py clear-unreleased`).

## [Unreleased]

### Highlights
- The menus' and HUD's button prompts now show the device you are using:
  keyboard keys, mouse buttons, or a PlayStation or Nintendo pad's own
  buttons, drawn in the game's style; an Xbox pad keeps the original look.
  In a game they show your own key bindings, and `qaa_inputGlyphs` can fix
  them to one device (`retail` for the original Xbox prompts).

### Compatibility
- _None yet._

### Rendering and Display
- _None yet._

### Audio
- _None yet._

### Builds and Packaging
- Replaced the Python/CMake/Visual Studio setup scripts in releases with a
  native `fnqaa-setup` executable and prebuilt clean-room `qaa_guest_runtime`
  and `XenonRecomp` binaries: players now drop their XBLA package or zip in
  the release folder and run `fnqaa-setup` once with no Python, Git, CMake,
  or Visual Studio required (a portable Zig compiler is fetched and SHA-256
  verified automatically on first run if no compiler is present).

### Fixes
- Fixed Campaign and single-player matches stalling in first-person view after the end-of-match camera spin when running above 60 FPS: Match Results now opens reliably, the intermission camera orbits at the original 60 deg/s speed instead of scaling with PC framerate, and dismissing Match Results in Campaign now proceeds to the Course Results screen and restores local game settings.

### Documentation and Tooling
- _None yet._
