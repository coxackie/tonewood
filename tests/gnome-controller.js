// Loaded only in the private Shell. Keep real writes and fail selected panel reads.
import {run as execute} from './native.js';
export {installed, parseSnapshot} from './native.js';

export const probe = {fail: false, reads: 0, writes: []};

export async function run(dir, ...args) {
    if (args[0] === 'snapshot') {
        probe.reads++;
        if (probe.fail)
            throw new Error('Snapshot unavailable');
        if (probe.snapshot)
            return probe.snapshot;
    } else {
        probe.writes.push(args.join(' '));
        if (probe.rejectWrite)
            throw new Error('Controller command failed');
    }
    return execute(dir, ...args);
}
