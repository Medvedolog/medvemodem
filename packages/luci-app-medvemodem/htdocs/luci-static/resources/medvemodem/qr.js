'use strict';
'require baseclass';

/*
 * A QR code for the «Phone app» card (the owner, 2026-12-16): the router's address and the app's login, scanned by the
 * phone. Our own small encoder, no library and nothing from the internet: byte mode, error correction level M,
 * versions 1-10 (up to 213 bytes), the mask with the lowest penalty (ISO/IEC 18004). The matrix is checked against an
 * independent encoder for every version and mask (tests/test_qr.py).
 */

var ECC_M = [0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26];	/* error correction codewords per block, by version */
var BLOCKS_M = [0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5];		/* blocks, by version */
var MAX_VERSION = 10;

/* GF(256) over x^8 + x^4 + x^3 + x^2 + 1 */
function gfMul(x, y) {
	var z = 0;
	for (var i = 7; i >= 0; i--) {
		z = (z << 1) ^ ((z >>> 7) * 0x11D);
		z ^= ((y >>> i) & 1) * x;
	}
	return z & 0xFF;
}

function rsDivisor(degree) {
	var result = [];
	for (var i = 0; i < degree - 1; i++)
		result.push(0);
	result.push(1);
	var root = 1;
	for (var i = 0; i < degree; i++) {
		for (var j = 0; j < result.length; j++) {
			result[j] = gfMul(result[j], root);
			if (j + 1 < result.length)
				result[j] ^= result[j + 1];
		}
		root = gfMul(root, 0x02);
	}
	return result;
}

function rsRemainder(data, divisor) {
	var result = divisor.map(function() { return 0; });
	data.forEach(function(b) {
		var factor = b ^ result.shift();
		result.push(0);
		divisor.forEach(function(coef, i) { result[i] ^= gfMul(coef, factor); });
	});
	return result;
}

function rawModules(ver) {
	var result = (16 * ver + 128) * ver + 64;
	if (ver >= 2) {
		var n = Math.floor(ver / 7) + 2;
		result -= (25 * n - 10) * n - 55;
		if (ver >= 7)
			result -= 36;
	}
	return result;
}

function dataCodewords(ver) {
	return Math.floor(rawModules(ver) / 8) - ECC_M[ver] * BLOCKS_M[ver];
}

function alignPositions(ver) {
	if (ver == 1)
		return [];
	var n = Math.floor(ver / 7) + 2, step = Math.ceil((ver * 4 + 4) / (n * 2 - 2)) * 2, result = [6];
	for (var pos = ver * 4 + 10; result.length < n; pos -= step)
		result.splice(1, 0, pos);
	return result;
}

/* UTF-8 bytes of a string */
function utf8(text) {
	var s = unescape(encodeURIComponent(String(text))), out = [];
	for (var i = 0; i < s.length; i++)
		out.push(s.charCodeAt(i));
	return out;
}

function Code(ver) {
	this.ver = ver;
	this.size = ver * 4 + 17;
	this.mod = [];
	this.fn = [];
	for (var y = 0; y < this.size; y++) {
		this.mod.push(new Array(this.size).fill(false));
		this.fn.push(new Array(this.size).fill(false));
	}
}

Code.prototype.set = function(x, y, dark) {
	this.mod[y][x] = !!dark;
	this.fn[y][x] = true;
};

Code.prototype.finder = function(x, y) {
	for (var dy = -4; dy <= 4; dy++)
		for (var dx = -4; dx <= 4; dx++) {
			var d = Math.max(Math.abs(dx), Math.abs(dy)), xx = x + dx, yy = y + dy;
			if (xx >= 0 && xx < this.size && yy >= 0 && yy < this.size)
				this.set(xx, yy, d != 2 && d != 4);
		}
};

Code.prototype.align = function(x, y) {
	for (var dy = -2; dy <= 2; dy++)
		for (var dx = -2; dx <= 2; dx++)
			this.set(x + dx, y + dy, Math.max(Math.abs(dx), Math.abs(dy)) != 1);
};

Code.prototype.formatBits = function(mask) {
	var data = (0 << 3) | mask, rem = data;	/* level M is 00 */
	for (var i = 0; i < 10; i++)
		rem = (rem << 1) ^ ((rem >>> 9) * 0x537);
	var bits = ((data << 10) | rem) ^ 0x5412, s = this.size;
	for (var i = 0; i <= 5; i++)
		this.set(8, i, (bits >>> i) & 1);
	this.set(8, 7, (bits >>> 6) & 1);
	this.set(8, 8, (bits >>> 7) & 1);
	this.set(7, 8, (bits >>> 8) & 1);
	for (var i = 9; i < 15; i++)
		this.set(14 - i, 8, (bits >>> i) & 1);
	for (var i = 0; i < 8; i++)
		this.set(s - 1 - i, 8, (bits >>> i) & 1);
	for (var i = 8; i < 15; i++)
		this.set(8, s - 15 + i, (bits >>> i) & 1);
	this.set(8, s - 8, true);	/* the dark module */
};

Code.prototype.versionBits = function() {
	if (this.ver < 7)
		return;
	var rem = this.ver;
	for (var i = 0; i < 12; i++)
		rem = (rem << 1) ^ ((rem >>> 11) * 0x1F25);
	var bits = (this.ver << 12) | rem;
	for (var i = 0; i < 18; i++) {
		var bit = (bits >>> i) & 1, a = this.size - 11 + i % 3, b = Math.floor(i / 3);
		this.set(a, b, bit);
		this.set(b, a, bit);
	}
};

Code.prototype.patterns = function() {
	var s = this.size;
	for (var i = 0; i < s; i++) {
		this.set(6, i, i % 2 == 0);
		this.set(i, 6, i % 2 == 0);
	}
	this.finder(3, 3);
	this.finder(s - 4, 3);
	this.finder(3, s - 4);
	var al = alignPositions(this.ver), n = al.length;
	for (var i = 0; i < n; i++)
		for (var j = 0; j < n; j++)
			if (!((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)))
				this.align(al[i], al[j]);
	this.formatBits(0);	/* reserves the area; written again with the mask */
	this.versionBits();
};

Code.prototype.codewords = function(data) {
	var ver = this.ver, blocks = BLOCKS_M[ver], ecc = ECC_M[ver], raw = Math.floor(rawModules(ver) / 8),
		shortCount = blocks - raw % blocks, shortLen = Math.floor(raw / blocks), div = rsDivisor(ecc), out = [], k = 0;
	var all = [];
	for (var i = 0; i < blocks; i++) {
		var dat = data.slice(k, k + shortLen - ecc + (i < shortCount ? 0 : 1));
		k += dat.length;
		var e = rsRemainder(dat, div);
		if (i < shortCount)
			dat.push(null);
		all.push(dat.concat(e));
	}
	for (var i = 0; i < all[0].length; i++)
		all.forEach(function(b, j) {
			if (i != shortLen - ecc || j >= shortCount)
				out.push(b[i]);
		});
	return out;
};

Code.prototype.place = function(cw) {
	var i = 0, s = this.size;
	for (var right = s - 1; right >= 1; right -= 2) {
		if (right == 6)
			right = 5;
		for (var vert = 0; vert < s; vert++)
			for (var j = 0; j < 2; j++) {
				var x = right - j, upward = ((right + 1) & 2) == 0, y = upward ? s - 1 - vert : vert;
				if (!this.fn[y][x] && i < cw.length * 8) {
					this.mod[y][x] = ((cw[i >>> 3] >>> (7 - (i & 7))) & 1) == 1;
					i++;
				}
			}
	}
};

function maskBit(m, x, y) {
	switch (m) {
	case 0: return (x + y) % 2 == 0;
	case 1: return y % 2 == 0;
	case 2: return x % 3 == 0;
	case 3: return (x + y) % 3 == 0;
	case 4: return (Math.floor(x / 3) + Math.floor(y / 2)) % 2 == 0;
	case 5: return x * y % 2 + x * y % 3 == 0;
	case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
	default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
	}
}

Code.prototype.applyMask = function(m) {
	for (var y = 0; y < this.size; y++)
		for (var x = 0; x < this.size; x++)
			if (!this.fn[y][x] && maskBit(m, x, y))
				this.mod[y][x] = !this.mod[y][x];
};

/* the penalty of ISO/IEC 18004 7.8.3: runs, 2x2 blocks, finder-like patterns, the dark share */
Code.prototype.penalty = function() {
	var s = this.size, m = this.mod, p = 0, dark = 0;
	var line = function(get) {
		var q = 0, run = 1;
		for (var i = 1; i <= s; i++) {
			if (i < s && get(i) == get(i - 1))
				run++;
			else {
				if (run >= 5)
					q += run - 2;
				run = 1;
			}
		}
		var bits = [];
		for (var i = 0; i < s; i++)
			bits.push(get(i) ? 1 : 0);
		var pat = function(at, seq) {
			for (var k = 0; k < seq.length; k++)
				if ((at + k < 0 || at + k >= s ? 0 : bits[at + k]) != seq[k])
					return false;
			return true;
		};
		for (var i = -4; i < s; i++)
			if (pat(i, [0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1]) || pat(i, [1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0]))
				q += 40;
		return q;
	};
	for (var y = 0; y < s; y++)
		p += line(function(i) { return m[y][i]; });
	for (var x = 0; x < s; x++)
		p += line(function(i) { return m[i][x]; });
	for (var y = 0; y < s - 1; y++)
		for (var x = 0; x < s - 1; x++)
			if (m[y][x] == m[y][x + 1] && m[y][x] == m[y + 1][x] && m[y][x] == m[y + 1][x + 1])
				p += 3;
	for (var y = 0; y < s; y++)
		for (var x = 0; x < s; x++)
			if (m[y][x])
				dark++;
	var total = s * s;
	p += Math.floor(Math.abs(dark * 20 - total * 10) / total) * 10;
	return p;
};

/* the data codewords of a byte-mode segment, padded to the version's capacity */
function dataFor(bytes, ver) {
	var bits = [], cap = dataCodewords(ver) * 8;
	var put = function(v, n) { for (var i = n - 1; i >= 0; i--) bits.push((v >>> i) & 1); };
	put(4, 4);
	put(bytes.length, ver < 10 ? 8 : 16);
	bytes.forEach(function(b) { put(b, 8); });
	put(0, Math.min(4, cap - bits.length));
	put(0, (8 - bits.length % 8) % 8);
	var out = [];
	for (var i = 0; i < bits.length; i += 8) {
		var v = 0;
		for (var j = 0; j < 8; j++)
			v = (v << 1) | bits[i + j];
		out.push(v);
	}
	for (var pad = 0xEC; out.length < cap / 8; pad ^= 0xEC ^ 0x11)
		out.push(pad);
	return out;
}

/*
 * encode(text, [version], [mask]) -> {size, version, mask, modules: rows of booleans (true dark)}, or null when the text
 * does not fit version 10-M. Version and mask are chosen when not given (the tests force them).
 */
function encode(text, version, mask) {
	var bytes = utf8(text), ver = version;
	if (!ver)
		for (ver = 1; ver <= MAX_VERSION; ver++)
			if (4 + (ver < 10 ? 8 : 16) + bytes.length * 8 <= dataCodewords(ver) * 8)
				break;
	if (ver > MAX_VERSION || 4 + (ver < 10 ? 8 : 16) + bytes.length * 8 > dataCodewords(ver) * 8)
		return null;
	var base = new Code(ver);
	base.patterns();
	base.place(base.codewords(dataFor(bytes, ver)));
	var best = null, bestMask = 0, bestP = Infinity;
	for (var m = 0; m < 8; m++) {
		if (mask != null && m != mask)
			continue;
		var c = new Code(ver);
		c.mod = base.mod.map(function(r) { return r.slice(); });
		c.fn = base.fn.map(function(r) { return r.slice(); });
		c.applyMask(m);
		c.formatBits(m);
		var p = mask != null ? 0 : c.penalty();
		if (p < bestP) {
			best = c;
			bestP = p;
			bestMask = m;
		}
	}
	return { size: best.size, version: ver, mask: bestMask, modules: best.mod };
}

/* an <svg> of the code with a 4-module quiet zone, black on white whatever the theme */
function svg(text, px) {
	var q = encode(text);
	if (!q)
		return null;
	var n = q.size + 8, d = '';
	for (var y = 0; y < q.size; y++)
		for (var x = 0; x < q.size; x++)
			if (q.modules[y][x])
				d += 'M' + (x + 4) + ' ' + (y + 4) + 'h1v1h-1z';
	var ns = 'http://www.w3.org/2000/svg', el = document.createElementNS(ns, 'svg'), bg = document.createElementNS(ns, 'rect'),
		path = document.createElementNS(ns, 'path');
	el.setAttribute('viewBox', '0 0 ' + n + ' ' + n);
	el.setAttribute('width', String(px || 220));
	el.setAttribute('height', String(px || 220));
	el.setAttribute('shape-rendering', 'crispEdges');
	el.setAttribute('class', 'mm-qr');
	el.setAttribute('role', 'img');
	bg.setAttribute('width', String(n));
	bg.setAttribute('height', String(n));
	bg.setAttribute('fill', '#fff');
	path.setAttribute('d', d);
	path.setAttribute('fill', '#000');
	el.appendChild(bg);
	el.appendChild(path);
	return el;
}

return baseclass.extend({ encode: encode, svg: svg });
