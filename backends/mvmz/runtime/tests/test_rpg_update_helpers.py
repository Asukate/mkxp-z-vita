#!/usr/bin/env python3
"""Compare shared tile ordering with an installed MV or MZ engine.

Example: python3 tests/test_rpg_update_helpers.py --engine-js /path/to/game/js
Use --runner /path/to/qjs-eval to validate with the runtime's QuickJS version.
No game scripts are copied into the repository.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

METHODS = {"Tilemap": ["_sortChildren", "_compareChildOrder"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine-js", type=Path, required=True)
    parser.add_argument("--runner", default="node")
    args = parser.parse_args()
    stem = "rmmz" if (args.engine_js / "rmmz_objects.js").is_file() else "rpg"
    core = (args.engine_js / (stem + "_core.js")).read_text()
    parts = [SETUP]
    for cls, methods in METHODS.items():
        for method in methods:
            source = core
            pattern = re.escape(cls + ".prototype." + method) + r" = function\([^\n]*\) \{[\s\S]*?\n\};"
            matches = re.findall(pattern, source)
            if len(matches) != 1:
                raise RuntimeError("Expected one engine definition: " + cls + "." + method)
            parts.append(matches[0])
    parts += [BEFORE, (Path(__file__).parents[1] / "src/rpg_update_helpers.js").read_text(), TESTS]
    with tempfile.TemporaryDirectory(prefix="rpg-update-test-") as temporary:
        script = Path(temporary) / "test.js"
        script.write_text("\n".join(parts))
        subprocess.run([args.runner, str(script)], check=True)

SETUP = r"""
if (typeof print === 'undefined') globalThis.print = console.log;
function Tilemap() {}
"""

BEFORE = r"""
const stockSort=Tilemap.prototype._sortChildren;
let sortCalls=0;
Tilemap.prototype._sortChildren=function(){sortCalls++;return stockSort.apply(this,arguments);};
function assert(x,msg){if(!x)throw Error(msg);}
function same(a,b,msg){assert(JSON.stringify(a)===JSON.stringify(b),msg+': '+JSON.stringify([a,b]));}
"""

TESTS = r"""
let checks=0;
const ordered=new Tilemap();ordered.children=[{z:0,y:0},{z:3,y:2,spriteId:1},{z:3,y:2,spriteId:2},{z:4,y:0}];
ordered._sortChildren();assert(sortCalls===0,'already ordered path');checks++;
ordered.children.reverse();ordered._sortChildren();assert(sortCalls===1,'out of order fallback');checks++;
  // Canvas layers may omit spriteId. Uniform missing-ID depth groups compare
  // as equal in the stock comparator and retain their insertion order.
  const layers=new Tilemap();layers.children=[{z:0,y:0,order:0},{z:0,y:0,order:1},{z:3,y:4,spriteId:2,order:2}];
  const beforeLayers=sortCalls;layers._sortChildren();assert(sortCalls===beforeLayers,'ordered missing-ID layers');same(layers.children.map(x=>x.order),[0,1,2],'layer stability');checks++;
  const mixed=new Tilemap();mixed.children=[{z:0,y:0,spriteId:2,order:0},{z:0,y:0,order:1},{z:0,y:0,spriteId:1,order:2}];
  const expected=mixed.children.slice();stockSort.call({children:expected,_compareChildOrder:Tilemap.prototype._compareChildOrder});
  const beforeMixed=sortCalls;mixed._sortChildren();assert(sortCalls===beforeMixed+1,'mixed missing-ID fallback');same(mixed.children.map(x=>x.order),expected.map(x=>x.order),'mixed comparator semantics');checks++;
  const missing={};const ids=[missing,undefined,null,NaN,0,1,Infinity,-Infinity,'2'];
  for(const i of ids)for(const j of ids)for(const k of ids){
   const children=[i,j,k].map((id,order)=>{const child={z:1,y:2,order:order};if(id!==missing)child.spriteId=id;return child;});
   const a=new Tilemap(),b=new Tilemap();a.children=children.slice();b.children=children.slice();stockSort.call(a);b._sortChildren();same(a.children.map(x=>x.order),b.children.map(x=>x.order),'missing-ID group combinations');checks++;
  }
  const accessor=new Tilemap();accessor.children=[{z:0,y:0},{z:0,y:0}];let reads=0;
  Object.defineProperty(accessor.children[0],'spriteId',{get:function(){reads++;return undefined;}});
  const beforeAccessor=sortCalls;accessor._sortChildren();assert(sortCalls===beforeAccessor+1 && reads>1,'ID accessor keeps stock sort');checks++;
let seed=123456;
function rnd(n){seed=(Math.imul(seed,1664525)+1013904223)|0;return (seed>>>0)%n;}
const bad=[undefined,null,NaN,'2',-Infinity,Infinity];
for(let pass=0;pass<800;pass++){
 const children=Array.from({length:rnd(160)},(_,i)=>({z:rnd(5),y:rnd(12),spriteId:rnd(8),order:i}));
 if(pass%3===0 && children.length) {const c=children[rnd(children.length)];c[['z','y','spriteId'][rnd(3)]]=bad[rnd(bad.length)];}
 const a=new Tilemap(),b=new Tilemap();a.children=children.slice();b.children=children.slice();stockSort.call(a);b._sortChildren();same(a.children.map(x=>x.order),b.children.map(x=>x.order),'sort pass '+pass);
 // Second pass exercises the already sorted path, including equal-key stability.
 stockSort.call(a);b._sortChildren();same(a.children.map(x=>x.order),b.children.map(x=>x.order),'sorted pass '+pass);checks+=2;
}
// In-place y/z/id edits, insertion, removal and external reordering.
const a=new Tilemap(),b=new Tilemap();a.children=[];b.children=[];
for(let i=0;i<200;i++){
 const c={z:rnd(5),y:rnd(9),spriteId:i};a.children.push(c);b.children.push(c);
 if(i%3===0 && a.children.length){const c=a.children[rnd(a.children.length)];c.y=rnd(8);c.z=rnd(5);c.spriteId=rnd(50);}
 if(i%7===0){a.children.reverse();b.children.reverse();}
 if(i%13===0){a.children.shift();b.children.shift();}
 stockSort.call(a);b._sortChildren();assert(a.children.every((x,i)=>x===b.children[i]),'mutated sorting');checks++;
}
const custom=new Tilemap();let compares=0;custom.children=[{z:0,y:0,spriteId:0},{z:1,y:0,spriteId:1}];custom._compareChildOrder=function(a,b){compares++;return b.z-a.z;};custom._sortChildren();assert(compares>0 && custom.children[0].z===1,'custom comparator');checks++;
let sorted=0;const alternate=new Tilemap();alternate.children=[];alternate.children.sort=function(){sorted++;};alternate._sortChildren();assert(sorted===1,'custom array sort');checks++;
print(JSON.stringify({status:'pass',checks:checks}));
"""

if __name__ == "__main__":
    main()
