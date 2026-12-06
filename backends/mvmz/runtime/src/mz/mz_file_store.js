// Persistent string storage for MZ's compressed saves and configuration.
// Each replacement commits a fresh generation before retiring older records.
(function() {
    "use strict";
    const fs = require("fs");
    function segment(value, limit) {
        const encoded = encodeURIComponent(String(value)).replace(/[.!'()*]/g,
            c => "%" + c.charCodeAt(0).toString(16).toUpperCase());
        if (!encoded || encoded.length > limit) throw new Error("Save key is too long");
        return encoded;
    }
    function create(config) {
        const dir = "save/.mz-store/" + segment(config.name || "localforage", 80) +
            "/" + segment(config.storeName || "keyvaluepairs", 80);
        fs.mkdirSync(dir, {recursive: true});
        function scan() {
            const records = new Map();
            for (const file of fs.readdirSync(dir)) {
                const match = /^(.*)\.([1-9][0-9]*)\.json$/.exec(file);
                if (!match) continue;
                const generation = Number(match[2]);
                if (!Number.isSafeInteger(generation)) throw new Error("Invalid save generation");
                const key = decodeURIComponent(match[1]);
                const old = records.get(key);
                if (!old || old.generation < generation)
                    records.set(key, {file, generation});
            }
            for (const [key, record] of records) {
                const data = JSON.parse(fs.readFileSync(dir + "/" + record.file, "utf8"));
                if (data.version !== 1 || data.key !== key ||
                    data.generation !== record.generation ||
                    (data.value !== null && typeof data.value !== "string"))
                    throw new Error("Invalid save record");
                record.value = data.value;
            }
            return records;
        }
        let knownKeys = null;
        function findLatestFile(encoded) {
            const prefix = encoded + ".";
            let bestFile = null, bestGen = 0;
            for (const file of fs.readdirSync(dir)) {
                if (!file.startsWith(prefix) || !file.endsWith(".json")) continue;
                const genStr = file.slice(prefix.length, -5);
                if (!/^[1-9][0-9]*$/.test(genStr)) continue;
                const gen = Number(genStr);
                if (Number.isSafeInteger(gen) && gen > bestGen) {
                    bestGen = gen;
                    bestFile = file;
                }
            }
            return bestFile ? {file: bestFile, generation: bestGen} : null;
        }
        function readLatest(key) {
            key = String(key);
            const encoded = segment(key, 180);
            const best = findLatestFile(encoded);
            if (!best) return null;
            const data = JSON.parse(fs.readFileSync(dir + "/" + best.file, "utf8"));
            if (data.version !== 1 || data.key !== key ||
                data.generation !== best.generation ||
                (data.value !== null && typeof data.value !== "string"))
                throw new Error("Invalid save record");
            return {file: best.file, generation: best.generation, value: data.value};
        }
        function commit(key, value) {
            key = String(key);
            const encoded = segment(key, 180);
            const previous = findLatestFile(encoded);
            let generation = previous ? previous.generation + 1 : 1;
            // Interrupted writes may leave staging files. Never overwrite one.
            let target = dir + "/" + encoded + "." + generation + ".json";
            while (fs.existsSync(target) || fs.existsSync(target + ".tmp")) {
                generation++;
                target = dir + "/" + encoded + "." + generation + ".json";
            }
            if (!Number.isSafeInteger(generation)) throw new Error("Save generation exhausted");
            const text = JSON.stringify({version: 1, key, generation, value});
            const temp = target + ".tmp";
            try {
                fs.writeFileSync(temp, text, "utf8");
                if (fs.readFileSync(temp, "utf8") !== text) throw new Error("Incomplete save write");
                const rename = fs.__renameFreshSync || fs.renameSync;
                rename.call(fs, temp, target);
            } catch (e) {
                try { fs.unlinkSync(temp); } catch (_) {}
                throw e;
            }
            if (knownKeys) {
                if (value !== null) knownKeys.add(key);
                else knownKeys.delete(key);
            }
            // A cleanup error must not turn a committed save into a failure.
            // Retain the preceding generation for interrupted-write evidence.
            let files;
            try { files = fs.readdirSync(dir); } catch (_) { return value; }
            for (const file of files) {
                const match = /^(.*)\.([1-9][0-9]*)\.json$/.exec(file);
                if (match && match[1] === encoded && Number(match[2]) < generation &&
                    (!previous || file !== previous.file)) {
                    try { fs.unlinkSync(dir + "/" + file); } catch (_) {}
                }
            }
            return value;
        }
        const keysSync = () => {
            if (!knownKeys) {
                knownKeys = new Set();
                for (const [k, rec] of scan()) {
                    if (rec.value !== null) knownKeys.add(k);
                }
            }
            return Array.from(knownKeys).sort();
        };
        function asyncCall(fn, cb) {
            const promise = Promise.resolve().then(fn);
            if (typeof cb === "function") promise.then(v => cb(null, v), e => cb(e));
            return promise;
        }
        return {
            keysSync,
            getItem(k, cb) { return asyncCall(() => {
                const r = readLatest(k); return r ? r.value : null;
            }, cb); },
            setItem(k, v, cb) { return asyncCall(() => {
                if (typeof v !== "string") throw new TypeError("MZ saves must be strings");
                return commit(k, v);
            }, cb); },
            removeItem(k, cb) { return asyncCall(() => { commit(k, null); }, cb); },
            clear(cb) { return asyncCall(() => { keysSync().forEach(k => commit(k, null)); }, cb); },
            keys(cb) { return asyncCall(keysSync, cb); },
            length(cb) { return asyncCall(() => keysSync().length, cb); },
            key(n, cb) { return asyncCall(() => keysSync()[n] || null, cb); },
            iterate(it, cb) { return asyncCall(() => {
                let index = 1;
                for (const key of keysSync()) {
                    const value = scan().get(key).value;
                    const result = it(value, key, index++);
                    if (result !== undefined) return result;
                }
            }, cb); },
            dropInstance(options, cb) {
                if (typeof options === "function") { cb = options; options = null; }
                if (options &&
                    ((options.name != null && String(options.name) !== String(config.name || "localforage")) ||
                     (options.storeName != null && String(options.storeName) !== String(config.storeName || "keyvaluepairs")))) {
                    return asyncCall(() => {
                        throw new Error("Dropping another MZ store is unsupported");
                    }, cb);
                }
                return this.clear(cb);
            }
        };
    }
    const methods = ["getItem", "setItem", "removeItem", "clear", "keys",
        "length", "key", "iterate", "dropInstance"];
    const driver = {_driver: "vitaMzFiles", _support: true,
        _initStorage() { this._vitaFiles = create(this._config); return Promise.resolve(); }};
    methods.forEach(name => driver[name] = function() {
        if (!this._vitaFiles) this._vitaFiles = create(this._config);
        return this._vitaFiles[name].apply(this._vitaFiles, arguments);
    });
    window.__vitaMzFileStore = {create, driver};
})();
