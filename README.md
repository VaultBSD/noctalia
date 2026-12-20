<p align="center">
  <img src="https://assets.noctalia.dev/noctalia-logo.svg?v=2" alt="Noctalia Logo" style="width: 192px" />
</p>

<p align="center">
  <a href="https://docs.noctalia.dev/noctalia/getting-started/installation/">
    <img
      src="https://img.shields.io/badge/Install_Noctalia-FFF59B?style=for-the-badge&labelColor=FFF59B"
      alt="Install Noctalia"
      style="height: 50px"
    />
  </a>
</p>

<p><br/></p>

<p align="center">
  <a href="https://github.com/noctalia-dev/noctalia/commits">
    <img src="https://img.shields.io/github/last-commit/noctalia-dev/noctalia?style=for-the-badge&labelColor=FFF59B&color=FFF59B&logo=git&logoColor=070722&label=commit" alt="Last commit" />
  </a>
  <a href="https://github.com/noctalia-dev/noctalia/stargazers">
    <img src="https://img.shields.io/github/stars/noctalia-dev/noctalia?style=for-the-badge&labelColor=FFF59B&color=FFF59B&logo=github&logoColor=070722" alt="GitHub stars" />
  </a>
  <a href="https://docs.noctalia.dev">
    <img src="https://img.shields.io/badge/docs-FFF59B?style=for-the-badge&logo=gitbook&logoColor=070722&labelColor=FFF59B" alt="Documentation" />
  </a>
  <a href="https://discord.noctalia.dev">
    <img src="https://img.shields.io/badge/discord-FFF59B?style=for-the-badge&labelColor=FFF59B&logo=discord&logoColor=070722" alt="Discord" />
  </a>
</p>

# Noctalia

Noctalia is a native Wayland desktop shell for people who want a polished, configurable Linux desktop without stitching together a separate bar, launcher, notification daemon, lock screen, wallpaper tool, and settings UI.

It provides the shell layer around your compositor: bars, widgets, dock, launcher, control center, notifications, wallpaper, lock screen, session actions, clipboard history, OSDs, tray integration, and desktop widgets. The project is built directly on Wayland and OpenGL ES with no Qt or GTK dependency, so the UI, rendering, configuration, and IPC model are designed as one cohesive shell instead of a collection of unrelated panels and scripts.

## Why Noctalia?

Most Wayland setups leave the desktop shell to a stack of small tools: one bar, another launcher, another notification daemon, a lock screen, a wallpaper daemon, scripts for session actions, and separate config formats for each piece. That can be flexible, but it also makes a complete desktop feel fragile and hard to keep visually consistent.

Noctalia solves that by providing one configurable shell layer that owns the common desktop surfaces and services while still fitting into compositor-driven Wayland workflows. It is meant for users who want the control of a custom desktop environment with fewer moving parts and a consistent UI.

To understand the values and philosophy guiding the project, read our [ethos](https://noctalia.dev/ethos).

## What It Includes

- Multi-monitor bars with configurable widgets, taskbar, workspaces, system tray, media, network, battery, brightness, weather, clipboard, and custom script-backed widgets.
- Dock, launcher, control center, notification toasts/history, wallpaper picker, OSD overlays, lock screen, session panel, and desktop widgets.
- TOML configuration with hot reload, GUI-managed overrides, theme/palette support, template application, and IPC for runtime control.
- Direct Wayland integration for layer-shell, session lock, idle behavior, clipboard, foreign toplevels, workspaces, fractional scaling, and compositor-specific workspace backends where needed.

## Wayland Compositor Support

Noctalia supports Wayland compositors that provide the layer-shell protocols it needs for shell surfaces. Workspace integration works through compositor-native backends where needed, or through `ext-workspace-v1` on compositors that implement it.

Current compositor integrations include Niri, Hyprland, Sway, Scroll, Mango, Labwc, dwl, and other compatible Wayland compositors. Other compositors may run Noctalia but can have reduced workspace, window, output, or session-action integration depending on the protocols and IPC they expose.

## Scope

Noctalia is a desktop shell, not a full desktop environment. It provides the visual and service layer around your Wayland compositor; window management, compositor configuration, and standalone desktop applications belong elsewhere, and non-essential features live in plugins. See [SCOPE.md](SCOPE.md) for what the project takes on and declines.

## Build from source

Source dependencies, distro-specific package commands, build modes, and install layouts live in [BUILDING.md](BUILDING.md).

> [!WARNING]
> FreeBSD 15 support is experimental. Core shell functionality, Wayland/GLES rendering, IPC, and native FreeBSD system monitoring are supported, while Linux-only integrations (such as systemd/logind, NetworkManager, iwd, BlueZ, and rfkill) are unavailable or limited.

## Configuration

A ready-to-use starting config with all defaults is at [example.toml](example.toml). The full configuration reference lives in the [documentation site](https://docs.noctalia.dev/noctalia/). The source MDX files are in [`docs/user/`](docs/user/); sync them to a local docs checkout with `tools/sync-docs.sh`.

## Contributing

Developer notes, code style, contribution rules, testing, project layout, and debugging commands live in [CONTRIBUTING.md](CONTRIBUTING.md). The architecture and its invariants are described in [ARCHITECTURE.md](ARCHITECTURE.md).

See [MAINTAINERS.md](MAINTAINERS.md) for trusted release signers and the signature policy.

Bug reports, fixes, documentation updates, themes, and configuration examples are welcome. Questions and help requests go to the [issue tracker](https://github.com/noctalia-dev/noctalia-shell/issues) too; [Discord](https://discord.noctalia.dev) is for community chat, not support.

## Credits

Thank you to the [contributors](https://github.com/noctalia-dev/noctalia/graphs/contributors) and community members who test Noctalia, report issues, share configurations, and help shape the project.

## Donations

Donations are appreciated but completely optional.

<p>
  <a href="https://www.buymeacoffee.com/noctalia">
    <img src="https://img.shields.io/badge/Buy_Me_a_Coffee-FFF59B?style=for-the-badge&logo=buymeacoffee&logoColor=070722&labelColor=FFF59B" alt="Buy Me a Coffee">
  </a>
  <a href="https://ko-fi.com/noctaliadev">
    <img src="https://img.shields.io/badge/Ko--fi-FFF59B?style=for-the-badge&logo=kofi&logoColor=070722&labelColor=FFF59B" alt="Ko-fi">
  </a>
</p>

## License

MIT License. See [LICENSE](LICENSE) for details.

## Packaging

Distro packaging notes (description, deps, install layout, Meson options) live in [PACKAGING.md](PACKAGING.md).

## Releasing & Publishing FreeBSD Ports

- **Port origin(s) in `VaultBSD/ports`:** `x11/noctalia-shell@main` (`-devel`) and `x11/noctalia-shell@release`
- **Published target coverage (`poudriere/pkglist`):** `releng-15.1`, `releng-15.2`, `stable-15` (`!current-16` in `poudriere/pkglist`)

This repository contains only source code and release tags (`vX.Y.Z`). Port definitions (`Makefile`, `distinfo`, `pkg-plist`) live in [`VaultBSD/ports`](https://github.com/VaultBSD/ports), and [`VaultBSD/ports-publisher`](https://github.com/VaultBSD/ports-publisher) builds the overlay packages with `poudriere` on the FreeBSD builder (`[self-hosted, freebsd, poudriere]`), signs the `pkg` catalogue with **ML-DSA-87**, and publishes atomically to Cloudflare R2 (`https://ports.vaultbsd.org/`).

### One-Time Builder Prerequisites

1. `VaultBSD/ports-publisher` (`main` branch) must have secrets `PKG_SIGNING_KEY`, `R2_ACCESS_KEY_ID`, `R2_SECRET_ACCESS_KEY`, `PORTS_REPO_TOKEN` (`Contents: Read-only` on `VaultBSD/ports`) and repository variables `CLOUDFLARE_ACCOUNT_ID` and `R2_BUCKET`.
2. Bootstrap the `poudriere` jails and base ports trees once on the FreeBSD builder (idempotent; first run builds world from `src.git` per target):

   ```sh
   gh workflow run setup-builder.yml -R VaultBSD/ports-publisher --ref main -f ports_ref=main
   ```

### End-to-End Release Flow (Source Update -> Published Package)

1. **Merge source changes and push a release tag in this repository**

   ```sh
   git tag v5.7.0
   git push origin v5.7.0
   ```

2. **Update the flavor(s) in `VaultBSD/ports`**

   In a checkout of `VaultBSD/ports`, use `scripts/noctalia-channel.sh` (works on Linux or FreeBSD; if installed assets changed, also update `pkg-plist` or `pkg-plist.main`):

   ```sh
   sh scripts/noctalia-channel.sh update-release v5.7.0   # updates release flavor + distinfo
   sh scripts/noctalia-channel.sh update-main main        # updates main flavor + distinfo.main
   sh scripts/noctalia-channel.sh set-default release     # switches DEFAULT_FLAVOR if needed
   sh scripts/check-tree.sh
   ```

   Commit the changes on a branch, push, and open a PR against `VaultBSD/ports` (`main`).

3. **Review and merge the PR in `VaultBSD/ports`**

   Confirm `Check ports tree` (`check.yml`) passes on the PR, review the `Makefile`/`distinfo`/`pkg-plist` diff, and merge into `main`.

4. **Build, sign, and publish with `VaultBSD/ports-publisher` (`publish.yml`)**

   Always run `publish.yml` against `VaultBSD/ports-publisher` `main` (all builds run on `[self-hosted, freebsd, poudriere]`):

   - **Dry run (build and ML-DSA-87 sign without uploading to R2):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=releng-15.1 \
       -f ports_ref=main \
       -f publish=false
     ```

   - **Real publish to `https://ports.vaultbsd.org/` (all enabled targets, or replace `all` with `releng-15.1`):**

     ```sh
     gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
       -f target=all \
       -f ports_ref=main \
       -f publish=true \
       -f refresh_jails=false \
       -f allow_partial=false
     ```

   - **Monitor the workflow run from the CLI:**

     ```sh
     gh run list -R VaultBSD/ports-publisher -w publish.yml -L 5
     gh run watch -R VaultBSD/ports-publisher
     ```

   **`publish.yml` inputs:**

   | Input           | Default | Purpose                                                                                   |
   | --------------- | ------- | ----------------------------------------------------------------------------------------- |
   | `target`        | `all`   | Target to build (`all`, `releng-15.1`, `releng-15.2`, `stable-15`, `current-16`)          |
   | `ports_ref`     | `main`  | Branch, tag, or commit SHA in `VaultBSD/ports` to check out                               |
   | `publish`       | `true`  | Upload to R2 (`false` performs a build-and-sign dry run only)                             |
   | `refresh_jails` | `false` | Update base ports trees and rebuild poudriere jails from `src.git` before building (slow) |
   | `allow_partial` | `false` | Continue publishing even if some listed origins fail or are missing (prunes them from R2) |

   Per target, `scripts/build-target.sh` mounts `VaultBSD/ports` as `-O vaultbsd-overlay`, runs `poudriere bulk`, keeps only VaultBSD `.pkg` files, and signs with `pkg repo ... mldsa:<PKG_SIGNING_KEY>`. When `publish=true`, `scripts/publish-r2.sh` validates the `$PKGSIGN:mldsa$` signature headers, syncs `All/*.pkg` first, uploads the signed catalogue with `meta.conf` last, and prunes stale `.pkg` files.

5. **Verify on a FreeBSD host**

   ```sh
   pkg update && pkg upgrade
   ```

### Adding & Publishing a New Port

1. Tag the new source repository release (e.g. `v0.1.0`).

2. Add `<category>/<port>/` (`Makefile` using `USE_GITHUB=yes`, `GH_ACCOUNT=VaultBSD`, `GH_TAGNAME=v${DISTVERSION}`, `pkg-descr`, `pkg-plist`, and `distinfo` generated on FreeBSD with `sh scripts/bump-port.sh --resum <category>/<port>`).

3. Register `<category>/<port>` (optionally `@flavor` and `!target,...` exclusions) in `poudriere/pkglist` inside `VaultBSD/ports`.

4. Run `sh scripts/check-tree.sh` and push your branch as a PR in `VaultBSD/ports`.

5. Run a **dry-run build** pointing at your PR branch (`ports_ref=<pr-branch>`) before merging:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=releng-15.1 \
     -f ports_ref=<pr-branch> \
     -f publish=false
   ```

6. Once the dry run passes, merge the PR into `VaultBSD/ports` `main` and publish to R2:

   ```sh
   gh workflow run publish.yml -R VaultBSD/ports-publisher --ref main \
     -f target=all \
     -f ports_ref=main \
     -f publish=true
   ```

## Star History

<p align="center">
  <a href="https://noctalia.dev/shell">
    <img src="https://api.noctalia.dev/stars-animated/noctalia" alt="Star History" />
  </a>
</p>
