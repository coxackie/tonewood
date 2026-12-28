// SPDX-License-Identifier: GPL-3.0-only
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

export function installed(dir) {
    return ['tonewood', 'tonewoodctl'].every(name =>
        GLib.file_test(`${dir}/${name}`, GLib.FileTest.IS_REGULAR) &&
        GLib.file_test(`${dir}/${name}`, GLib.FileTest.IS_EXECUTABLE));
}

// Never substitute the output ID for a route or a Follow binding.
export function parseSnapshot(text) {
    const fields = Object.create(null);
    const outputs = new Map();
    for (const line of text.split('\n')) {
        const [key, value, label] = line.split('\t');
        if (key === 'output')
            outputs.set(value, label);
        else
            fields[key] = value;
    }
    const {version, route, mode, binding, follow, target, default_output: fallback,
        bypass, check, recovery, restart_required: restart, route_error: error} = fields;
    const active = route !== 'inactive';
    if (version !== '1' || (active && !/^\d+:\d+$/.test(route)))
        throw new Error('Invalid controller snapshot');

    const output = outputs.get(active ? target : fallback);
    let token = null;
    if (active && !restart && !error && recovery === '0' && ['cached', 'pending'].includes(check) &&
        ['0', '1'].includes(bypass)) {
        if (mode === 'follow' && ['ready', 'pending'].includes(follow) &&
            binding?.startsWith(`${route}:`) && /^\d+:\d+:\d+$/.test(binding))
            token = binding;
        else if (mode === 'device' || mode === 'explicit')
            token = route;
    }
    return {active, route, token, output, bypass: bypass === '1', restart: restart === '1',
        error: error === '1', follow: mode === 'follow' ? follow : null,
        interrupted: recovery === '1' && check !== 'unavailable'};
}

export function run(dir, ...args) {
    const bypass = args[1] === 'bypass' || args[1] === 'restore';
    const proc = Gio.Subprocess.new([`${dir}/tonewoodctl`, ...args], Gio.SubprocessFlags.STDOUT_PIPE |
        (bypass ? Gio.SubprocessFlags.STDERR_PIPE : Gio.SubprocessFlags.STDERR_SILENCE));
    return new Promise((resolve, reject) => {
        proc.communicate_utf8_async(null, null, (child, result) => {
            try {
                const [, text, error] = child.communicate_utf8_finish(result);
                if (!child.get_successful())
                    throw new Error(error || 'Controller command failed');
                resolve(text);
            } catch (e) {
                reject(e);
            }
        });
    });
}
