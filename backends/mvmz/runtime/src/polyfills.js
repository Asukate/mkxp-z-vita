// Polyfills injected before game scripts run.
// 1) QuietJS lacks legacy RegExp.$1..$9 and $_/$& statics (used by YEP plugins, and by
//    Fear & Hunger's engine breadcrumbs).
// 2) The Coffin of Andy and Leyley (TCOAAL) needs a Node-shaped surface: crypto.createHash,
//    os, zlib, Buffer, TextDecoder and process.env/versions. The native bridge already
//    provides require('fs'|'path'|'nw.gui'|'greenworks'); everything below either wraps it
//    or fills the gaps in pure JS.

// ---- 1. legacy RegExp statics + Uint8Array(buffer, offset, length) ----------------------
(function() {
    // Only polyfill legacy RegExp.$1..$9 when the JS engine lacks them (QuickJS).
    // V8 implements them natively in C++; monkey-patching RegExp.prototype.exec or
    // String.prototype.match on V8 invalidates V8's FastRegExp protector cell and
    // slows every regex match/split/replace across all games by 5-15x.
    var hasNativeRegExpStatics = false;
    try {
        /(a)/.exec('a');
        hasNativeRegExpStatics = (RegExp.$1 === 'a' && RegExp.lastMatch === 'a');
    } catch (_) {}

    if (!hasNativeRegExpStatics) {
        var nativeExec = RegExp.prototype.exec;
        // Only the last successful match is stored; $1..$9 are built when read.
        // Building them on every match cost ~20% of Fear & Hunger's map logic.
        // Like V8 (NW.js), a failed match leaves the statics unchanged.
        var lastMatch = null, lastInput = '';

        function capture(i) {
            var v = lastMatch && lastMatch[i];
            return v === undefined || v === null ? '' : String(v);
        }
        function defineCapture(i) {
            Object.defineProperty(RegExp, '$' + i, { get: function() { return capture(i); }, configurable: true });
        }
        for (var i = 1; i <= 9; i++) defineCapture(i);
        Object.defineProperty(RegExp, '$&', { get: function() { return capture(0); }, configurable: true });
        Object.defineProperty(RegExp, 'lastMatch', { get: function() { return capture(0); }, configurable: true });
        Object.defineProperty(RegExp, '$_', { get: function() { return String(lastInput); }, configurable: true });
        Object.defineProperty(RegExp, 'input', { get: function() { return String(lastInput); }, configurable: true });

        RegExp.prototype.exec = function(str) {
            var m = nativeExec.call(this, str);
            if (m !== null) { lastMatch = m; lastInput = str; }
            return m;
        };

        // String.prototype.match uses the internal exec, not our patched one,
        // so patch match too.
        var nativeMatch = String.prototype.match;
        String.prototype.match = function(re) {
            var m = nativeMatch.call(this, re);
            if (m !== null) { lastMatch = m; lastInput = this; }
            return m;
        };
    }

    // TypedArray over ArrayBuffer with (buffer, offset, length) form.
    // The engine's Decrypter uses new Uint8Array(arrayBuffer, 0, 16).
    // Delegate every form to the native constructor so views SHARE memory:
    // a JS copy here silently detaches Emscripten heap windows
    // (new Uint8Array(Module.HEAPU8.buffer, ptr, len)), which made the
    // vorbis decoder read the wrong memory. Only unwrap the JS-side Buffer
    // class (see the TCOAAL shims) so `new Uint8Array(buffer)` keeps working.
    var nativeU8 = Uint8Array;
    Uint8Array = function(buf, off, len) {
        if (buf && buf.__isBuf && buf._b) buf = buf._b;
        return new nativeU8(buf, off, len);
    };
    Uint8Array.prototype = nativeU8.prototype;
})();

// ---- 2. Node-shaped surface for TCOAAL --------------------------------------------------
(function() {
    var G = (typeof globalThis !== 'undefined') ? globalThis : this;

    // --- byte helpers ---
    function utf8Encode(str) {
        var out = [];
        for (var i = 0; i < str.length; i++) {
            var c = str.charCodeAt(i);
            if (c < 0x80) out.push(c);
            else if (c < 0x800) {
                out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
            } else if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
                var c2 = str.charCodeAt(++i);
                var cp = 0x10000 + ((c - 0xd800) << 10) + (c2 - 0xdc00);
                out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 63),
                         0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63));
            } else {
                out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
            }
        }
        return new Uint8Array(out);
    }

    function utf8Decode(u8) {
        if (typeof G.__hrpgUtf8Decode === 'function') {
            if (u8 && u8.__isBuf && u8._b) u8 = u8._b;
            if (u8 instanceof ArrayBuffer || ArrayBuffer.isView(u8)) {
                return G.__hrpgUtf8Decode(u8);
            }
        }
        var s = '', i = 0, n = u8.length;
        while (i < n) {
            var c = u8[i++];
            if (c < 0x80) s += String.fromCharCode(c);
            else if (c >= 0xc0 && c < 0xe0) {
                s += String.fromCharCode(((c & 31) << 6) | (u8[i++] & 63));
            } else if (c >= 0xe0 && c < 0xf0) {
                s += String.fromCharCode(((c & 15) << 12) | ((u8[i++] & 63) << 6) | (u8[i++] & 63));
            } else {
                var cp = ((c & 7) << 18) | ((u8[i++] & 63) << 12) |
                         ((u8[i++] & 63) << 6) | (u8[i++] & 63);
                cp -= 0x10000;
                s += String.fromCharCode(0xd800 + (cp >> 10), 0xdc00 + (cp & 1023));
            }
        }
        return s;
    }

    var B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    function b64decode(str) {
        var clean = String(str).replace(/[^A-Za-z0-9+/]/g, '');
        var out = [];
        for (var i = 0; i < clean.length; i += 4) {
            var n = (B64.indexOf(clean[i]) << 18) | (B64.indexOf(clean[i + 1]) << 12) |
                    ((B64.indexOf(clean[i + 2]) & 63) << 6) | (B64.indexOf(clean[i + 3]) & 63);
            out.push((n >> 16) & 255);
            if (i + 2 < clean.length && clean[i + 2] !== undefined) out.push((n >> 8) & 255);
            if (i + 3 < clean.length && clean[i + 3] !== undefined) out.push(n & 255);
        }
        return new Uint8Array(out);
    }
    function b64encode(u8) {
        var s = '';
        for (var i = 0; i < u8.length; i += 3) {
            var b0 = u8[i], b1 = u8[i + 1], b2 = u8[i + 2];
            s += B64[b0 >> 2];
            s += B64[((b0 & 3) << 4) | ((b1 || 0) >> 4)];
            s += (b1 === undefined) ? '=' : B64[((b1 & 15) << 2) | ((b2 || 0) >> 6)];
            s += (b2 === undefined) ? '=' : B64[b2 & 63];
        }
        return s;
    }

    function toBytes(x) {
        if (typeof x === 'string') return utf8Encode(x);
        if (x instanceof ArrayBuffer) return new Uint8Array(x);
        if (x && typeof x.byteLength === 'number' && x.buffer) {
            return new Uint8Array(x.buffer, x.byteOffset || 0, x.byteLength);
        }
        if (x && typeof x.length === 'number') {
            var out = new Uint8Array(x.length);
            for (var i = 0; i < x.length; i++) out[i] = x[i] & 255;
            return out;
        }
        return new Uint8Array(0);
    }
    function toHex(u8) {
        var s = '';
        for (var i = 0; i < u8.length; i++) s += (u8[i] < 16 ? '0' : '') + u8[i].toString(16);
        return s;
    }

    // --- SHA-256 (needed by Utils.hashString -> asset path mapping) ---
    var K256 = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2];

    // Plain-array SHA-256: the TypedArray version returned 000000ff000000ff for
    // every input on QuickJS (it worked in node), so this uses only plain numbers.
    function rotr(x, n) { return ((x >>> n) | (x << (32 - n))) >>> 0; }

    function sha256Bytes(bytes) {
        var l = bytes.length;
        var total = (((l + 8) >> 6) + 1) << 6;
        var m = new Array(total);
        var i;
        for (i = 0; i < l; i++) m[i] = bytes[i] & 0xff;
        m[l] = 0x80;
        for (i = l + 1; i < total; i++) m[i] = 0;
        var hi = Math.floor(l / 536870912);
        var lo = (l * 8) >>> 0;
        m[total - 8] = (hi >>> 24) & 0xff; m[total - 7] = (hi >>> 16) & 0xff;
        m[total - 6] = (hi >>> 8) & 0xff;  m[total - 5] = hi & 0xff;
        m[total - 4] = (lo >>> 24) & 0xff; m[total - 3] = (lo >>> 16) & 0xff;
        m[total - 2] = (lo >>> 8) & 0xff;  m[total - 1] = lo & 0xff;

        var H = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
        var w = new Array(64);
        for (var off = 0; off < total; off += 64) {
            for (i = 0; i < 16; i++) {
                w[i] = ((m[off + i * 4] << 24) | (m[off + i * 4 + 1] << 16) |
                        (m[off + i * 4 + 2] << 8) | m[off + i * 4 + 3]) >>> 0;
            }
            for (i = 16; i < 64; i++) {
                var x = w[i - 15], y = w[i - 2];
                var s0 = (rotr(x, 7) ^ rotr(x, 18) ^ (x >>> 3)) >>> 0;
                var s1 = (rotr(y, 17) ^ rotr(y, 19) ^ (y >>> 10)) >>> 0;
                w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0;
            }
            var a = H[0], b = H[1], c = H[2], d = H[3];
            var e = H[4], f = H[5], g = H[6], h = H[7];
            for (i = 0; i < 64; i++) {
                var S1 = (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) >>> 0;
                var ch = ((e & f) ^ (~e & g)) >>> 0;
                var t1 = (h + S1 + ch + K256[i] + w[i]) >>> 0;
                var S0 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) >>> 0;
                var maj = ((a & b) ^ (a & c) ^ (b & c)) >>> 0;
                var t2 = (S0 + maj) >>> 0;
                h = g; g = f; f = e; e = (d + t1) >>> 0;
                d = c; c = b; b = a; a = (t1 + t2) >>> 0;
            }
            H[0] = (H[0] + a) >>> 0; H[1] = (H[1] + b) >>> 0;
            H[2] = (H[2] + c) >>> 0; H[3] = (H[3] + d) >>> 0;
            H[4] = (H[4] + e) >>> 0; H[5] = (H[5] + f) >>> 0;
            H[6] = (H[6] + g) >>> 0; H[7] = (H[7] + h) >>> 0;
        }
        var out = new Array(32);
        for (i = 0; i < 8; i++) {
            out[i * 4] = (H[i] >>> 24) & 0xff;
            out[i * 4 + 1] = (H[i] >>> 16) & 0xff;
            out[i * 4 + 2] = (H[i] >>> 8) & 0xff;
            out[i * 4 + 3] = H[i] & 0xff;
        }
        return out;
    }

    // --- crypto module ---
    var sha256StrCache = new Map();
    var SHA256_CACHE_MAX = 1024;
    function hexToBytes(hex) {
        var out = new Array(hex.length >> 1);
        for (var i = 0; i < out.length; i++) {
            out[i] = parseInt(hex.substr(i * 2, 2), 16);
        }
        return out;
    }
    function fastSha256Hex(input) {
        if (typeof input === 'string' && input.length <= 256) {
            var hit = sha256StrCache.get(input);
            if (hit !== undefined) return hit;
        }
        var hex;
        if (typeof G.__hrpgSha256Hex === 'function') {
            var arg = (input && input.__isBuf && input._b) ? input._b : input;
            hex = G.__hrpgSha256Hex(arg);
        } else {
            hex = toHex(sha256Bytes(toBytes(input)));
        }
        if (typeof input === 'string' && input.length <= 256) {
            if (sha256StrCache.size >= SHA256_CACHE_MAX) {
                sha256StrCache.delete(sha256StrCache.keys().next().value);
            }
            sha256StrCache.set(input, hex);
        }
        return hex;
    }

    var cryptoModule = {
        createHash: function(alg) {
            var name = String(alg).toLowerCase();
            var rawChunks = [];
            var api = {
                update: function(data) { rawChunks.push(data); return api; },
                digest: function(enc) {
                    if (name !== 'sha256') throw new Error('createHash: unsupported algorithm ' + name);
                    if (rawChunks.length === 1 && enc === 'hex') {
                        var single = rawChunks[0];
                        if (typeof single === 'string' ||
                            (single && single.__isBuf && single._b) ||
                            single instanceof ArrayBuffer ||
                            ArrayBuffer.isView(single)) {
                            return fastSha256Hex(single);
                        }
                    }
                    var chunks = [], len = 0, i;
                    for (i = 0; i < rawChunks.length; i++) {
                        var b = toBytes(rawChunks[i]);
                        chunks.push(b);
                        len += b.length;
                    }
                    var all = new Uint8Array(len), off = 0;
                    for (i = 0; i < chunks.length; i++) { all.set(chunks[i], off); off += chunks[i].length; }
                    if (typeof G.__hrpgSha256Hex === 'function') {
                        var hex = G.__hrpgSha256Hex(all);
                        if (enc === 'hex') return hex;
                        var hb = hexToBytes(hex);
                        if (enc === 'base64') return b64encode(hb);
                        return hb;
                    }
                    var h = sha256Bytes(all);
                    if (enc === 'hex') return toHex(h);
                    if (enc === 'base64') return b64encode(h);
                    return h;
                }
            };
            return api;
        },
        createDecipheriv: function(alg, key, iv) {
            return makeAesCtrCipher(alg, key, iv);
        },
        createCipheriv: function(alg, key, iv) {
            return makeAesCtrCipher(alg, key, iv);
        }
    };

    function makeAesCtrCipher(alg, key, iv) {
        var normAlg = String(alg || '').toLowerCase();
        var expectedKeyLen = normAlg === 'aes-128-ctr' ? 16 :
                             normAlg === 'aes-192-ctr' ? 24 :
                             normAlg === 'aes-256-ctr' ? 32 : 0;
        if (!expectedKeyLen) {
            throw new Error('crypto: unsupported cipher algorithm ' + alg);
        }
        var keyU8 = toBytes(key);
        var ivU8 = toBytes(iv);
        if (keyU8.length !== expectedKeyLen) {
            throw new Error('crypto: invalid key length ' + keyU8.length + ' for ' + normAlg);
        }
        if (ivU8.length !== 16) {
            throw new Error('crypto: invalid IV length ' + ivU8.length);
        }
        var state = new Uint8Array(33);
        state.set(ivU8, 0);
        state[32] = 16; // trigger first keystream block
        return {
            update: function(chunk, inEnc, outEnc) {
                var u8;
                if (typeof chunk === 'string') {
                    u8 = BufferShim.from(chunk, inEnc || 'utf8')._b;
                } else {
                    u8 = toBytes(chunk);
                }
                if (typeof G.__hrpgAesCtrCrypt !== 'function') {
                    throw new Error('crypto: native AES-CTR backend unavailable');
                }
                var ab = G.__hrpgAesCtrCrypt(keyU8, state, u8);
                var res = new Buf(new Uint8Array(ab));
                return outEnc ? res.toString(outEnc) : res;
            },
            final: function(outEnc) {
                var empty = new Buf(0);
                return outEnc ? empty.toString(outEnc) : empty;
            },
            setAutoPadding: function() { return this; }
        };
    }

    var osModule = {
        networkInterfaces: function() { return {}; },
        hostname: function() { return 'vita'; },
        platform: function() { return 'vita'; }
    };

    function runZlibNative(data, mode) {
        if (typeof G.__hrpgZlibOp !== 'function') {
            throw new Error('zlib: native zlib backend unavailable');
        }
        var u8 = toBytes(data);
        var ab = G.__hrpgZlibOp(u8, mode);
        return new Buf(new Uint8Array(ab));
    }

    var zlibModule = {
        inflateSync: function(buf) { return runZlibNative(buf, 0); },
        deflateSync: function(buf) { return runZlibNative(buf, 1); },
        gunzipSync: function(buf) { return runZlibNative(buf, 2); },
        gzipSync: function(buf) { return runZlibNative(buf, 3); },
        inflateRawSync: function(buf) { return runZlibNative(buf, 4); },
        deflateRawSync: function(buf) { return runZlibNative(buf, 5); }
    };

    // --- Buffer ---
    // A real class, not expando props on a typed array: QuickJS typed arrays do
    // not reliably accept own props, and the engine's language loader calls
    // .equals()/.toString(enc) on whatever readFileSync hands back.
    function decorate(u8) { /* wrap owned Uint8Array directly without double-copying */
        return new Buf(u8, true);
    }

    function Buf(bytes, adopt) {
        var src;
        if (bytes === undefined || bytes === null) src = new Uint8Array(0);
        else if (typeof bytes === 'number') src = new Uint8Array(bytes);
        else if (adopt && bytes instanceof Uint8Array) src = bytes;
        else if (bytes.__isBuf && bytes._b) src = new Uint8Array(bytes._b);
        else src = new Uint8Array(bytes);
        this._b = src;
        this.length = src.length;
        this.byteLength = src.byteLength;
        this.buffer = src.buffer;
        this.__isBuf = true;
    }
    Buf.prototype.slice = function (start, end) {
        return new Buf(this._b.slice(start === undefined ? 0 : start,
                                     end === undefined ? this._b.length : end));
    };
    Buf.prototype.equals = function (other) {
        var o = (other && other.__isBuf) ? other._b : other;
        if (!o || o.length !== this._b.length) return false;
        for (var i = 0; i < this._b.length; i++) {
            if (this._b[i] !== o[i]) return false;
        }
        return true;
    };
    Buf.prototype.compare = function (other) {
        var o = (other && other.__isBuf) ? other._b : other;
        var n = Math.min(this._b.length, o ? o.length : 0);
        for (var i = 0; i < n; i++) {
            if (this._b[i] !== o[i]) return this._b[i] < o[i] ? -1 : 1;
        }
        var ol = o ? o.length : 0;
        return this._b.length === ol ? 0 : (this._b.length < ol ? -1 : 1);
    };
    function hexDecode(str) {
        var len = Math.floor(str.length / 2);
        var out = new Uint8Array(len);
        for (var i = 0; i < len; i++) {
            var hi = parseInt(str.charAt(i * 2), 16);
            var lo = parseInt(str.charAt(i * 2 + 1), 16);
            if (isNaN(hi) || isNaN(lo)) {
                return out.subarray(0, i);
            }
            out[i] = (hi << 4) | lo;
        }
        return out;
    }
    function latin1Encode(str) {
        var out = new Uint8Array(str.length);
        for (var i = 0; i < str.length; i++) out[i] = str.charCodeAt(i) & 0xff;
        return out;
    }
    function latin1Decode(u8) {
        var s = '';
        for (var i = 0; i < u8.length; i++) s += String.fromCharCode(u8[i]);
        return s;
    }

    Buf.prototype.toString = function (enc) {
        var e = enc ? String(enc).toLowerCase() : 'utf8';
        if (e === 'hex') return toHex(this._b);
        if (e === 'base64') return b64encode(this._b);
        if (e === 'latin1' || e === 'binary') return latin1Decode(this._b);
        if (e === 'ascii') {
            var s = '';
            for (var i = 0; i < this._b.length; i++) s += String.fromCharCode(this._b[i] & 0x7f);
            return s;
        }
        return utf8Decode(this._b);
    };
    Buf.prototype.toJSON = function () { return { type: 'Buffer', data: Array.prototype.slice.call(this._b) }; };

    var BufferShim = {
        from: function(data, enc) {
            if (typeof data === 'string') {
                var e = enc ? String(enc).toLowerCase() : 'utf8';
                if (e === 'base64') return new Buf(b64decode(data));
                if (e === 'hex') return new Buf(hexDecode(data));
                if (e === 'latin1' || e === 'binary' || e === 'ascii') return new Buf(latin1Encode(data));
                return new Buf(utf8Encode(data));
            }
            return new Buf(toBytes(data));
        },
        alloc: function(n) { return new Buf(new Uint8Array(n)); },
        allocUnsafe: function(n) { return new Buf(new Uint8Array(n)); },
        isBuffer: function(x) { return !!(x && (x.__isBuf || typeof x.byteLength === 'number')); },
        concat: function(list) {
            var len = 0, i, parts = [];
            for (i = 0; i < list.length; i++) {
                parts.push(toBytes(list[i]));
                len += parts[i].length;
            }
            var out = new Uint8Array(len), off = 0;
            for (i = 0; i < parts.length; i++) {
                out.set(parts[i], off);
                off += parts[i].length;
            }
            return new Buf(out);
        },
        byteLength: function(s, enc) {
            if (typeof s === 'string') return BufferShim.from(s, enc).length;
            return toBytes(s).length;
        }
    };

    // --- TextDecoder (utf-8 only; used by Crypto.dekit's signature check) ---
    function TextDecoderShim(enc) { this.encoding = enc || 'utf-8'; }
    TextDecoderShim.prototype.decode = function(u8) {
        if (u8 === undefined || u8 === null) return '';
        if (typeof u8 === 'string') return u8;
        if (typeof G.__hrpgUtf8Decode === 'function') {
            var src = (u8 && u8.__isBuf && u8._b) ? u8._b : u8;
            if (src instanceof ArrayBuffer || ArrayBuffer.isView(src)) {
                return G.__hrpgUtf8Decode(src);
            }
        }
        return utf8Decode(toBytes(u8));
    };
    function TextEncoderShim() {}
    TextEncoderShim.prototype.encode = function(s) { return utf8Encode(String(s)); };

    // --- require wrapper (native require already served fs/path/nw.gui/greenworks) ---
    var nativeRequire = G.require;

    // A few of the game's paths are relative to the folder that CONTAINS www/
    // (nw.js ran with that folder as its CWD): the DRM check reads
    // "www/Copyrights - Coffin of Andy and Leyley.txt". The runtime's root IS the
    // www dir, so strip the prefix before the native resolver sees it - otherwise
    // it resolves to <root>/www/<file> and the DRM gate fails.
    // Backslashes are normalised here too, since Utils.join is Windows-flavoured.
    function translatePath(p) {
        p = String(p).replace(/\\/g, '/');
        return p.indexOf('www/') === 0 ? p.slice(4) : p;
    }

    // --- path module completion -------------------------------------------------
    // The runtime's native 'path' module only ships dirname/join; the game also
    // calls extname(), basename() and relative() (Utils.mkdir dies without
    // extname, which stalls the whole boot).
    var nativePath = (typeof nativeRequire === 'function') ? nativeRequire('path') : null;
    function normSlashes(p) { return String(p).replace(/\\/g, '/'); }
    function pathExtname(p) {
        p = normSlashes(p);
        var base = p.slice(p.lastIndexOf('/') + 1);
        var dot = base.lastIndexOf('.');
        return dot <= 0 ? '' : base.slice(dot);
    }
    function pathBasename(p, ext) {
        p = normSlashes(p).replace(/\/+$/, '');
        var b = p.slice(p.lastIndexOf('/') + 1);
        if (ext && b.slice(-String(ext).length) === String(ext)) {
            b = b.slice(0, -String(ext).length);
        }
        return b;
    }
    function pathNormalize(p) {
        var s = normSlashes(p);
        var abs = s[0] === '/';
        var parts = s.split('/');
        var out = [];
        for (var i = 0; i < parts.length; i++) {
            var seg = parts[i];
            if (!seg || seg === '.') continue;
            if (seg === '..') {
                if (out.length && out[out.length - 1] !== '..') out.pop();
                else if (!abs) out.push('..');
            } else {
                out.push(seg);
            }
        }
        // Like Node, keep a trailing separator: MV builds save paths as
        // join(base, 'save/') + 'file1.rpgsave'.
        var trail = out.length && s.length > 1 && s[s.length - 1] === '/' ? '/' : '';
        return (abs ? '/' : '') + out.join('/') + trail;
    }
    function pathRelative(from, to) {
        var f = normSlashes(from).split('/');
        var t = normSlashes(to).split('/');
        var i = 0;
        while (i < f.length && i < t.length && f[i] === t[i]) i++;
        var out = [];
        for (var j = i; j < f.length; j++) out.push('..');
        return out.concat(t.slice(i)).join('/');
    }
    var pathModule = {
        sep: '/',
        delimiter: ':',
        normalize: pathNormalize,
        isAbsolute: function (p) { return /^[A-Za-z0-9]+:\//.test(normSlashes(p)); },
        join: function () {
            var args = Array.prototype.slice.call(arguments).map(normSlashes);
            var joined = nativePath ? nativePath.join.apply(null, args) : args.join('/');
            return pathNormalize(joined);
        },
        resolve: function () {
            var args = Array.prototype.slice.call(arguments).map(normSlashes);
            var out = '';
            for (var i = args.length - 1; i >= 0; i--) {
                out = args[i] + '/' + out;
                if (args[i][0] === '/' || /^[A-Za-z0-9]+:\//.test(args[i])) break;
            }
            return pathNormalize(out);
        },
        basename: pathBasename,
        extname: pathExtname,
        dirname: function (p) {
            p = normSlashes(p).replace(/\/+$/, '');
            var i = p.lastIndexOf('/');
            if (i < 0) return '.';
            return i === 0 ? '/' : p.slice(0, i);
        },
        parse: function (p) {
            var s = normSlashes(p);
            if (s.length > 1) s = s.replace(/\/+$/, '');
            var root = '';
            var m = s.match(/^([A-Za-z0-9]+:\/|\/)/);
            if (m) root = m[1];
            var slash = s.lastIndexOf('/');
            var dir = slash < 0 ? '' : (slash === 0 ? '/' : (root && slash < root.length ? root : s.slice(0, slash)));
            var base = slash < 0 ? s : s.slice(slash + 1);
            var ext = pathExtname(base);
            var name = ext ? base.slice(0, -ext.length) : base;
            return { root: root, dir: dir, base: base, ext: ext, name: name };
        },
        format: function (obj) {
            if (!obj || typeof obj !== 'object') return '';
            var dir = obj.dir || obj.root || '';
            var base = obj.base || ((obj.name || '') + (obj.ext || ''));
            if (!dir) return base;
            if (dir === obj.root || dir[dir.length - 1] === '/') return dir + base;
            return dir + '/' + base;
        },
        relative: pathRelative,
    };
    pathModule.posix = pathModule;
    pathModule.win32 = pathModule;

    var fsModule = null;
    function fsShim() {
        if (fsModule) return fsModule;
        var base = (typeof nativeRequire === 'function') ? nativeRequire('fs') : null;
        if (!base) { fsModule = {}; return fsModule; }
        fsModule = {};
        for (var k in base) { fsModule[k] = base[k]; }
        var wrapped = ['existsSync', 'readFileSync', 'writeFileSync', 'appendFileSync',
                       'mkdirSync', 'unlinkSync', 'accessSync', 'copyFileSync',
                       'renameSync', 'readdirSync', 'statSync'];
        wrapped.forEach(function (fn) {
            if (typeof base[fn] !== 'function') return;
            fsModule[fn] = function () {
                var args = Array.prototype.slice.call(arguments);
                if (args.length > 0) args[0] = translatePath(args[0]);
                if ((fn === 'renameSync' || fn === 'copyFileSync') && args.length > 1)
                    args[1] = translatePath(args[1]);
                var result = base[fn].apply(base, args);
                // Node semantics for readFileSync: bytes by default, a string when
                // an encoding is passed. The native shim always returns an
                // ArrayBuffer, and the engine checks the result with
                // Buffer.isBuffer() and calls .equals() on it (the language table
                // load dies otherwise, which aborts the boot at Lang.init).
                if (fn === 'readFileSync' && result !== null && typeof result !== 'string') {
                    var bytes = null;
                    try { bytes = new Uint8Array(result); } catch (e) { bytes = null; }
                    if (bytes) {
                        if (args.length > 1 && typeof args[1] === 'string') {
                            var enc = String(args[1]).toLowerCase();
                            if (enc === 'utf8' || enc === 'utf-8') {
                                return new TextDecoderShim('utf-8').decode(bytes);
                            }
                            if (enc === 'ascii' || enc === 'latin1' || enc === 'binary') {
                                var s = '';
                                for (var i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
                                return s;
                            }
                        }
                        return decorate(bytes);
                    }
                }
                return result;
            };
        });
        // Async callback & fs.promises wrappers (used by ModManager / Node plugins).
        var wrapAsync = function (syncName) {
            return function () {
                var args = Array.prototype.slice.call(arguments);
                var cb = typeof args[args.length - 1] === 'function' ? args.pop() : null;
                setTimeout(function () {
                    try {
                        var res = fsModule[syncName].apply(fsModule, args);
                        if (cb) cb(null, res);
                    } catch (e) {
                        if (cb) cb(e);
                    }
                }, 0);
            };
        };
        var wrapPromise = function (syncName) {
            return function () {
                var args = Array.prototype.slice.call(arguments);
                try {
                    return Promise.resolve(fsModule[syncName].apply(fsModule, args));
                } catch (e) {
                    return Promise.reject(e);
                }
            };
        };
        if (typeof fsModule.readFileSync === 'function') fsModule.readFile = wrapAsync('readFileSync');
        if (typeof fsModule.writeFileSync === 'function') fsModule.writeFile = wrapAsync('writeFileSync');
        if (typeof fsModule.readdirSync === 'function') fsModule.readdir = wrapAsync('readdirSync');
        if (typeof fsModule.statSync === 'function') {
            fsModule.lstatSync = fsModule.statSync;
            fsModule.stat = wrapAsync('statSync');
            fsModule.lstat = fsModule.stat;
        }
        if (typeof fsModule.accessSync === 'function') fsModule.access = wrapAsync('accessSync');
        if (typeof fsModule.mkdirSync === 'function') fsModule.mkdir = wrapAsync('mkdirSync');
        if (typeof fsModule.unlinkSync === 'function') fsModule.unlink = wrapAsync('unlinkSync');
        if (typeof fsModule.existsSync === 'function') {
            fsModule.exists = function (p, cb) {
                var ok = false;
                try { ok = !!fsModule.existsSync(p); } catch (_) {}
                if (typeof cb === 'function') setTimeout(function () { cb(ok); }, 0);
            };
        }
        fsModule.constants = { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1 };
        fsModule.promises = {
            readFile: wrapPromise('readFileSync'),
            writeFile: wrapPromise('writeFileSync'),
            readdir: wrapPromise('readdirSync'),
            stat: wrapPromise('statSync'),
            lstat: wrapPromise('statSync'),
            access: wrapPromise('accessSync'),
            mkdir: wrapPromise('mkdirSync'),
            unlink: wrapPromise('unlinkSync'),
        };
        return fsModule;
    }

    var utilModule = {
        promisify: function (fn) {
            return function () {
                var args = Array.prototype.slice.call(arguments);
                var self = this;
                return new Promise(function (resolve, reject) {
                    args.push(function (err, val) {
                        if (err) reject(err); else resolve(val);
                    });
                    try { fn.apply(self, args); } catch (e) { reject(e); }
                });
            };
        },
        format: function () {
            var out = [];
            for (var i = 0; i < arguments.length; i++) out.push(String(arguments[i]));
            return out.join(' ');
        },
        inspect: function (v) {
            try { return typeof v === 'string' ? v : JSON.stringify(v); } catch (_) { return String(v); }
        },
        inherits: function (ctor, superCtor) {
            if (!ctor || !superCtor) return;
            ctor.super_ = superCtor;
            ctor.prototype = Object.create(superCtor.prototype, {
                constructor: { value: ctor, enumerable: false, writable: true, configurable: true }
            });
        },
        deprecate: function (fn) { return fn; },
        types: {
            isUint8Array: function (v) { return v instanceof Uint8Array; },
            isArrayBuffer: function (v) { return v instanceof ArrayBuffer; },
            isPromise: function (v) { return !!(v && typeof v.then === 'function'); }
        }
    };

    var assertModule = function assert(cond, msg) {
        if (!cond) throw new Error(msg || 'Assertion failed');
    };
    assertModule.ok = assertModule;
    assertModule.equal = function (a, b, m) { if (a != b) throw new Error(m || 'Assertion failed'); };
    assertModule.strictEqual = function (a, b, m) { if (a !== b) throw new Error(m || 'Assertion failed'); };

    var childProcessModule = {
        exec: function (_cmd, _opts, cb) {
            var fn = typeof _opts === 'function' ? _opts : cb;
            if (typeof fn === 'function') setTimeout(function () { fn(new Error('disabled on Vita'), '', ''); }, 0);
            return { on: function () {}, kill: function () {} };
        },
        execSync: function () { return ''; },
        spawn: function () { return { on: function () {}, kill: function () {}, stdout: { on: function () {} }, stderr: { on: function () {} } }; },
        spawnSync: function () { return { status: 1, stdout: '', stderr: '' }; },
        fork: function () { return { on: function () {}, kill: function () {} }; }
    };

    if (G.process && typeof G.process === 'object') {
        if (!G.process.arch) G.process.arch = 'arm';
        if (!G.process.version) G.process.version = 'v16.0.0';
        if (typeof G.process.nextTick !== 'function') {
            G.process.nextTick = function (fn) {
                var a = Array.prototype.slice.call(arguments, 1);
                Promise.resolve().then(function () { fn.apply(null, a); });
            };
        }
    }

    var nwScreenObj = {
        Init: function () {},
        on: function () {},
        off: function () {},
        screens: [{
            id: 0,
            bounds: { x: 0, y: 0, width: 960, height: 544 },
            work_area: { x: 0, y: 0, width: 960, height: 544 },
            scaleFactor: 1,
            isBuiltIn: true,
            rotation: 0,
            touchSupport: 1
        }]
    };
    if (!G.navigator || typeof G.navigator !== 'object') G.navigator = {};
    if (!G.navigator.plugins) {
        G.navigator.plugins = {
            length: 0,
            item: function () { return null; },
            namedItem: function () { return null; },
            refresh: function () {}
        };
    } else if (typeof G.navigator.plugins.namedItem !== 'function') {
        G.navigator.plugins.namedItem = function () { return null; };
    }
    if (typeof G.navigator.getGamepads !== 'function') {
        G.navigator.getGamepads = function () { return []; };
    }
    if (!G.screen || typeof G.screen.width !== 'number') {
        G.screen = { width: 960, height: 544, availWidth: 960, availHeight: 544, colorDepth: 24, pixelDepth: 24 };
    }
    if (G.nw && typeof G.nw === 'object' && !G.nw.Screen) {
        G.nw.Screen = nwScreenObj;
    }

    G.require = function(name) {
        if (name === 'crypto') return cryptoModule;
        if (name === 'os') return osModule;
        if (name === 'zlib') return zlibModule;
        if (name === 'fs') return fsShim();
        if (name === 'path') return pathModule;
        if (name === 'buffer') return { Buffer: BufferShim };
        if (name === 'process') return G.process || {};
        if (name === 'util') return utilModule;
        if (name === 'assert') return assertModule;
        if (name === 'child_process') return childProcessModule;
        if (name === 'nw.gui') {
            var gui = (typeof nativeRequire === 'function') ? nativeRequire('nw.gui') : {};
            if (gui && !gui.Screen) gui.Screen = nwScreenObj;
            if (gui && gui.Window && typeof gui.Window.get === 'function') {
                var origGet = gui.Window.get;
                gui.Window.get = function () {
                    var w = origGet() || {};
                    if (typeof w.isDevToolsOpen !== 'function') w.isDevToolsOpen = function () { return false; };
                    if (typeof w.showDevTools !== 'function') w.showDevTools = function () {};
                    if (typeof w.on !== 'function') w.on = function () {};
                    if (typeof w.enterFullscreen !== 'function') w.enterFullscreen = function () {};
                    if (typeof w.leaveFullscreen !== 'function') w.leaveFullscreen = function () {};
                    if (typeof w.resizeTo !== 'function') w.resizeTo = function () {};
                    if (typeof w.moveTo !== 'function') w.moveTo = function () {};
                    if (typeof w.setMaximumSize !== 'function') w.setMaximumSize = function () {};
                    if (typeof w.setMinimumSize !== 'function') w.setMinimumSize = function () {};
                    return w;
                };
            }
            return gui;
        }
        if (typeof nativeRequire === 'function') {
            var natRes = nativeRequire(name);
            if (natRes && (typeof natRes !== 'object' || Object.keys(natRes).length > 0)) return natRes;
        }
        var cjs = loadCjs(name, '.');
        if (cjs !== CJS_MISS) return cjs;
        return {};
    };

    var CJS_MISS = {};
    var cjsCache = Object.create(null);
    function normalizeCjsPath(p) {
        p = String(p || '').replace(/\\/g, '/');
        var parts = p.split('/');
        var out = [];
        for (var i = 0; i < parts.length; i++) {
            var seg = parts[i];
            if (!seg || seg === '.') continue;
            if (seg === '..') { if (out.length > 0 && out[out.length - 1] !== '..') out.pop(); else out.push('..'); }
            else out.push(seg);
        }
        return (p.charAt(0) === '/' ? '/' : '') + out.join('/');
    }
    function dirnameCjs(p) {
        var idx = p.lastIndexOf('/');
        return idx < 0 ? '.' : (idx === 0 ? '/' : p.slice(0, idx));
    }
    function resolveCjsFile(req, baseDir) {
        var fs = fsShim();
        if (!fs || typeof fs.existsSync !== 'function' || typeof fs.readFileSync !== 'function') return null;
        var base;
        if (req.indexOf('./') === 0 || req.indexOf('../') === 0) {
            base = normalizeCjsPath((baseDir && baseDir !== '.' ? baseDir + '/' : '') + req);
        } else if (req.charAt(0) === '/' || req.indexOf(':/') >= 0) {
            base = req;
        } else {
            // Try game-local path and node_modules
            base = normalizeCjsPath(req);
        }
        var tryFile = function (cand) {
            try {
                if (!fs.existsSync(cand)) return null;
                if (typeof fs.statSync === 'function') {
                    var st = fs.statSync(cand);
                    if (st && typeof st.isDirectory === 'function' && st.isDirectory()) return null;
                }
                return cand;
            } catch (e) { return null; }
        };
        var f = tryFile(base) || tryFile(base + '.js') || tryFile(base + '.json');
        if (f) return f;
        var pkg = tryFile(base + '/package.json');
        if (pkg) {
            try {
                var pj = JSON.parse(fs.readFileSync(pkg, 'utf8'));
                if (pj && pj.main) {
                    var mf = normalizeCjsPath(base + '/' + pj.main);
                    var hit = tryFile(mf) || tryFile(mf + '.js') || tryFile(mf + '/index.js');
                    if (hit) return hit;
                }
            } catch (e) {}
        }
        var idx = tryFile(base + '/index.js') || tryFile(base + '/index.json');
        if (idx) return idx;
        if (req.indexOf('./') !== 0 && req.indexOf('../') !== 0 && req.indexOf('node_modules/') !== 0) {
            return resolveCjsFile('./node_modules/' + req, '.');
        }
        return null;
    }
    function loadCjs(req, baseDir) {
        if (typeof req !== 'string' || !req) return CJS_MISS;
        var resolved = resolveCjsFile(req, baseDir);
        if (!resolved) return CJS_MISS;
        if (cjsCache[resolved]) return cjsCache[resolved].exports;
        var fs = fsShim();
        var code = fs.readFileSync(resolved, 'utf8');
        if (typeof code !== 'string') return CJS_MISS;
        if (code.charCodeAt(0) === 0xFEFF) code = code.slice(1);
        var mod = { id: resolved, filename: resolved, exports: {}, loaded: false };
        cjsCache[resolved] = mod;
        if (/\.json$/i.test(resolved)) {
            mod.exports = JSON.parse(code);
            mod.loaded = true;
            return mod.exports;
        }
        var dir = dirnameCjs(resolved);
        var childReq = function (childName) {
            if (typeof childName === 'string' && (childName.indexOf('./') === 0 || childName.indexOf('../') === 0)) {
                var r = loadCjs(childName, dir);
                if (r !== CJS_MISS) return r;
            }
            return G.require(childName);
        };
        try {
            var fn = new Function('exports', 'require', 'module', '__filename', '__dirname', code);
            fn.call(mod.exports, mod.exports, childReq, mod, resolved, dir);
            mod.loaded = true;
            return mod.exports;
        } catch (e) {
            delete cjsCache[resolved];
            throw e;
        }
    }

    G.Buffer = BufferShim;
    G.TextDecoder = TextDecoderShim;
    G.TextEncoder = TextEncoderShim;
    G.global = G;

    if (G.console) {
        if (typeof G.console.info !== 'function') G.console.info = G.console.log || function () {};
        if (typeof G.console.debug !== 'function') G.console.debug = G.console.log || function () {};
        if (typeof G.console.trace !== 'function') G.console.trace = G.console.log || function () {};
        if (typeof G.console.dir !== 'function') G.console.dir = G.console.log || function () {};
        if (typeof G.console.table !== 'function') G.console.table = G.console.log || function () {};
        if (typeof G.console.group !== 'function') G.console.group = function () {};
        if (typeof G.console.groupCollapsed !== 'function') G.console.groupCollapsed = function () {};
        if (typeof G.console.groupEnd !== 'function') G.console.groupEnd = function () {};
        if (typeof G.console.time !== 'function') G.console.time = function () {};
        if (typeof G.console.timeEnd !== 'function') G.console.timeEnd = function () {};
        if (typeof G.console.clear !== 'function') G.console.clear = function () {};
    }

    // --- console.error: mirror Error stacks (the engine swallows exceptions) --
    if (G.console && typeof G.console.error === 'function') {
        var nativeConsoleError = G.console.error;
        G.console.error = function () {
            var out = [];
            for (var i = 0; i < arguments.length; i++) {
                var a = arguments[i];
                if (a && typeof a === 'object') {
                    // Name the error fully: constructor + message + stack.
                    // The log once showed only a stack for a TypeError, which
                    // hid the actual message for a whole session.
                    var ctor = (a.constructor && a.constructor.name) || typeof a;
                    out.push('[' + ctor + ': ' + (a.message !== undefined ? a.message : a) + ']');
                    out.push(a.stack ? String(a.stack) : String(a));
                }
                else out.push(a);
            }
            return nativeConsoleError.apply(G.console, out);
        };
    }

    // --- window geometry / focus no-ops -----------------------------------------
    // YEP Core Engine's updateResolution() calls window.moveBy()/resizeBy() on
    // every SceneManager.run. A browser accepts them silently; the runtime had no
    // such functions, which aborted the boot with "not a function".
    [G, G.window].forEach(function (W) {
        if (!W) return;
        ['moveBy', 'moveTo', 'resizeBy', 'resizeTo', 'focus', 'blur',
         'scrollTo', 'scrollBy', 'close'].forEach(function (fn) {
            if (typeof W[fn] !== 'function') W[fn] = function () {};
        });
        if (typeof W.devicePixelRatio !== 'number') W.devicePixelRatio = 1;
    });

    // --- alert / confirm / prompt (the engine's failure paths call these) ---
    if (typeof G.alert !== 'function') {
        G.alert = function (msg) {
            if (G.console) G.console.log('[alert] ' + msg);
        };
    }
    if (typeof G.confirm !== 'function') {
        G.confirm = function (msg) {
            if (G.console) G.console.log('[confirm] ' + msg);
            return false;
        };
    }
    if (typeof G.prompt !== 'function') {
        G.prompt = function (msg, defVal) {
            if (typeof G.__hrpgOpenOsk === 'function') {
                return G.__hrpgOpenOsk(
                    msg !== undefined && msg !== null ? String(msg) : 'Input',
                    defVal !== undefined && defVal !== null ? String(defVal) : '',
                    128,
                    false
                );
            }
            if (G.console) G.console.log('[prompt] ' + msg);
            return null;
        };
    }

    // --- atob / btoa (the engine's bootstrap and DRM check decode base64) ---
    if (typeof G.atob !== 'function') {
        G.atob = function (s) {
            var bytes = b64decode(String(s));
            var str = '';
            for (var i = 0; i < bytes.length; i++) str += String.fromCharCode(bytes[i]);
            return str;
        };
    }
    if (typeof G.btoa !== 'function') {
        G.btoa = function (s) {
            s = String(s);
            var bytes = new Uint8Array(s.length);
            for (var i = 0; i < s.length; i++) bytes[i] = s.charCodeAt(i) & 0xff;
            return b64encode(bytes);
        };
    }

    if (typeof G.EventTarget === 'undefined') G.EventTarget = function EventTarget() {};
    if (typeof G.Node === 'undefined') G.Node = function Node() {};
    if (typeof G.Element === 'undefined') G.Element = function Element() {};
    if (typeof G.HTMLElement === 'undefined') G.HTMLElement = function HTMLElement() {};
    if (G.document && typeof G.document.hasFocus !== 'function') {
        G.document.hasFocus = function () { return true; };
    }
    if (G.document && typeof G.document.visibilityState === 'undefined') {
        G.document.visibilityState = 'visible';
        G.document.hidden = false;
    }

    // PIXI 5 BitmapFontLoader runs `data instanceof XMLDocument` on every
    // PIXI.Loader resource; without the global it throws inside a timer and
    // the loader never completes (Saihate Station's ApngPicture boot wait).
    if (typeof G.XMLDocument === 'undefined') G.XMLDocument = function XMLDocument() {};

    // Guard PIXI WebGL filter plugins (OMORI / YEP_FilterController / pixi-filters)
    // under CanvasRenderer so constructing or updating filter uniforms never throws
    // when renderer.gl / filterManager is absent.
    G.__hrpgInstallPixiFilterGuards = function() {
        if (typeof G.PIXI === 'undefined' || !G.PIXI) return;
        if (!G.PIXI.filters) G.PIXI.filters = {};
        if (typeof G.PIXI.Filter !== 'function') {
            G.PIXI.Filter = function Filter() {
                this.enabled = false;
                this.padding = 0;
                this.uniforms = {};
            };
        }
        var noopNames = [
            'GlitchFilter', 'NoiseFilter', 'CRTFilter', 'BlurFilter', 'BloomFilter',
            'AdvancedBloomFilter', 'ZoomBlurFilter', 'ShockwaveFilter', 'DisplacementFilter',
            'TwistFilter', 'BulgePinchFilter', 'RGBSplitFilter', 'PixelateFilter',
            'AdjustmentFilter', 'MotionBlurFilter', 'RadialBlurFilter', 'GodrayFilter',
            'ReflectionFilter', 'GlowFilter', 'EmbossFilter', 'CrossHatchFilter',
            'DotFilter', 'AsciiFilter', 'OldFilmFilter', 'ColorMatrixFilter',
            'OutlineFilter', 'DropShadowFilter', 'TiltShiftFilter', 'KawaseBlurFilter'
        ];
        for (var i = 0; i < noopNames.length; i++) {
            var fnName = noopNames[i];
            if (typeof G.PIXI.filters[fnName] !== 'function') {
                G.PIXI.filters[fnName] = function NoopPixiFilter() {
                    this.enabled = false;
                    this.padding = 0;
                    this.uniforms = {};
                    this.matrix = [1,0,0,0,0, 0,1,0,0,0, 0,0,1,0,0, 0,0,0,1,0];
                    this.brightness = function() {};
                    this.contrast = function() {};
                    this.saturate = function() {};
                    this.desaturate = function() {};
                    this.hue = function() {};
                    this.greyscale = function() {};
                    this.sepia = function() {};
                    this.negative = function() {};
                    this.reset = function() {};
                };
            }
        }
    };

    // --- process: fill in fallback defaults only when jsbridge left them unset ---
    if (typeof G.process === 'object' && G.process) {
        if (!G.process.env) G.process.env = {};
        if (!G.process.env.APPDATA) G.process.env.APPDATA = '.';
        if (!G.process.env.TEMP) G.process.env.TEMP = G.process.env.APPDATA;
        if (!G.process.versions) G.process.versions = {};
        G.process.versions.nw = G.process.versions.nw || '0.0.0';
        G.process.versions.node = G.process.versions.node || '0.0.0';
        G.process.versions['nw-flavor'] = 'normal';
        G.process.versions.vita = '1';
        if (!G.process.execPath) G.process.execPath = './eboot.bin';
        if (!G.process.cwd) G.process.cwd = function() { return '.'; };
        if (!G.process.pid) G.process.pid = 1;
        // versions.node makes Emscripten builds (MZ vorbisdecoder.js) take
        // their Node branch, which reads argv and registers process events.
        // Under NW.js those Node-side handlers never see page rejections, so
        // a no-op registration matches what the game gets there.
        if (!Array.isArray(G.process.argv)) G.process.argv = ['nw', 'index.html'];
        if (typeof G.process.on !== 'function') G.process.on = function () { return G.process; };
        if (typeof G.process.exit !== 'function') G.process.exit = function () {};
        // Perf.time()/Perf.ms() call process.hrtime() on every logged step; without
        // it the whole language-loading pass throws "not a function".
        if (typeof G.process.hrtime !== 'function') {
            G.process.hrtime = function (prev) {
                var ms = Date.now();
                var sec = Math.floor(ms / 1000);
                var nsec = (ms - sec * 1000) * 1000000;
                if (prev) {
                    var ds = sec - prev[0], dn = nsec - prev[1];
                    if (dn < 0) { ds -= 1; dn += 1000000000; }
                    return [ds, dn];
                }
                return [sec, nsec];
            };
            if (typeof BigInt === 'function') {
                G.process.hrtime.bigint = function () { return BigInt(Date.now()) * BigInt(1000000); };
            }
        }
        if (typeof G.process.memoryUsage !== 'function') {
            G.process.memoryUsage = function () {
                return { rss: 33554432, heapTotal: 16777216, heapUsed: 8388608, external: 0 };
            };
        }
    }

    // Debug hook (also used by the host-side shim tests).
    G.__sha256hex = function(s) { return toHex(sha256Bytes(toBytes(s))); };
})();

// ---------------------------------------------------------------------------
// fetch / Response / Headers — Coffin's AudioStreaming plugin runs
// `fetch('').catch(...)` at load time; when the global is missing the whole
// plugin aborts and the hidden-code bootstrap never runs. Browsers and nw.js
// always have it, QuickJS does not, so implement it over the runtime's XHR.
(function (G) {
    if (typeof G.fetch === 'function') {
        return;
    }

    function headersStub() {
        return {
            get: function () { return null; },
            has: function () { return false; },
            forEach: function () {},
        };
    }

    // Chunk size for body.getReader(): the AudioStreaming plugin feeds each
    // chunk to its incremental ogg decoder, so chunks must be fresh copies
    // (the game's Decrypter mutates them in place).
    var FETCH_CHUNK = 65536;

    function flog(msg) {
        if (G.console && typeof G.console.log === 'function') {
            G.console.log('[fetch] ' + msg);
        }
    }

    function sliceChunk(u8, off, n) {
        if (u8.slice) return u8.slice(off, off + n);
        if (u8.subarray) return new Uint8Array(u8.subarray(off, off + n));
        var c = new Uint8Array(n);
        for (var i = 0; i < n; i++) c[i] = u8[off + i];
        return c;
    }

    function makeResponse(status, data, url) {
        var ab = null;
        if (data instanceof ArrayBuffer) {
            ab = data;
        } else if (data && data.buffer instanceof ArrayBuffer) {
            ab = data.buffer;
        }
        var total = ab ? ab.byteLength : 0;
        var tag = (url || '(empty-probe)') + ' status=' + status + ' bytes=' + total;
        flog('GET ' + tag);
        var full = ab ? new Uint8Array(ab) : null;
        var response = {
            ok: status >= 200 && status < 300,
            status: status,
            statusText: '',
            url: url || '',
            headers: headersStub(),
            body: {
                getReader: function () {
                    // Decoder libraries can replace their factory after the XHR
                    // that loaded them has resolved. Bind the native bridge at
                    // the last boundary before a consumer starts its decoder.
                    try { if (G.__tryAudioSwap) G.__tryAudioSwap(); } catch (e) {}
                    var off = 0;
                    var nreads = 0;
                    flog('getReader ' + tag);
                    return {
                        read: function () {
                            if (!full || off >= total) {
                                flog('read done ' + tag + ' reads=' + nreads);
                                return Promise.resolve({ done: true, value: undefined });
                            }
                            var n = Math.min(FETCH_CHUNK, total - off);
                            var value = sliceChunk(full, off, n);
                            off += n;
                            nreads++;
                            flog('read ' + tag + ' off=' + off + ' reads=' + nreads);
                            return Promise.resolve({ done: false, value: value });
                        },
                        cancel: function () {
                            off = total;
                            return Promise.resolve();
                        },
                        releaseLock: function () {},
                    };
                },
            },
            arrayBuffer: function () {
                flog('arrayBuffer ' + tag);
                return Promise.resolve(ab || new ArrayBuffer(0));
            },
            text: function () {
                if (typeof data === 'string') return Promise.resolve(data);
                if (ab) return Promise.resolve(new G.TextDecoder('utf-8').decode(new Uint8Array(ab)));
                return Promise.resolve('');
            },
            blob: function () { return Promise.resolve(data); },
        };
        response.json = function () { return response.text().then(function (t) { return JSON.parse(t); }); };
        return response;
    }

    G.fetch = function (url, options) {
        options = options || {};
        return new Promise(function (resolve, reject) {
            // AudioStreaming probes the global with fetch(''): resolve (don't
            // reject) so its catch() does not set window.cordova, which would
            // switch the plugin to the XMLHttpRequest+Response path.
            if (!url) {
                resolve(makeResponse(404, new ArrayBuffer(0), ''));
                return;
            }
            var xhr;
            try {
                xhr = new XMLHttpRequest();
                xhr.open(options.method || 'GET', url, true);
                xhr.responseType = 'arraybuffer';
                xhr.onload = function () {
                    resolve(makeResponse(xhr.status || 0, xhr.response, url));
                    // Decoder modules can arrive after this shim is evaluated.
                    // Drive installation from real I/O completion as well as
                    // timers (some embedded runtimes do not implement timers).
                    try { if (G.__tryAudioSwap) G.__tryAudioSwap(); } catch (e) {}
                };
                xhr.onerror = function () {
                    reject(new TypeError('fetch failed: ' + url));
                };
                xhr.send(options.body || null);
            } catch (e) {
                reject(e);
            }
        });
    };

    if (typeof G.Response !== 'function') {
        G.Response = function (body, init) {
            init = init || {};
            return makeResponse(init.status || 200, body, '');
        };
    }
    if (typeof G.Headers !== 'function') {
        G.Headers = function () { return headersStub(); };
    }
})((typeof globalThis !== 'undefined') ? globalThis : this);

// Native stbvorbis fast path. The scripted asm.js decoder needs ~15 s per
// 64 KiB chunk on this CPU, which starves boot while title audio streams.
// When the game's own decoder library arrives, swap its factory for one that
// accumulates the streamed chunks and decodes once natively, keeping the
// exact inCallback/outCallback protocol (whole-track PCM result, then eof).
// Game-agnostic: keys on the stbvorbis library entry point, not any game.
(function (G) {
    function flog(m) {
        if (G.console && typeof G.console.log === 'function') {
            G.console.log('[audio] ' + m);
        }
    }
    function tryInstall() {
        var stb = G.stbvorbis;
        if (!stb || typeof stb.decodeStream !== 'function') return false;
        if (stb.decodeStream.__vbisWrapped) {
            G.__vbisInstalled = true;
            return true;
        }
        if (typeof G.__nativeVorbisDecode !== 'function') return false;
        var orig = stb.decodeStream;
        var wrapped = function (outCallback) {
            // Set by the song-stream module while a BGM/BGS/ME loader runs.
            var owner = G.__vitaSongOwner;
            G.__vitaSongOwner = null;
            if (G.__vbisFallback && !owner) return orig(outCallback);
            flog('native decodeStream factory');
            var parts = [];
            return function (input) {
                if ((!input || input.eof) && owner && G.__vitaSongStreamAdopt &&
                    G.__vitaSongStreamAdopt(owner, parts)) {
                    parts = null;
                    return;
                }
                if (owner && G.__vbisFallback) {
                    // Already on the scripted decoder: replay into it.
                    owner = null;
                    var sfb = orig(outCallback);
                    parts.forEach(function (part) { sfb({ data: part, eof: false }); });
                    parts = null;
                    sfb({ data: null, eof: true });
                    return;
                }
                if ((!input || input.eof) && typeof G.__nativeVorbisOpen === 'function') {
                    // Chunked: about a second per read, two reads per tick, so
                    // neither the song nor its float copy is built in one piece.
                    var h = G.__nativeVorbisOpen(parts);
                    if (typeof h === 'number' && h > 0) {
                        parts = null;
                        var pump = function () {
                            for (var k = 0; k < 2; k++) {
                                var r = G.__nativeVorbisRead(h, 44100);
                                if (!r) {
                                    outCallback({ data: null, sampleRate: 0, eof: true, error: null });
                                    return;
                                }
                                if (r.error) {
                                    G.__nativeVorbisClose(h);
                                    flog('native stream read failed (' + r.error + ')');
                                    outCallback({ data: null, sampleRate: 0, eof: false, error: r.error });
                                    return;
                                }
                                outCallback({ data: r.data, sampleRate: r.sampleRate, eof: false, error: null });
                            }
                            G.setTimeout(pump, 0);
                        };
                        pump();
                        return;
                    }
                    flog('native stream open failed (' + ((h && h.error) || '?') + '), trying whole-track decode');
                }
                if (!input || input.eof) {
                    var res = null, err = null;
                    try {
                        res = G.__nativeVorbisDecode(parts);
                    } catch (e) {
                        err = String((e && e.message) || e);
                    }
                    if (err || !res || res.error || !res.data || !res.data.length) {
                        G.__vbisFallback = true;
                        flog('native decode failed (' +
                            (err || (res && res.error) || '?') +
                            '), falling back to scripted');
                        var fb = orig(outCallback);
                        parts.forEach(function (part) { fb({data:part, eof:false}); });
                        parts = null;
                        fb({ data: null, eof: true });
                        return;
                    }
                    parts = null;
                    outCallback({ data: res.data, sampleRate: res.sampleRate,
                                  eof: false, error: null });
                    outCallback({ data: null, sampleRate: 0, eof: true, error: null });
                } else {
                    parts.push(input.data);
                }
            };
        };
        try { wrapped.__vbisWrapped = true; } catch (e) {}
        // PluginManager may load the same library more than once. A late
        // assignment must keep the native bridge, not silently restore asm.js.
        try {
            Object.defineProperty(stb, 'decodeStream', {
                configurable:true, enumerable:true,
                get:function () { return wrapped; },
                set:function (factory) {
                    if (factory === wrapped) return;
                    if (typeof factory === 'function') {
                        orig = factory;
                        flog('decoder factory reassigned; native bridge retained');
                    }
                }
            });
        } catch (e) { stb.decodeStream = wrapped; }
        if (stb.decodeStream !== wrapped) {
            flog('native decodeStream installation rejected');
            return false;
        }
        G.__vbisInstalled = true;
        flog('native decodeStream installed');
        if (G.__vitaSongStreamsSoon) G.__vitaSongStreamsSoon();
        return true;
    }
    G.__tryAudioSwap = tryInstall;
    if (!tryInstall() && typeof G.setInterval === 'function') {
        var timer = G.setInterval(function () {
            if (tryInstall() && typeof G.clearInterval === 'function') {
                G.clearInterval(timer);
            }
        }, 500);
    }
})(typeof globalThis !== 'undefined' ? globalThis : this);

// Song streams for streaming-plugin MV games (AudioStreaming.js and similar:
// WebAudio.prototype._loading(reader) feeding stbvorbis.decodeStream). For
// BGM/BGS/ME the game's own reader and decrypter still supply the bytes, but
// the whole compressed song goes to a native stream that the mixer thread
// decodes. Playback no longer depends on the frame rate, chunks cannot leave
// gaps, and no whole-song PCM is kept. Sound effects keep the buffer path.
(function (G) {
    function flog(m) {
        if (G.console && typeof G.console.log === 'function') G.console.log('[audio] ' + m);
    }
    function now() {
        return (G.performance && G.performance.now) ? G.performance.now() : Date.now();
    }
    G.__vitaInstallMvSongStreams = function () {
        var W = G.WebAudio;
        if (!W || !W.prototype || W.prototype.__vitaSongStreams) return true;
        var p = W.prototype;
        if (typeof p._loading !== 'function' || typeof p._onDecode !== 'function' ||
            typeof G.__nativeStreamOpenBytes !== 'function' ||
            typeof G.__nativeStreamCtl !== 'function') return false;
        var ctl = G.__nativeStreamCtl;
        var stock = { play: p.play, stop: p.stop, seek: p.seek,
                      fadeIn: p.fadeIn, fadeOut: p.fadeOut };
        var volDesc = Object.getOwnPropertyDescriptor(p, 'volume');
        var active = [];
        var opened = [];   // instances holding a native stream, oldest first
        var kMaxOpen = 6;
        var registry = typeof G.FinalizationRegistry === 'function' ?
            new G.FinalizationRegistry(function (id) { ctl(5, id); }) : null;

        function song(self) {
            return /(^|\/)audio\/(bgm|bgs|me)\//i.test(String(self._url || ''));
        }
        function master() {
            return typeof W._masterVolume === 'number' ? W._masterVolume : 1;
        }
        function fadeFactor(self) {
            var f = self._vitaFade;
            if (!f) return self._vitaFadeLevel == null ? 1 : self._vitaFadeLevel;
            var k = f.dur > 0 ? (now() - f.t0) / f.dur : 1;
            if (k >= 1) {
                self._vitaFade = null;
                self._vitaFadeLevel = f.to;
                return f.to;
            }
            return f.from + (f.to - f.from) * (k < 0 ? 0 : k);
        }
        function level(self) {
            var v = (typeof self._volume === 'number' ? self._volume : 1) * fadeFactor(self) * master();
            return v < 0 ? 0 : (v > 1 ? 1 : v);
        }
        function track(self) {
            if (active.indexOf(self) < 0) active.push(self);
        }
        function untrack(self) {
            var i = active.indexOf(self);
            if (i >= 0) active.splice(i, 1);
        }
        function tick() {
            for (var i = active.length - 1; i >= 0; i--) {
                var a = active[i];
                if (!a._vitaStream || !a._isPlaying) { active.splice(i, 1); continue; }
                if (a._vitaFade) ctl(2, a._vitaStream, level(a));
                if (!a._loop && !ctl(4, a._vitaStream)) a.stop();
            }
        }
        if (typeof G.setInterval === 'function') G.setInterval(tick, 50);

        // The game's loader (stock plugin or its own decrypting version) still
        // reads and decrypts; it hands the final bytes to stbvorbis.decodeStream,
        // whose native wrapper asks us to adopt them as a song stream.
        function wrapLoading(fn) {
            if (typeof fn !== 'function' || fn.__vitaSongOwner) return fn;
            var w = function () {
                G.__vitaSongOwner = (song(this) && !G.__vitaSongStreamsOff) ? this : null;
                try { return fn.apply(this, arguments); }
                finally { G.__vitaSongOwner = null; }
            };
            w.__vitaSongOwner = true;
            return w;
        }
        var loadingFn = wrapLoading(p._loading);
        Object.defineProperty(p, '_loading', {
            configurable: true, enumerable: true,
            get: function () { return loadingFn; },
            set: function (fn) { loadingFn = wrapLoading(fn); }
        });
        G.__vitaSongStreamAdopt = function (self, parts) {
            var info = G.__nativeStreamOpenBytes(parts, String(self._url || ''));
            if (!info) {
                flog('song stream open failed, decoding in chunks: ' + self._url);
                return false;
            }
            self._vitaStream = info.id;
            if (registry) registry.register(self, info.id);
            opened.push(self);
            // Keep a few songs open (BGM, BGS, ME and the ones they resume).
            // A closed one reloads itself if it is played again.
            for (var oi = 0; opened.length > kMaxOpen && oi < opened.length; ) {
                var old = opened[oi];
                if (old === self || old._isPlaying || old._autoPlay) { oi++; continue; }
                ctl(5, old._vitaStream);
                old._vitaStream = 0;
                old._vitaClosed = true;
                old._isReady = false;
                opened.splice(oi, 1);
            }
            self._totalTime = info.duration;
            self._loadedTime = info.duration;
            self._sampleRate = info.sampleRate;
            self._loopStart = info.loopLength > 0 ? info.loopStart : 0;
            self._loopLength = info.loopLength > 0 ? info.loopLength : info.duration;
            self._isReady = true;
            self._onLoad();
            return true;
        };
        p.play = function (loop, offset) {
            if (!this._vitaStream && this._vitaClosed) {
                this._vitaClosed = false;
                stock.play.apply(this, arguments);
                this._load(this._url);
                return;
            }
            if (!this._vitaStream) return stock.play.apply(this, arguments);
            this._vitaFade = null;
            this._vitaFadeLevel = null;
            this._autoPlay = true;
            this._loop = !!loop;
            offset = offset || 0;
            if (this._loop && this._loopLength > 0) {
                while (offset >= this._loopStart + this._loopLength) offset -= this._loopLength;
            }
            if (!(offset < this._totalTime)) offset = 0;
            this._offset = offset;
            this._isPlaying = true;
            ctl(0, this._vitaStream, this._loop ? 1 : 0, level(this), offset);
            track(this);
        };
        p.stop = function () {
            if (!this._vitaStream) return stock.stop.apply(this, arguments);
            var was = this._isPlaying;
            this._isPlaying = false;
            this._autoPlay = false;
            this._vitaFade = null;
            this._vitaFadeLevel = null;
            ctl(1, this._vitaStream);
            untrack(this);
            if (this._stopListeners && was) {
                this._stopListeners.forEach(function (l) { l(); });
                this._stopListeners.length = 0;
            }
        };
        p.seek = function () {
            if (!this._vitaStream) return stock.seek.apply(this, arguments);
            return this._isPlaying ? ctl(3, this._vitaStream) : 0;
        };
        p.fadeIn = function (duration) {
            if (!song(this)) return stock.fadeIn.apply(this, arguments);
            if (this._vitaStream) {
                this._vitaFade = { from: 0, to: 1, t0: now(), dur: duration * 1000 };
                if (this._isPlaying) { ctl(2, this._vitaStream, level(this)); track(this); }
            } else if (this._autoPlay) {
                this.addLoadListener(function () { this.fadeIn(duration); }.bind(this));
            }
        };
        p.fadeOut = function (duration) {
            if (!this._vitaStream) return stock.fadeOut.apply(this, arguments);
            this._vitaFade = { from: fadeFactor(this), to: 0, t0: now(), dur: duration * 1000 };
            this._autoPlay = false;
        };
        if (volDesc && volDesc.set) {
            Object.defineProperty(p, 'volume', {
                configurable: true,
                get: volDesc.get,
                set: function (value) {
                    volDesc.set.call(this, value);
                    if (this._vitaStream && this._isPlaying) ctl(2, this._vitaStream, level(this));
                }
            });
        }
        var stockMaster = W.setMasterVolume;
        if (typeof stockMaster === 'function') {
            W.setMasterVolume = function (value) {
                stockMaster.apply(this, arguments);
                active.forEach(function (a) { if (a._vitaStream) ctl(2, a._vitaStream, level(a)); });
            };
        }
        p.__vitaSongStreams = true;
        flog('song streams installed (native mixer)');
        return true;
    };
    // The WebAudio hooks this needs (_loading/_onDecode) can come from a
    // plugin loaded after the decoder (The Coffin of Andy and Leyley:
    // stbvorbis_stream.js, then AudioStreaming.js). The native decoder stub
    // makes the decoder ready at once, so the first try can be too early.
    // Keep trying until the hooks exist; songs created before that still
    // play through the chunked decoder.
    var songRetry = null;
    G.__vitaSongStreamsSoon = function () {
        var ok = false;
        try { ok = G.__vitaInstallMvSongStreams(); } catch (e) {}
        if (ok || songRetry || typeof G.setInterval !== 'function') return;
        var tries = 0;
        songRetry = G.setInterval(function () {
            var done = false;
            try { done = G.__vitaInstallMvSongStreams(); } catch (e) {}
            if (done || ++tries >= 1200) {
                if (typeof G.clearInterval === 'function') G.clearInterval(songRetry);
                if (!done) flog('song streams not installed: WebAudio hooks missing');
            }
        }, 50);
    };
    if (G.__vbisInstalled) G.__vitaSongStreamsSoon();
})(typeof globalThis !== 'undefined' ? globalThis : this);

// ---- <video> element: browser loading and event semantics ------------------------------
// The native element only loads on an explicit load() and has no-op addEventListener.
// Browsers start loading as soon as src is set and fire listener events; plugins such as
// YSP_VideoPlayer (Felvidek) set src, wrap the element in PIXI.Texture.fromVideo and wait
// for 'canplay'. Without this the game's "loop until isReady()" event spun forever.
(function (G) {
    var doc = G.document;
    if (!doc || typeof doc.createElement !== 'function' || doc.__vitaVideoShim) return;
    doc.__vitaVideoShim = true;
    var EVENTS = ['loadstart', 'loadedmetadata', 'loadeddata', 'canplay', 'canplaythrough',
                  'play', 'playing', 'pause', 'ended', 'error'];
    var origCreate = doc.createElement;
    doc.createElement = function (tag) {
        var el = origCreate.apply(this, arguments);
        if (!el || String(tag).toLowerCase() !== 'video' || el.__vitaVideo) return el;
        el.__vitaVideo = true;
        var listeners = {}, handlers = {};
        function dispatch(type) {
            var ev = { type: type, target: el, currentTarget: el,
                       preventDefault: function () {}, stopPropagation: function () {} };
            var h = handlers[type];
            if (typeof h === 'function') {
                try { h.call(el, ev); } catch (e) { console.error('[video] on' + type + ' handler: ' + (e && e.stack || e)); }
            }
            var list = (listeners[type] || []).slice();
            for (var i = 0; i < list.length; i++) {
                try { list[i].call(el, ev); } catch (e2) { console.error('[video] ' + type + ' listener: ' + (e2 && e2.stack || e2)); }
            }
        }
        el.addEventListener = function (type, fn) {
            if (typeof fn !== 'function') return;
            var l = listeners[type] || (listeners[type] = []);
            if (l.indexOf(fn) < 0) l.push(fn);
        };
        el.removeEventListener = function (type, fn) {
            var l = listeners[type];
            if (!l) return;
            var i = l.indexOf(fn);
            if (i >= 0) l.splice(i, 1);
        };
        el.dispatchEvent = function (ev) { if (ev && ev.type) dispatch(ev.type); return true; };
        // The native side calls el.onloadeddata / onended / onerror; route those through
        // dispatch so listeners hear them too, and follow loadeddata with the events a
        // browser fires next.
        var autoplay = false;
        EVENTS.forEach(function (type) {
            var fire = type === 'loadeddata'
                ? function () {
                    if (!el.videoWidth) { el.videoWidth = 16; el.videoHeight = 16; }
                    dispatch('loadedmetadata'); dispatch('loadeddata');
                    dispatch('canplay'); dispatch('canplaythrough');
                    if (autoplay && el.paused && !el.ended) el.play();
                }
                : type === 'error'
                ? function () {
                    // A movie the Vita cannot decode (e.g. above 720p) must not
                    // leave the game waiting forever on video.ended: report the
                    // error, then finish it as if it had played to the end.
                    dispatch('error');
                    if (!el.ended) { el.ended = true; el.paused = true; dispatch('ended'); }
                }
                : function () { dispatch(type); };
            Object.defineProperty(el, 'on' + type, {
                configurable: true, enumerable: true,
                get: function () { return handlers[type] ? fire : (listeners[type] && listeners[type].length) || type === 'loadeddata' || type === 'error' ? fire : null; },
                set: function (f) { handlers[type] = typeof f === 'function' ? f : null; }
            });
        });
        Object.defineProperty(el, 'autoplay', {
            configurable: true, enumerable: true,
            get: function () { return autoplay; },
            set: function (v) {
                autoplay = !!v;
                if (autoplay && el.readyState >= 2 && el.paused && !el.ended) {
                    el.play();
                }
            }
        });
        var src = '', loadCalled = false;
        var nativeLoad = el.load, nativePlay = el.play, nativePause = el.pause, nativeRemoveAttr = el.removeAttribute;
        el.load = function () {
            loadCalled = true;
            el.ended = false;
            if (!src) { el.readyState = 0; return; }
            return nativeLoad.apply(el, arguments);
        };
        el.play = function () {
            var r = nativePlay.apply(el, arguments);
            if (!el.paused) { dispatch('play'); dispatch('playing'); }
            return r;
        };
        el.pause = function () {
            var was = el.paused;
            var r = nativePause.apply(el, arguments);
            if (!was && el.paused) dispatch('pause');
            return r;
        };
        Object.defineProperty(el, 'src', {
            configurable: true, enumerable: true,
            get: function () { return src; },
            set: function (v) {
                src = v == null ? '' : String(v);
                if (!src) return;
                loadCalled = false;
                // Browser: setting src starts loading. Stock MV code calls load() itself
                // right after, so only load here if nobody did by the next microtask.
                Promise.resolve().then(function () {
                    if (!loadCalled && el.src === src && el.preload !== 'none') el.load();
                });
            }
        });
        el.removeAttribute = function (name) {
            if (String(name).toLowerCase() === 'src') { src = ''; return; }
            if (typeof nativeRemoveAttr === 'function') return nativeRemoveAttr.apply(el, arguments);
        };
        el.setAttribute = (function (orig) {
            return function (name, value) {
                var low = String(name).toLowerCase();
                if (low === 'src') { el.src = value; return; }
                if (low === 'autoplay') { el.autoplay = true; return; }
                if (typeof orig === 'function') return orig.apply(el, arguments);
            };
        })(el.setAttribute);
        return el;
    };
})(typeof globalThis !== 'undefined' ? globalThis : this);

// ---- CanvasRenderingContext2D.createImageData ----------------------------------------
// Missing from the native context: PixiApngAndGif (Saihate Station) builds its
// frames with it and threw "a.createImageData is not a function" at boot.
(function (G) {
    var doc = G.document;
    if (!doc || typeof doc.createElement !== 'function') return;
    var probe = doc.createElement('canvas');
    probe.width = 1; probe.height = 1;
    var ctx = probe.getContext && probe.getContext('2d');
    var proto = ctx && Object.getPrototypeOf(ctx);
    if (!proto) return;
    if (typeof G.CanvasRenderingContext2D === 'undefined') {
        function CanvasRenderingContext2D() { throw new TypeError('Illegal constructor'); }
        CanvasRenderingContext2D.prototype = proto;
        G.CanvasRenderingContext2D = CanvasRenderingContext2D;
    }
    if (typeof proto.createImageData !== 'function') {
        proto.createImageData = function (w, h) {
            if (w && typeof w === 'object') { h = w.height; w = w.width; }
            w = Math.abs(w | 0); h = Math.abs(h | 0);
            return { width: w, height: h, data: new Uint8ClampedArray(w * h * 4) };
        };
    }
    // Track current path point and polyfill curve/rounded-rect path methods
    // (needed by Nymphomania Priestess UI plugins and PixiJS v7 Graphics).
    if (typeof proto.quadraticCurveTo !== 'function' || typeof proto.bezierCurveTo !== 'function') {
        var origBeginPath = proto.beginPath;
        var origMoveTo = proto.moveTo;
        var origLineTo = proto.lineTo;
        var origRect = proto.rect;
        var origArc = proto.arc;
        var origClosePath = proto.closePath;
        if (typeof origBeginPath === 'function') {
            proto.beginPath = function () {
                this.__px = 0; this.__py = 0; this.__sx = 0; this.__sy = 0; this.__hp = false;
                return origBeginPath.apply(this, arguments);
            };
        }
        if (typeof origMoveTo === 'function') {
            proto.moveTo = function (x, y) {
                this.__px = this.__sx = +x || 0; this.__py = this.__sy = +y || 0; this.__hp = true;
                return origMoveTo.apply(this, arguments);
            };
        }
        if (typeof origLineTo === 'function') {
            proto.lineTo = function (x, y) {
                if (!this.__hp) { this.__sx = +x || 0; this.__sy = +y || 0; this.__hp = true; }
                this.__px = +x || 0; this.__py = +y || 0;
                return origLineTo.apply(this, arguments);
            };
        }
        if (typeof origRect === 'function') {
            proto.rect = function (x, y, w, h) {
                this.__px = this.__sx = +x || 0; this.__py = this.__sy = +y || 0; this.__hp = true;
                return origRect.apply(this, arguments);
            };
        }
        if (typeof origArc === 'function') {
            proto.arc = function (x, y, r, sa, ea, ccw) {
                this.__px = (+x || 0) + Math.cos(+ea || 0) * (+r || 0);
                this.__py = (+y || 0) + Math.sin(+ea || 0) * (+r || 0);
                this.__hp = true;
                return origArc.apply(this, arguments);
            };
        }
        if (typeof origClosePath === 'function') {
            proto.closePath = function () {
                if (this.__hp) { this.__px = this.__sx; this.__py = this.__sy; }
                return origClosePath.apply(this, arguments);
            };
        }
        if (typeof proto.quadraticCurveTo !== 'function') {
            proto.quadraticCurveTo = function (cpx, cpy, x, y) {
                var x0 = this.__hp ? this.__px : +cpx || 0;
                var y0 = this.__hp ? this.__py : +cpy || 0;
                var steps = 10;
                for (var i = 1; i <= steps; i++) {
                    var t = i / steps, mt = 1 - t;
                    var px = mt * mt * x0 + 2 * mt * t * cpx + t * t * x;
                    var py = mt * mt * y0 + 2 * mt * t * cpy + t * t * y;
                    this.lineTo(px, py);
                }
            };
        }
        if (typeof proto.bezierCurveTo !== 'function') {
            proto.bezierCurveTo = function (cp1x, cp1y, cp2x, cp2y, x, y) {
                var x0 = this.__hp ? this.__px : +cp1x || 0;
                var y0 = this.__hp ? this.__py : +cp1y || 0;
                var steps = 12;
                for (var i = 1; i <= steps; i++) {
                    var t = i / steps, mt = 1 - t;
                    var px = mt * mt * mt * x0 + 3 * mt * mt * t * cp1x + 3 * mt * t * t * cp2x + t * t * t * x;
                    var py = mt * mt * mt * y0 + 3 * mt * mt * t * cp1y + 3 * mt * t * t * cp2y + t * t * t * y;
                    this.lineTo(px, py);
                }
            };
        }
        if (typeof proto.ellipse !== 'function') {
            proto.ellipse = function (x, y, rx, ry, rot, sa, ea, ccw) {
                var steps = 24;
                var cosR = Math.cos(rot || 0), sinR = Math.sin(rot || 0);
                var delta = ea - sa;
                if (ccw && delta > 0) delta -= Math.PI * 2;
                else if (!ccw && delta < 0) delta += Math.PI * 2;
                for (var i = 0; i <= steps; i++) {
                    var a = sa + delta * (i / steps);
                    var lx = Math.cos(a) * rx, ly = Math.sin(a) * ry;
                    var px = x + lx * cosR - ly * sinR;
                    var py = y + lx * sinR + ly * cosR;
                    if (i === 0 && !this.__hp) this.moveTo(px, py);
                    else this.lineTo(px, py);
                }
            };
        }
        if (typeof proto.roundRect !== 'function') {
            proto.roundRect = function (x, y, w, h, radii) {
                var r = Array.isArray(radii) ? (+radii[0] || 0) : (+radii || 0);
                r = Math.max(0, Math.min(r, Math.abs(w) * 0.5, Math.abs(h) * 0.5));
                this.moveTo(x + r, y);
                this.lineTo(x + w - r, y);
                this.quadraticCurveTo(x + w, y, x + w, y + r);
                this.lineTo(x + w, y + h - r);
                this.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
                this.lineTo(x + r, y + h);
                this.quadraticCurveTo(x, y + h, x, y + h - r);
                this.lineTo(x, y + r);
                this.quadraticCurveTo(x, y, x + r, y);
                this.closePath();
            };
        }
    }
})(typeof globalThis !== 'undefined' ? globalThis : this);

// ---- Minimal DOM query / element helpers (sweetalert, modManager, UI plugins) --------
(function (G) {
    var doc = G.document;
    if (!doc) return;
    function makeClassList() {
        var set = [];
        return {
            add: function () { for (var i = 0; i < arguments.length; i++) if (set.indexOf(arguments[i]) < 0) set.push(arguments[i]); },
            remove: function () { for (var i = 0; i < arguments.length; i++) { var k = set.indexOf(arguments[i]); if (k >= 0) set.splice(k, 1); } },
            toggle: function (c, force) { var has = set.indexOf(c) >= 0; if (force === true || (force === undefined && !has)) { this.add(c); return true; } this.remove(c); return false; },
            contains: function (c) { return set.indexOf(c) >= 0; },
            toString: function () { return set.join(' '); }
        };
    }
    function enrichEl(el) {
        if (!el || typeof el !== 'object' || el.__hrpgDomEnriched) return el;
        el.__hrpgDomEnriched = true;
        if (!el.style) el.style = {};
        if (!el.classList) el.classList = makeClassList();
        if (!el.dataset) el.dataset = {};
        if (!el.children) el.children = [];
        if (!el.childNodes) el.childNodes = el.children;
        if (typeof el.setAttribute !== 'function') el.setAttribute = function (k, v) { this[k] = v; };
        if (typeof el.getAttribute !== 'function') el.getAttribute = function (k) { return this[k] !== undefined ? String(this[k]) : null; };
        if (typeof el.removeAttribute !== 'function') el.removeAttribute = function (k) { delete this[k]; };
        if (typeof el.hasAttribute !== 'function') el.hasAttribute = function (k) { return this[k] !== undefined; };
        if (typeof el.addEventListener !== 'function') el.addEventListener = function () {};
        if (typeof el.removeEventListener !== 'function') el.removeEventListener = function () {};
        if (typeof el.querySelector !== 'function') el.querySelector = function () { return null; };
        if (typeof el.querySelectorAll !== 'function') el.querySelectorAll = function () { return []; };
        if (typeof el.getElementsByTagName !== 'function') el.getElementsByTagName = function () { return []; };
        if (typeof el.getElementsByClassName !== 'function') el.getElementsByClassName = function () { return []; };
        if (typeof el.appendChild !== 'function') el.appendChild = function (c) { if (c) { c.parentNode = this; this.children.push(c); } return c; };
        if (typeof el.append !== 'function') el.append = function () { for (var i = 0; i < arguments.length; i++) { var c = arguments[i]; if (c && typeof c === 'object') this.appendChild(c); } };
        if (typeof el.prepend !== 'function') el.prepend = function () { for (var i = 0; i < arguments.length; i++) { var c = arguments[i]; if (c && typeof c === 'object') this.appendChild(c); } };
        if (typeof el.removeChild !== 'function') el.removeChild = function (c) { var k = this.children.indexOf(c); if (k >= 0) this.children.splice(k, 1); return c; };
        if (typeof el.insertBefore !== 'function') el.insertBefore = function (c) { return this.appendChild(c); };
        if (typeof el.contains !== 'function') el.contains = function (c) { return c === this || this.children.indexOf(c) >= 0; };
        if (typeof el.remove !== 'function') el.remove = function () { if (this.parentNode && this.parentNode.removeChild) this.parentNode.removeChild(this); };
        if (typeof el.focus !== 'function') el.focus = function () {};
        if (typeof el.blur !== 'function') el.blur = function () {};
        if (typeof el.click !== 'function') el.click = function () {};
        return el;
    }
    var createdElems = [];
    var staticHtmlIds = null;
    var staticHtmlEls = Object.create(null);
    function ensureStaticHtmlIds() {
        if (staticHtmlIds !== null) return staticHtmlIds;
        staticHtmlIds = Object.create(null);
        try {
            var fsM = typeof G.require === 'function' ? G.require('fs') : null;
            if (fsM && typeof fsM.readFileSync === 'function') {
                var html = fsM.readFileSync('index.html', 'utf8');
                if (typeof html === 'string' && html.length) {
                    var re = /\bid\s*=\s*["']([^"']+)["']/gi, m;
                    while ((m = re.exec(html)) !== null) staticHtmlIds[m[1]] = true;
                }
            }
        } catch (e) {}
        return staticHtmlIds;
    }
    var origCreateElementForId = doc.createElement;
    if (typeof origCreateElementForId === 'function' && !origCreateElementForId.__hrpgIdTrack) {
        doc.createElement = function (tag) {
            var el = origCreateElementForId.apply(this, arguments);
            if (el && typeof el === 'object' && createdElems.length < 512) createdElems.push(el);
            return el;
        };
        doc.createElement.__hrpgIdTrack = true;
    }
    if (typeof doc.getElementById !== 'function') {
        doc.getElementById = function (id) {
            if (!id) return null;
            var key = String(id);
            for (var i = createdElems.length - 1; i >= 0; i--) {
                if (createdElems[i] && createdElems[i].id === key) return createdElems[i];
            }
            if (doc.body && doc.body.children) {
                for (var j = 0; j < doc.body.children.length; j++) {
                    if (doc.body.children[j] && doc.body.children[j].id === key) return doc.body.children[j];
                }
            }
            if (staticHtmlEls[key]) return staticHtmlEls[key];
            if (ensureStaticHtmlIds()[key]) {
                var el = doc.createElement('div');
                el.id = key;
                staticHtmlEls[key] = el;
                return el;
            }
            return null;
        };
    }
    if (typeof doc.querySelector !== 'function') {
        doc.querySelector = function (sel) {
            if (sel === 'body') return doc.body || null;
            if (sel === 'head') return doc.head || null;
            if (sel === 'html') return doc.documentElement || null;
            return null;
        };
    }
    if (typeof doc.querySelectorAll !== 'function') doc.querySelectorAll = function () { return []; };
    if (typeof doc.getElementsByClassName !== 'function') doc.getElementsByClassName = function () { return []; };
    if (typeof doc.getElementsByTagName !== 'function') {
        doc.getElementsByTagName = function (tag) {
            var t = String(tag || '').toLowerCase();
            if (t === 'body' && doc.body) return [doc.body];
            if (t === 'head' && doc.head) return [doc.head];
            if (t === 'html' && doc.documentElement) return [doc.documentElement];
            return [];
        };
    }
    if (doc.body) enrichEl(doc.body);
    if (!doc.head) doc.head = enrichEl({ tagName: 'HEAD' });
    if (!doc.documentElement) doc.documentElement = enrichEl({ tagName: 'HTML' });
    if (typeof doc.createElement === 'function' && !doc.__hrpgDomWrap) {
        doc.__hrpgDomWrap = true;
        var origCE = doc.createElement.bind(doc);
        doc.createElement = function (tag) {
            var el = origCE.apply(doc, arguments);
            return enrichEl(el);
        };
    }
})(typeof globalThis !== 'undefined' ? globalThis : this);

// ---- Minimal Intl + MutationObserver polyfills ---------------------------------------
// V8 on Vita is built without ICU, so globalThis.Intl is absent. PixiJS v7+ checks
// Intl?.Segmenter (compiled as `Intl == null ? void 0 : Intl.Segmenter`) at eval time
// and throws ReferenceError if Intl is missing; omitting Segmenter triggers Pixi's fast
// built-in [...str] fallback.
(function (G) {
    if (typeof G.Intl === 'undefined') {
        G.Intl = {
            NumberFormat: function (locale, opts) {
                this._opts = opts || {};
                this.format = function (n) { return String(Number(n)); };
                this.resolvedOptions = function () { return { locale: locale || 'en-US' }; };
            },
            DateTimeFormat: function (locale, opts) {
                this._opts = opts || {};
                this.format = function (d) { return new Date(d).toISOString(); };
                this.resolvedOptions = function () { return { locale: locale || 'en-US', timeZone: 'UTC' }; };
            },
            Collator: function (locale, opts) {
                this._opts = opts || {};
                this.compare = function (a, b) {
                    a = String(a); b = String(b);
                    return a < b ? -1 : (a > b ? 1 : 0);
                };
                this.resolvedOptions = function () { return { locale: locale || 'en-US' }; };
            },
            PluralRules: function (locale) {
                this.select = function (n) { return n === 1 ? 'one' : 'other'; };
                this.resolvedOptions = function () { return { locale: locale || 'en-US' }; };
            },
            ListFormat: function () {
                this.format = function (arr) { return Array.isArray(arr) ? arr.join(', ') : String(arr); };
            }
        };
    }
    if (typeof G.CanvasGradient === 'undefined') {
        G.CanvasGradient = function CanvasGradient() {};
    }
    if (typeof G.MutationObserver === 'undefined') {
        G.MutationObserver = function () {};
        G.MutationObserver.prototype.observe = function () {};
        G.MutationObserver.prototype.disconnect = function () {};
        G.MutationObserver.prototype.takeRecords = function () { return []; };
    }
    if (typeof G.FPSMeter === 'undefined') {
        G.FPSMeter = function () {
            this.isPaused = true;
            this.tick = function () {};
            this.tickStart = function () {};
            this.hide = function () {};
            this.show = function () {};
            this.pause = function () { this.isPaused = true; };
            this.resume = function () { this.isPaused = false; };
            this.destroy = function () {};
        };
    }
    function makeStorage() {
        var store = Object.create(null);
        return {
            get length() { return Object.keys(store).length; },
            key: function (i) { var ks = Object.keys(store); return (i >= 0 && i < ks.length) ? ks[i] : null; },
            getItem: function (k) { k = String(k); return Object.prototype.hasOwnProperty.call(store, k) ? store[k] : null; },
            setItem: function (k, v) { store[String(k)] = String(v); },
            removeItem: function (k) { delete store[String(k)]; },
            clear: function () { store = Object.create(null); }
        };
    }
    if (!Object.prototype.hasOwnProperty.call(G, 'localStorage') || !G.localStorage) {
        G.localStorage = makeStorage();
    }
    if (!Object.prototype.hasOwnProperty.call(G, 'sessionStorage') || !G.sessionStorage) {
        G.sessionStorage = makeStorage();
    }
})(typeof globalThis !== 'undefined' ? globalThis : this);
