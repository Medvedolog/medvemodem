// SPDX-License-Identifier: GPL-3.0-only
// The answer of the engine's speed test in words (chan.uc runs it).
'use strict';
import * as ui from './ui.uc';
import { T } from './lang.uc';

// the average of a direction's seconds, the first one left out (the connection's start), in Mbit/s
function mbps(dir) {
    let k = type(dir?.kbps) == 'array' ? filter(dir.kbps, (v) => type(v) == 'int' && v >= 0) : [], sum = 0;
    if (length(k) > 2) k = slice(k, 1);
    for (let v in k) sum += v;
    return length(k) ? replace(sprintf('%.1f', sum / length(k) / 1000), '.', T('.', ',')) : null;
}
function speedWords(name, r) {
    let down = mbps(r?.down), up = mbps(r?.up), mb = int(((r?.down?.bytes || 0) + (r?.up?.bytes || 0)) / 1048576);
    let speed = (dir, v) => dir?.error || !v ? T('error', 'ошибка') : sprintf(T('%s Mbit/s', '%s Мбит/с'), v);
    if (type(r) != 'object' || (!down && !up))
        return '❌ ' + sprintf(T('The speed test of “%s” failed', 'Замер скорости «%s» не удался'), ui.esc(name));
    return '⚡ ' + ui.B(name) + ': ↓ ' + speed(r.down, down) + ' · ↑ ' + speed(r.up, up) +
           (mb > 0 ? ' · ' + sprintf(T('%s MB used', 'израсходовано %s МБ'), mb) : '');
}

export { speedWords };
