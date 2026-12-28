// SPDX-License-Identifier: GPL-3.0-only
import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Shell from 'gi://Shell';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as MessageTray from 'resource:///org/gnome/shell/ui/messageTray.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {getMixerControl} from 'resource:///org/gnome/shell/ui/status/volume.js';

import {installed, parseSnapshot, run} from './controller.js';

const INACTIVE_OPACITY = 128;

function outputStatus(state) {
    if (!state)
        return {warning: 'Status unavailable'};
    if (!state.active || state.token)
        return {label: state.output || 'No output available', dim: !state.active};
    if (state.restart)
        return {warning: 'Engine restart required'};
    if (state.error)
        return {warning: 'Playback error'};
    // Normal Follow transitions also withhold controls. They need no recovery.
    switch (state.follow) {
    case 'waiting':
        return {label: 'Waiting for a system output', dim: true};
    case 'switching':
        return {label: 'Switching outputs…'};
    case 'verifying':
    case 'linking':
        return {label: 'Preparing playback…'};
    case 'unsupported':
        return {warning: 'Unsupported system output'};
    case 'conflict':
        return {warning: 'Another filter or exclusive stream is active'};
    case 'failed':
        return {warning: 'Could not prepare the output'};
    default:
        return {warning: state.interrupted ? 'Effect change interrupted' : 'Settings unavailable'};
    }
}

export default class extends Extension {
    enable() {
        const {libdir, name} = this.metadata;
        if (!installed(libdir))
            return;

        const button = this._button = new PanelMenu.Button(0.5, name);
        this._wave = new Gio.FileIcon({file: this.dir.get_child('wave-symbolic.svg')});
        this._bypassIcon = new Gio.FileIcon({file: this.dir.get_child('bypass-symbolic.svg')});
        this._icon = new St.Icon({gicon: this._wave, style_class: 'system-status-icon', opacity: INACTIVE_OPACITY});
        button.add_child(this._icon);
        // Shell 51's menu gesture accepts any button unless restricted.
        for (const action of button.get_actions()) {
            if (action instanceof Clutter.ClickGesture)
                action.required_button = Clutter.BUTTON_PRIMARY;
        }
        const middle = new Clutter.ClickGesture({required_button: Clutter.BUTTON_MIDDLE});
        middle.connect('recognize', () => this._update('middle'));
        button.add_action(middle);

        this._engine = new PopupMenu.PopupSwitchMenuItem(name, false);
        this._output = new PopupMenu.PopupMenuItem('Checking output…', {reactive: false, can_focus: false});
        this._output.label.style = 'max-width: 22em;';
        this._bypass = new PopupMenu.PopupSwitchMenuItem('Bypass All Effects', false);
        this._bypass.accessible_description = 'Includes gain and limiting. Volume may rise.';
        for (const item of [this._engine, this._output, this._bypass])
            button.menu.addMenuItem(item);
        this._engine.connect('toggled', () => this._update('engine'));
        this._bypass.connect('toggled', () => this._update('bypass'));
        button.menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        this._open = button.menu.addAction(`Open ${name}`, () => this._app()?.activate());
        this._open.visible = !!this._app();
        button.menu.connect('open-state-changed', (_menu, open) => {
            if (open)
                this._update();
        });
        Main.panel.addToStatusArea(this.uuid, button);

        // Only invalidation hints. Never read settings or infer routing from GNOME.
        const changed = () => this._schedule();
        getMixerControl().connectObject('output-added', changed, 'output-removed', changed,
            'default-sink-changed', changed, 'active-output-update', changed, button);
        this._files = Gio.File.new_for_path(libdir).monitor_directory(Gio.FileMonitorFlags.NONE, null);
        this._files.connect('changed', changed);
        this._watchRuntime();
        this._update();
    }

    _watchRuntime() {
        // Before first activation, watch for creation in the existing parent
        // rather than asking the file monitor to poll for a missing directory.
        const dir = Gio.File.new_for_path(GLib.get_user_runtime_dir()).get_child('tonewood');
        const exists = dir.query_exists(null);
        this._monitor = exists ? dir.monitor_directory(Gio.FileMonitorFlags.NONE, null)
            : dir.monitor_file(Gio.FileMonitorFlags.NONE, null);
        this._monitor.connect('changed', monitor => {
            if (exists !== dir.query_exists(null)) {
                monitor.cancel();
                this._watchRuntime();
            }
            this._schedule();
        });
    }

    _app() {
        if (!installed(this.metadata.libdir) || !GLib.file_test(`${this.metadata.libdir}/tonewood-gtk`, GLib.FileTest.IS_EXECUTABLE))
            return null;
        return Shell.AppSystem.get_default().lookup_app(this.metadata['desktop-id']);
    }

    _bypassError(command, error) {
        const {name} = this.metadata;
        let body;
        if (error.message.includes('tonewoodctl: pause playback before bypassing or restoring multiple effects'))
            body = command === 'bypass' ? 'Pause all audio before bypassing multiple effects.'
                : 'Pause all audio before restoring multiple effects.';
        else if (error.message.includes('tonewoodctl: current processing not confirmed; pause playback before recovery'))
            body = 'Current effects not confirmed. Pause all audio before recovery.';
        else if (error.message.includes('tonewoodctl: cannot read the bypass guard setting; pause playback first'))
            body = 'Could not read the bypass preference. Pause all audio and try again.';
        else
            return Main.notifyError(name, 'Bypass change not confirmed. Pause playback and check the output.');

        if (!this._app()?.app_info.list_actions().includes('preferences'))
            return Main.notify(name, body);

        this._notice?.destroy();
        const source = MessageTray.getSystemSource();
        const notice = this._notice = new MessageTray.Notification({
            source, title: name, body: `${body} Click to open Preferences.`, isTransient: true,
        });
        notice.connect('activated', () => this._app()?.launch_action('preferences', global.get_current_time(), -1));
        notice.connect('destroy', () => {
            this._notice = null;
        });
        source.addNotification(notice);
    }

    _schedule() {
        clearTimeout(this._timer);
        this._timer = setTimeout(() => {
            this._timer = null;
            this._update();
        }, 200);
    }


    _show(state) {
        this._state = state;
        this._engine.setToggleState(!!state?.active);
        this._engine.setSensitive(!!state);
        this._bypass.setToggleState(!!state?.token && state.bypass);
        this._bypass.setSensitive(!!state?.token);
        this._open.visible = !!this._app();
        const {label, warning, dim} = outputStatus(state);
        this._output.label.text = warning || label;
        if (warning)
            this._icon.icon_name = 'dialog-warning-symbolic';
        else
            this._icon.gicon = state.token && state.bypass ? this._bypassIcon : this._wave;
        this._icon.opacity = dim ? INACTIVE_OPACITY : 255;
    }

    async _update(action = null) {
        const button = this._button;
        const {libdir, name} = this.metadata;
        if (!button || this._busy) {
            if (button && !action)
                this._dirty = true;
            return;
        }
        if (!installed(libdir)) {
            this.disable();
            return;
        }
        // Programmatic switch updates also emit 'toggled'. Serialize reads and
        // writes, and discard late results after disable, including re-enable.
        this._busy = true;
        this._engine.setSensitive(false);
        this._bypass.setSensitive(false);
        let state = null;
        try {
            state = parseSnapshot(await run(libdir, 'snapshot'));
            if (this._button !== button)
                return;
            let args;
            if (action === 'engine' && state.route === this._state?.route)
                args = state.active ? [state.route, 'deactivate'] : ['follow'];
            if ((action === 'bypass' || action === 'middle') && state.token &&
                state.token === this._state?.token && state.bypass === this._state.bypass)
                args = [state.token, state.bypass ? 'restore' : 'bypass'];
            if (args) {
                state = null;
                try {
                    await run(libdir, ...args);
                } catch (error) {
                    if (this._button !== button)
                        return;
                    if (action === 'engine')
                        Main.notifyError(name, 'Change not confirmed. Check the output and settings.');
                    else
                        this._bypassError(args[1], error);
                }
                if (this._button === button)
                    state = parseSnapshot(await run(libdir, 'snapshot'));
            }
        } catch {
            if (this._button === button && action)
                Main.notifyError(name, 'Could not read the current audio state.');
        } finally {
            if (this._button === button) {
                this._show(state);
                this._busy = false;
                if (this._dirty) {
                    this._schedule();
                    this._dirty = false;
                }
            }
        }
    }

    disable() {
        this._notice?.destroy();
        clearTimeout(this._timer);
        this._timer = null;
        this._monitor?.cancel();
        this._files?.cancel();
        this._monitor = this._files = null;
        this._button?.destroy();
        this._button = this._engine = this._output = this._bypass = this._open = null;
        this._icon = this._wave = this._bypassIcon = this._state = null;
        this._busy = this._dirty = false;
    }
}
