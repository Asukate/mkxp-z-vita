const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const assert = require("node:assert/strict");
const output = path.resolve(process.argv[2]);
fs.mkdirSync(output, {recursive: true});
process.chdir(output);
const source = fs.readFileSync(path.join(__dirname, "../../src/mz/mz_file_store.js"), "utf8");
let fail = "";
let committed = false;
const testFs = {...fs,
    writeFileSync(file, text) {
        if (fail === "write") { fs.writeFileSync(file, text.slice(0, 10)); throw Error("disk full"); }
        fs.writeFileSync(file, text);
    },
    renameSync(src, dst) {
        if (fail === "rename") throw Error("rename failed");
        fs.renameSync(src, dst);
        committed = true;
    },
    readdirSync(dir) {
        if (fail === "cleanup" && committed) {
            fail = "";
            throw Error("cleanup directory read failed");
        }
        return fs.readdirSync(dir);
    }};
function context() {
    const ctx = vm.createContext({console, require: () => testFs, setTimeout, clearTimeout});
    ctx.window = ctx;
    vm.runInContext(source, ctx);
    return ctx;
}
async function main() {
    const config = {name: "test", storeName: "saves"};
    const make = () => context().__vitaMzFileStore.create(config);
    let store = make();
    await store.setItem("slot/../日本", "long ".repeat(1000));
    await store.setItem("slot/../日本", "short");
    store = make(); // new runtime, no in-memory state
    assert.equal(await store.getItem("slot/../日本"), "short");
    for (const error of ["write", "rename"]) {
        fail = error;
        await assert.rejects(store.setItem("slot/../日本", "replacement"));
        fail = "";
        assert.equal(await make().getItem("slot/../日本"), "short");
    }
    committed = false;
    fail = "cleanup";
    assert.equal(await store.setItem("cleanup", "committed"), "committed");
    assert.equal(await make().getItem("cleanup"), "committed");
    await store.removeItem("cleanup");
    let callbackValue;
    await store.getItem("slot/../日本", (e, v) => { assert.equal(e, null); callbackValue = v; });
    await Promise.resolve();
    assert.equal(callbackValue, "short");
    await assert.rejects(store.setItem("binary", new Uint8Array(3)));
    await store.removeItem("slot/../日本");
    assert.equal(await make().getItem("slot/../日本"), null);
    assert.equal((await make().keys()).length, 0);
    const other = context().__vitaMzFileStore.create({name: "another", storeName: "saves"});
    await other.setItem("slot", "isolated");
    assert.equal(await make().getItem("slot"), null);
    await store.setItem("a", "one");
    await store.setItem("b", "two");
    await assert.rejects(store.dropInstance({name: "another", storeName: "saves"}));
    assert.equal(await store.getItem("a"), "one");
    assert.equal(await other.getItem("slot"), "isolated");
    let visits = 0;
    assert.equal(await store.iterate((v, k, i) => { visits++; assert.equal(i, visits); return i === 2 ? k : undefined; }), "b");
    await store.clear();
    assert.equal((await make().keys()).length, 0);
    assert.equal(await other.getItem("slot"), "isolated");
    if (process.argv[3]) {
        const game = path.resolve(process.argv[3]);
        function engine() {
            const ctx = context();
            vm.runInContext(fs.readFileSync(path.join(game, "js/libs/localforage.min.js"), "utf8"), ctx);
            vm.runInContext(fs.readFileSync(path.join(game, "js/libs/pako.min.js"), "utf8"), ctx);
            const core = fs.readFileSync(path.join(game, "js/rmmz_core.js"), "utf8");
            const start = core.indexOf("function JsonEx()");
            assert(start >= 0);
            vm.runInContext(core.slice(start), ctx);
            const managers = fs.readFileSync(path.join(game, "js/rmmz_managers.js"), "utf8");
            const begin = managers.indexOf("function StorageManager()");
            const end = managers.indexOf("function FontManager()", begin);
            ctx.Utils = {isNwjs: () => false};
            ctx.$dataSystem = {advanced: {gameId: 12345}};
            vm.runInContext(managers.slice(begin, end), ctx);
            return ctx;
        }
        async function ready(ctx) {
            await Promise.resolve(ctx.localforage._driverSet).catch(() => {});
            await ctx.localforage.defineDriver(ctx.__vitaMzFileStore.driver);
            await ctx.localforage.setDriver("vitaMzFiles");
            await ctx.localforage.ready();
        }
        let ctx = engine(); await ready(ctx);
        const object = {name: "Sam", map: 3, text: "日本語", values: [0, 1, null, "é"]};
        await ctx.StorageManager.saveObject("file1", object);
        ctx = engine(); await ready(ctx);
        assert.equal(JSON.stringify(await ctx.StorageManager.loadObject("file1")), JSON.stringify(object));
        await ctx.StorageManager.updateForageKeys();
        assert.equal(ctx.StorageManager.forageExists("file1"), true);
        await ctx.StorageManager.removeForage("file1");
        ctx = engine(); await ready(ctx);
        assert.equal(await ctx.StorageManager.loadObject("file1"), null);
        console.log("imported MZ compression/localforage/restart PASS");
    }
    console.log("MZ file journal/restart/write failure/isolation PASS");
}
main().catch(e => { console.error(e); process.exitCode = 1; });
