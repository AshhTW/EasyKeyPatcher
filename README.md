# EasyKeyPatcher

EasyKeyPatcher is a simple Windows GUI based on [ambiennt/KeyPatcher](https://github.com/ambiennt/KeyPatcher).

It is not a new Minecraft patcher. It wraps the original KeyPatcher public-key scan and replacement flow in a simple app that normal players can run without using the command line.

This tool intentionally supports only the Minecraft for Windows client executable: `Minecraft.Windows.exe`. Bedrock server executables are not supported.

Only Minecraft versions older than `1.20` are shown by scan results. Minecraft `1.20` and newer do not need KeyPatcher.

The app supports English and Simplified Chinese.

## How to Use

1. Launch `EasyKeyPatcher.exe`.
2. Click `Scan` to search for `Minecraft.Windows.exe`.
3. Use `Pause`, `Resume`, or `Stop` while scanning if needed.
4. Choose the detected Minecraft installation.
5. Click `Patch` to apply the KeyPatcher fix.

If Minecraft is running, the tool asks to close it before patching.
Detected versions are listed from oldest to newest.
While scanning, the app shows a moving progress bar, elapsed time, and the number of installations found so users can tell the scan is still active.

## Versions / MCLauncher

EasyKeyPatcher includes a `Versions` page to help users get [MCMrARM's MCLauncher](https://github.com/MCMrARM/mc-w10-version-launcher).

If you need an older Minecraft for Windows version, you can use MCLauncher.

MCLauncher is a separate project. It is not made by EasyKeyPatcher.

From the `Versions` page, users can:

- install or update MCLauncher from its official GitHub release
- choose where MCLauncher should be installed
- open MCLauncher after installation

After installing an older Minecraft version with MCLauncher, return to the `KeyPatcher` page and click `Scan` or `Choose file`.

## Statuses

- `Needs patch`: the original old Xbox authentication public key was found.
- `Already patched`: the old key was not found, but the updated key was found.
- `Not needed`: Minecraft `1.20` or newer was selected manually and does not need KeyPatcher.
- `Unsupported`: neither expected key pattern was found, so the file is not modified.
- `Microsoft Store version`: the file is under `C:\Program Files\WindowsApps`; the tool will not modify it or change permissions.
- `Minecraft not found`: the scan did not find a usable `Minecraft.Windows.exe`.
- `Patch failed`: writing or post-patch verification failed.

## Actions

- `Scan`: searches common user, launcher, and app-data folders, shows live scan status, then lists only Minecraft versions older than `1.20`.
- `Pause` / `Resume`: temporarily pauses or continues the active scan.
- `Stop`: cancels the active scan and keeps any results already found.
- `Patch`: replaces the old Xbox authentication public key with the updated key.
- `Patch all needed`: patches every detected installation with `Needs patch` status.
- `Install MCLauncher`: downloads and extracts MCLauncher from its official GitHub release.
- `Open MCLauncher`: opens the installed MCLauncher folder.

## Microsoft Store Version

The official Microsoft Store version is protected by WindowsApps/AppX.

EasyKeyPatcher will not:

- take ownership of `C:\Program Files\WindowsApps`
- change WindowsApps permissions
- directly patch the protected Store installation

Use a sideloaded, extracted, custom-folder, or MCLauncher-installed version instead.

## Out of scope

- No AppX repacking
- No certificate creation or installation
- No direct Minecraft downloads by EasyKeyPatcher itself
- No Xbox token or account-login handling
- No player-data, world, resource-pack, or settings changes
- No WindowsApps ownership changes
- No WindowsApps permission changes
- No Bedrock server executable patching

## Third-Party Projects

- KeyPatcher: https://github.com/ambiennt/KeyPatcher
- MCLauncher: https://github.com/MCMrARM/mc-w10-version-launcher

## License

KeyPatcher is licensed under AGPL-3.0. EasyKeyPatcher integrates and ports its core patching approach, so this project is also distributed under the GNU Affero General Public License v3.0.

When distributing binaries, publish the corresponding source code and keep the upstream project link and notice.
