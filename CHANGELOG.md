# Changelog

All notable changes to Way Vibrance are documented here. Format based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), versioning follows
[SemVer](https://semver.org/).

## [Unreleased]

### Added
- Interface in Brazilian Portuguese and Simplified Chinese, following the
  system language or the new *Language* option in *Settings*. Building now needs the Qt Linguist tools (`qt6-tools` on
  Arch, `qt6-tools-dev` + `qt6-l10n-tools` on Debian/Ubuntu,
  `qt6-qttools-devel` on Fedora).
- Profiles can be paused: a switch on each row (or Space) stops using a profile
  without removing it. `wayvibrance app pause|resume <pattern>` does the same.
  Existing profiles stay active. The switches only appear once KWin runs the
  new effect, which takes logging out and back in after the update.
- Documentation in Simplified Chinese; the Portuguese docs caught up with the
  English ones.

### Changed
- The app has its own icon: the red, green and blue sliders, with knobs that draw
  a V. It is used in the menu, the tray and the desktop effects list.
- New window layout: a sidebar with *Global Color*, *App profiles* and
  *Settings* replaces the single crowded page and the menu bar. About and the
  update check moved to the ☰ button at the bottom of the sidebar.
- The vibrance slider shows the colour range it controls, from grey through
  the spectrum in order. Clickable marks at 0/50/100/150/200% replace the nine
  preset buttons, whose labels were cut off; the tray menu keeps all nine.
- Percentages can be typed. The color balance sliders fill from their neutral
  middle, and reset buttons only show when there is something to reset.
- Profiles show the app's icon and open with a single click; *Remove* moved
  into the editor.
- Each profile in the list has a red trash can that removes it after asking
  (so does the Delete key), and a white mark on its vibrance bar at the exact
  percentage.
- The hotkey hint is no longer cut off.
- A maximized window keeps its content centred at a comfortable width instead
  of stretching the sliders across the screen.
- The tray icon turns grey, and its tooltip says why, while the effect is off
  or not loaded.
- The sliders on *Global Color* fade while the effect is switched off; they can
  still be adjusted.

## [0.6.8] - 2026-12-28

### Fixed
- Fullscreen windows no longer lose the vibrance to direct scanout: the effect
  now opts out of it while active.
- Vibrance keeps working when any RGB gain differs from 100%; the offscreen
  shader used to ignore the saturation entirely.
- Profile editor: *Apply* with an empty or invalid pattern deleted the profile
  being edited. It is now disabled, like *OK*.
- A change made within the 500 ms save delay could be reverted by any file
  change in `~/.config` or a KWin reconfigure; it is now saved first.
- A window whose title once exceeded 1024 characters lost its profile until
  the rules changed; long titles now only affect `title:` rules, temporarily.
- Tray sliders update the screen while being dragged, not only after a pause.
- The tray explains when KWin refuses to load the effect (typically after a
  KWin update), and follows a primary output picked elsewhere (e.g. the CLI).
- Launching the tray again while it runs shows its window.
- *From last focused…* works right after the effect loads.
- Package verification now detects unresolved symbols (`ldd -r`).
- `kwinrc` persistence no longer replaces the whole file. The old temp-file +
  rename path wrote a standalone config holding only the effect's group and
  renamed it over `kwinrc`, wiping every other KWin setting (window rules,
  compositing options, other effects) on the first persist — and leaving a
  `kwinrc.bak` plus a truncation window when the rename failed. The effect
  now writes through KWin's shared `kwinrc` config: all groups stay in
  memory, `KConfig::sync()` is atomic, and a file-level regression test in
  `config_roundtrip_test` guards the guarantee.
- `clearAppRules()` was the only D-Bus mutator without the rate-limit token;
  it now takes one like every other setter.
- The tray's effect-load fallback fired `loadEffect` at the legacy service
  even when the primary `org.kde.KWin` probe only errored transiently; when
  both probes fail it now fires at both services (`loadEffect` is
  idempotent), so the effect loads on KWin 6.8+ even if the legacy service
  does not exist.

### Changed
- The update dialog links the release page instead of suggesting distro
  upgrade commands, which cannot deliver these packages.
- CI actions are pinned to commit hashes.
- CI test jobs compile with `-std=c++20`, matching the CMake build; they
  previously used C++17 and could miss a C++20-only regression.
- The `prebuilts` workflow runs its test jobs on pushes to `main` and pull
  requests as well; the packaging job stays tag/dispatch-only.
- `scripts/build.sh` immutable-distro recipe corrected: KWin 6.3–6.8 only
  loads effects from system plugin directories, so the `.so` must go to the
  host's system plugin dir, not `~/.local` (matches `docs/ROADMAP.md`).

## [0.6.7] - 2026-11-12

### Added
- `QFileSystemWatcher` on `kwinrc` so external edits are picked up without a
  KWin restart (survives atomic renames).
- Atomic `kwinrc` persistence via temp file + rename.
- D-Bus setter rate limiting (token bucket) in the effect.
- Backup-and-restore around `kwinrc` persistence.
- `docs/adr/0001-tray-compositor-owner.md` documenting the compositor-owner
  trust invariant.
- `config_roundtrip_test` and `dbus_security_test` plus a CI job that builds
  the effect module with KWin dev packages.

### Changed
- Repaints are coalesced through a 16 ms timer instead of one full repaint
  per D-Bus/config call.
- `effects->screens()` is cached in `windowInScope()` and invalidated on
  `screenAdded`/`screenRemoved`.
- Shader cache keys use 9 significant digits instead of a 0.001 quantization.
- Per-profile gain serialization now keeps 7 significant digits.
- `resolveWindow()` defers reading `caption()` to its fast paths.
- Matching budget loop breaks early once exhausted.
- Exponential backoff for shader compile retries.
- Tray removes a duplicate `setStyleSheet` on the profile group.
- `friendlyAppName()` falls back to the prefixed pattern when the derived
  name is empty.

### Fixed
- `kwinrc` `sync()` result is now checked; backup is restored on failure.
- `setPrimaryOutputName` rejects control characters.
- Version metadata and docs aligned to 0.6.7.

### Security
- `kwinrc` persistence is guarded against truncation/corruption.
- Atomic write eliminates the partial-write window on crash/logout.
- D-Bus setters are rate-limited against local DoS.
- Primary output name validated on the setter path.
