# Installing Tonewood

[First run](#first-run) · [User guide](../GUIDE.md) · [Command line](../CONTROL.md)

## Packages for the 0.1.1 beta

Check [GitHub Releases](https://github.com/coxackie/tonewood/releases) for
x86-64 packages. If your distribution isn’t listed, check the
[requirements](../GUIDE.md#requirements) before building from source.

| Distribution | Format | Install command |
| --- | --- | --- |
| Arch Linux | `.pkg.tar.zst` | `sudo pacman -U` |
| Fedora 45 | `.rpm` | `sudo dnf install` |
| Ubuntu 26.10 | `.deb` (amd64) | `sudo apt install` |

- **Headless:** `tonewood` includes the engine, `tonewoodctl`, two private
  effects, a WirePlumber hook and an optional systemd user service.
- **Desktop:** add `tonewood-gtk` from the same release and distribution for
  the GTK client and optional GNOME Shell extension. GNOME Shell is not required.

Download `SHA256SUMS` alongside the packages from the same release. In the
download folder, run `sha256sum --check --ignore-missing SHA256SUMS` and
confirm that each package you intend to install is listed as `OK`.
If Tonewood is already installed, read [how to update safely](#updating-or-removing-tonewood) first.

Use your distribution’s install command from the table, followed by each
exact filename prefixed with `./`. For desktop use, pass both packages to
the same command. Installing Tonewood does not start processing, enable
login startup or restart audio services.

You can also [build from source](../GUIDE.md#build-and-run-from-the-checkout).
On Arch Linux, see the AUR packages for [`tonewood`](https://aur.archlinux.org/packages/tonewood)
and [`tonewood-gtk`](https://aur.archlinux.org/packages/tonewood-gtk).

## First run

Pause playback and lower the volume, including on speakers that might take over
if headphones disconnect. Select the real output in desktop sound settings.
Open **Tonewood** or run `tonewoodctl snapshot`. Opening the window just shows
the current state. If inactive, turn on **System Output** or run
`tonewoodctl follow` once. Confirm the output and levels before listening.

Use the [first-run guide](../GUIDE.md#follow-system-output-safely) for bypass,
deactivation and safe command-line control. Closing the window leaves processing
on. A missing window or failed status read does not mean the engine stopped.

## Application exclusions

After first installing the engine package, sign out and back in for WirePlumber
to load the hook. It installs under `/usr/share/wireplumber/` for all users,
but each user's exclusion list starts empty. No extra service is needed.

1. Start playback in the app at low volume. Open **Preferences → Applications**
   and press the refresh icon beside **Exclusions**.
2. Turn the app's switch **on to exclude it** across outputs and presets.
   **Excluded playback skips gain and limiting and may sound louder.**
3. Turn it off to restore normal processing. Saved exclusions stay listed even
   if the app is closed or uninstalled, so you can remove the rule at any time.

The list shows current identifiable playback apps and saved exclusions, not
an inventory or listening history. Hover over an app for its identifier. Apps
sharing an identity, such as browser tabs, share a rule. An explicit player
target takes precedence. WirePlumber stores the list in
`$XDG_STATE_HOME/wireplumber/tonewood-exclusions`. Use [`tonewoodctl applications`](../CONTROL.md#application-exclusions)
to inspect or change it without GTK.

## GNOME Shell top bar

On **GNOME Shell 51**, enable **Tonewood** in Extensions or run
`gnome-extensions enable tonewood@local`. If it isn't listed or an update
hasn't appeared, sign out and back in. Avoid a second per-user copy.
The menu and GTK run independently. Enabling or disabling the extension
does not start or stop the engine.

- **Click** the waveform to see the output, switch processing on or off, or
  open the GTK client. Switching off also deactivates an existing fixed route.
- **Middle-click** to bypass or restore effects, not to stop the engine.
  An arrow through the waveform means bypass. **Volume can rise** because
  bypass skips Input Gain and the limiter too. Pause playback before switching
  multiple effects. The optional [bypass guard](../CONTROL.md#bypass-guard)
  also applies to this shortcut.
- A dimmed waveform can indicate inactivity or a missing output. Open the menu
  for details. Bypass is unavailable during a switch. The indicator stays
  hidden if the engine or controller is missing.

## Start at Login

This is optional. The installed user unit requires `systemctl`, `systemd-notify`
and a graphical session that starts `graphical-session.target`. Standalone
processing does not require a systemd user manager.

Enable **Preferences → General → Startup → Start at Login** or run
`tonewoodctl autostart enable`. The **next graphical login** starts System
Output without opening GTK. While enabled, manual System Output starts from
installed clients use the same service. Enabling or disabling the preference
leaves the current route alone. To turn off future login starts, use the same
preference or `tonewoodctl autostart disable`.

Check the preference and the current route separately:

```sh
tonewoodctl autostart status
tonewoodctl snapshot
systemctl --user show tonewood.service -p Type -p ActiveState -p MainPID -p Result -p NeedDaemonReload
```

The unit uses `Type=notify`. If `NeedDaemonReload=yes` after an upgrade,
`systemctl --user daemon-reload` rereads unit files without restarting audio.
A timed-out start may still complete. Check the snapshot and service status
before deciding what to do; do not start a second engine. See [Start at Login](../CONTROL.md#start-at-login).

## Updating or removing Tonewood

After a compatible update, the running engine keeps its existing code until
reactivation. If `snapshot` reports `restart_required=1`, follow the
[manual restart procedure](../CONTROL.md#package-updates). Do not mix checkout
and installed executables.

Before removal, disable Start at Login and the extension if enabled. Stop or
mute playback, deactivate the verified route, confirm `inactive`, then quit
GTK. Check ordinary playback at low volume. Do not kill processes by name or
restart PipeWire to recover an uncertain route. See [failure and recovery](../CONTROL.md#failure-and-recovery).
