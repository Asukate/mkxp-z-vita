// Exercise the runtime compiler without loading game assets or a graphics backend.
// Run with node tests/test_branch_targets.js from backends/mvmz/runtime.
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert').strict;
const source = fs.readFileSync(path.resolve(__dirname, '../src/mv_logic_fast.js'), 'utf8');
const start = source.indexOf('    var OP_NOP = ');
const end = source.indexOf('    function progFor(list)', start);
assert(start >= 0 && end > start);

function check(native) {
    const env = {
        window: native ? {__hrpgStepProg() {}} : {},
        GI: {}, sync: null, if111: true, else411: true
    };
    vm.runInNewContext(source.slice(start, end), env);
    function verify(commands) {
        const list = commands.map(([code, indent]) => ({code, indent, parameters: [0, 17, 1]}));
        const program = env.compile(list);
        if (list.length >= 768) {
            assert(program.ops.every(op => op === env.OP_DEFER));
            // Simulate reaching a later block first after a native branch.
            env.packBlock(program, list.length - 1);
            assert.equal(program.ops[0], env.OP_DEFER);
            for (let i = list.length - 1; i >= 0; i--) {
                if (program.ops[i] === env.OP_DEFER) env.packBlock(program, i);
            }
            assert(!program.ops.includes(env.OP_DEFER));
        }
        for (let i = 0; i < list.length; i++) {
            const c = list[i];
            if (c.code !== 111 && c.code !== 411) {
                assert.equal(program.skip[i], -1);
                continue;
            }
            // MV skipBranch scans forward while the following command is deeper.
            let j = i;
            while (j + 1 < list.length && list[j + 1].indent > c.indent) j++;
            if (j + 1 === list.length) {
                assert.equal(program.ops[i], env.OP_CALL);
                assert.equal(program.skip[i], -1);
                if (native) assert.deepEqual(Array.from(program.argI32.slice(i * 6 + 1, i * 6 + 6)), [0,0,0,0,0]);
            } else {
                assert.equal(program.ops[i], c.code === 111 ? env.OP_IF : env.OP_ELSE);
                assert.equal(program.skip[i], j);
            }
        }
    }

    verify([]);
    verify([[111,0],[411,0],[412,0],[0,0]]);
    verify([[111,0],[111,1],[0,2],[411,1],[0,2],[412,1],[0,0]]);
    verify([[111,0],[411,1],[111,3],[0,2]]);
    verify(Array.from({length:512}, (_,i) => [111,i]).concat([[0,0]]));
    verify(Array.from({length:1024}, (_,i) => [111,i]).concat([[0,0]]));
    verify(Array.from({length:769}, (_,i) => [111,i]));
    verify(Array.from({length:768}, (_,i) => [i % 11 ? 411 : 111,i % 9]));
    let seed = 1729;
    function random() {
        seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
        return seed;
    }
    for (let k = 0; k < 512; k++) {
        verify(Array.from({length:random() % 96}, () => [[111,411,412,0][random() >>> 30],random() % 17]));
    }
}
check(false);
check(true);
console.log('MV branch targets match forward scans with and without native arguments.');
