'use strict';
// A modem's carrier aggregation in bands only (the owner, 2026-12-03: «добавить инфу об агрегации»): «B3 + B7 + B20 · n78».
// From ModemManager's cells (role primary/secondary for LTE, scg-* for the NR leg of EN-DC; a 5G SA cell is primary):
// the cell, its PCI, TAC and CI never leave the router, only the band numbers. null with fewer than two carriers.

function caBands(raw) {
    let cells = raw?.modemmanager?.cells;
    if (type(cells) != 'array') return null;
    let lte = [], nr = [], seen = {};
    for (let c in cells) {
        if (type(c) != 'object' || type(c.band) != 'int' || c.band <= 0 || c.band > 1024) continue;
        let role = type(c.role) == 'string' ? c.role : '', is5g = c.type == '5gnr';
        if (role != 'primary' && role != 'secondary' && role != 'scg-primary' && role != 'scg-secondary') continue;
        let name = (is5g ? 'n' : 'B') + c.band;
        if (seen[name + role]) continue;
        seen[name + role] = true;
        push(is5g ? nr : lte, name);
        if (length(lte) + length(nr) >= 8) break;
    }
    if (length(lte) + length(nr) < 2) return null;
    let parts = [];
    if (length(lte)) push(parts, join(' + ', lte));
    if (length(nr)) push(parts, join(' + ', nr));
    return join(' · ', parts);
}

export { caBands };
