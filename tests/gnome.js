// Test wrapper loaded by a private GNOME Shell, never by the packaged extension.
import Clutter from 'gi://Clutter';
import Cogl from 'gi://Cogl';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import St from 'gi://St';
import {getSystemSource} from 'resource:///org/gnome/shell/ui/messageTray.js';
import Panel from './panel.js';
import {probe} from './controller.js';
import {parseSnapshot, run} from './native.js';

function check(ok, message) {
    if (!ok)
        throw new Error(message);
}

// A -symbolic filename alone does not make Shell recolor SVG strokes.
function checkSymbolic(icon) {
    const info = new St.IconTheme().lookup_by_gicon(icon, 16, 0);
    const colors = St.IconColors.new();
    colors.foreground = Cogl.Color.from_string('#55aaff')[1];
    const [pixbuf, symbolic] = info.load_symbolic(colors);
    const pixels = pixbuf.get_pixels();
    let solid = 0;
    for (let i = 0; i < pixels.length; i += 4) {
        if (pixels[i + 3] !== 255)
            continue;
        check(pixels[i] === 85 && pixels[i + 1] === 170 && pixels[i + 2] === 255,
            `${icon.file.get_basename()} did not take the panel foreground`);
        solid++;
    }
    check(symbolic && solid > 0, 'not a visible symbolic icon');
}

async function until(test, message) {
    for (let i = 0; i < 120; i++) {
        if (test())
            return;
        await new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, 30, () => {
            resolve();
            return GLib.SOURCE_REMOVE;
        }));
    }
    throw new Error(message);
}

export default class extends Panel {
    enable() {
        this._exercise().then(() => GLib.file_set_contents('/tmp/result', 'pass'))
            .catch(e => GLib.file_set_contents('/tmp/result', `${e}\n${e.stack}`));
    }

    async _exercise() {
        const absent = Gio.File.new_for_path('/tmp/absent');
        absent.make_directory(null);
        for (const name of ['tonewood', 'tonewoodctl']) {
            const only = absent.get_child(name);
            only.make_symbolic_link('/usr/bin/true', null);
            const missing = new Panel({...this.metadata, libdir: absent.get_path()});
            missing.enable();
            check(!missing._button && !missing._monitor, `panel shown with only ${name}`);
            missing.disable();
            only.delete(null);
        }
        const fixed = 'version\t1\nroute\t1:2\nmode\tdevice\nbypass\t1\ncheck\tpending\nrecovery\t0\n';
        check(parseSnapshot(fixed).token === '1:2', 'fixed route token');
        for (const extra of ['route_error\t1', 'restart_required\t1', 'recovery\t1', 'check\tunavailable'])
            check(!parseSnapshot(fixed + extra).token, 'unsafe edit allowed');
        super.enable();
        const dir = this.metadata.libdir;
        const read = async () => parseSnapshot(await run(dir, 'snapshot'));
        const settled = () => until(() => !this._busy, 'controller pending');
        await settled();
        check(!this._state.active && !this._open.visible && !this._bypass.sensitive, 'inactive without GTK');
        checkSymbolic(this._wave);
        checkSymbolic(this._bypassIcon);
        check(this._icon.opacity >= 128 && this._icon.opacity < 255, 'inactive icon contrast');
        const transition = 'version\t1\nroute\t1:2\nmode\tfollow\nbinding\t1:2:3\ntarget\t1:4\n' +
            'output\t1:4\tHeadphones\ncheck\tunavailable\nrecovery\t1\nfollow\t';
        for (const [follow, label, warning] of [
            ['waiting', 'Waiting for a system output', false],
            ['switching', 'Switching outputs…', false],
            ['verifying', 'Preparing playback…', false],
            ['linking', 'Preparing playback…', false],
            ['unsupported', 'Unsupported system output', true],
            ['conflict', 'Another filter or exclusive stream is active', true],
            ['failed', 'Could not prepare the output', true],
            ['switching\nroute_error\t1', 'Playback error', true],
            ['waiting\nrestart_required\t1', 'Engine restart required', true],
        ]) {
            probe.snapshot = transition + follow + '\n';
            await this._update('middle');
            check(this._output.label.text === label, `incorrect ${follow} feedback`);
            check(this._engine.state && this._engine.sensitive && !this._bypass.sensitive, 'transition controls');
            check(warning ? this._icon.icon_name === 'dialog-warning-symbolic' : this._icon.gicon.equal(this._wave),
                `incorrect ${follow} icon`);
            check((this._icon.opacity < 255) === (follow === 'waiting'), 'incorrect transition opacity');
        }
        probe.snapshot = fixed + 'recovery\t1\n';
        await this._update();
        check(this._output.label.text === 'Effect change interrupted', 'interrupted edit feedback');
        probe.snapshot = null;
        await this._update();
        check(!probe.writes.length && this._icon.gicon.equal(this._wave), 'status refresh wrote or left warning');
        const gestures = this._button.get_actions().filter(a => a instanceof Clutter.ClickGesture);
        const middle = gestures.find(a => a.required_button === Clutter.BUTTON_MIDDLE);
        const primary = gestures.find(a => a.required_button === Clutter.BUTTON_PRIMARY);
        middle.emit('recognize');
        await settled();
        check(!(await read()).active && !this._button.menu.isOpen, 'middle click activated route or menu');
        Gio.File.new_for_path(`${dir}/tonewood-gtk`).make_symbolic_link('/usr/bin/true', null);
        primary.emit('recognize');
        await settled();
        check(this._button.menu.isOpen && this._open.visible && this._state.output, 'menu with GTK and output');
        const launched = () => GLib.file_test('/tmp/launched', GLib.FileTest.EXISTS);
        check(!launched(), 'launcher invoked without a click');
        this._open.emit('activate', null);
        await until(launched, 'launcher not invoked');
        await settled();
        const errors = [];
        getSystemSource().connectObject('notification-added', (_source, notification) => {
            if (notification.title === this.metadata.name)
                errors.push(notification);
        }, this._button);
        this._engine.toggle();
        await until(() => this._state?.token && !this._busy, 'no usable Follow route');
        check(!errors.length, `activation notified: ${errors}`);
        check(probe.writes.join() === 'follow', 'activation replayed');
        const token = this._state.token;
        check(token.split(':').length === 3 && this._bypass.sensitive, 'invalid Follow binding');
        check(this._icon.gicon.equal(this._wave) && this._icon.opacity === 255, 'active icon contrast');
        this._button.menu.close();

        middle.emit('recognize');
        await settled();
        check((await read()).bypass && this._bypass.state && !this._button.menu.isOpen, 'middle click bypass');
        check(this._icon.gicon.equal(this._bypassIcon) && this._icon.opacity === 255, 'bypass icon contrast');
        await until(() => !this._timer && !this._busy, 'did not settle after bypass');
        await run(dir, token, 'restore');
        await until(() => !this._bypass.state && !this._busy, 'missed external restore');
        for (const [action, click] of [
            ['menu', () => this._bypass.toggle()],
            ['middle click', () => middle.emit('recognize')],
        ]) {
            for (const bypass of [false, true]) {
                const command = bypass ? 'restore' : 'bypass';
                const snapshot = await run(dir, 'snapshot');
                await settled();
                const writes = probe.writes.length;
                // Seed only the display. After A → B → A only the generation differs.
                for (const [field, displayed] of [
                    ['binding', snapshot.replace(`binding\t${token}`, `binding\t${this._state.route}:0`)],
                    ['bypass', snapshot.replace(`bypass\t${Number(bypass)}`, `bypass\t${Number(!bypass)}`)],
                ]) {
                    probe.snapshot = displayed;
                    await this._update();
                    probe.snapshot = null;
                    click();
                    await settled();
                    check(probe.writes.length === writes && this._state?.token === token &&
                        this._state.bypass === bypass && this._bypass.state === bypass,
                        `${action} ${command} did not discard stale ${field} and refresh`);
                }
                check((await read()).bypass === bypass, `stale ${action} changed bypass`);
                await settled();
                click();
                await settled();
                check(probe.writes.length === writes + 1 && probe.writes[writes] === `${token} ${command}` &&
                    (await read()).bypass === !bypass, `${action} ${command}`);
            }
        }
        await until(() => !this._timer && !this._busy, 'did not settle after restore');
        const writes = probe.writes.length;
        probe.fail = true;
        probe.reads = 0;
        this._engine.toggle();
        await settled();
        check(!this._state && !this._engine.sensitive && probe.reads === 1, 'stale controls or repeated read');
        check(probe.writes.length === writes, 'acted without a fresh snapshot');
        check(errors.length === 1 && errors[0].body === 'Could not read the current audio state.', 'persistent read error');
        probe.fail = false;
        middle.emit('recognize');
        await settled();
        check(probe.writes.length === writes && this._state?.token === token && !this._state.bypass,
            'middle click without displayed state should only refresh');
        probe.rejectWrite = true;
        this._bypass.toggle();
        await settled();
        check(errors.length === 2 && errors[1].body.includes('Pause playback') && !this._notice,
            'generic failure was mistaken for a guard refusal');
        check(probe.writes.length === writes + 1 && !this._bypass.state && !this._state.bypass,
            'refused bypass was replayed or left the switch on');
        probe.rejectWrite = false;
        GLib.file_set_contents('/tmp/guard', '');
        await until(() => this._state?.follow === 'ready' && !this._busy, 'no playback for guarded bypass');
        const preferences = () => GLib.file_test('/tmp/preferences', GLib.FileTest.EXISTS);
        middle.emit('recognize');
        await settled();
        check(errors.length === 3 && errors[2].body.includes('Preferences') && !preferences(),
            'missing guard notification or launched without a click');
        errors[2].activate();
        await until(preferences, 'notification did not launch the Preferences desktop action');
        check(!this._notice && !this._state.bypass && probe.writes.length === writes + 2, 'guard replayed');
        await settled();
        this._bypass.toggle();
        await settled();
        check(errors.length === 4 && errors[3] === this._notice, 'menu guard notification missing');
        this.disable();
        check(!this._notice, 'actionable notification survived disable');
        check((await read()).token === token, 'extension removal changed the route');
        super.enable();
        await settled();
        this._engine.toggle();
        await settled();
        check(!(await read()).active, 'deactivation');
        this._engine.toggle();
        this.disable();
        super.enable();
        await settled();
        check(!(await read()).active, 'late activation after re-enable');

        Gio.File.new_for_path(`${dir}/tonewood`).move(Gio.File.new_for_path('/tmp/hidden'), 0, null, null);
        await until(() => !this._button, 'button remained after engine removal');
        Gio.File.new_for_path('/tmp/hidden').move(Gio.File.new_for_path(`${dir}/tonewood`), 0, null, null);
    }
}
