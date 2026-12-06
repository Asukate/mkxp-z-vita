const assert=require('node:assert/strict'),fs=require('node:fs'),vm=require('node:vm');
let brightness=255, calls=[];
function CanvasRenderer(){}
function Spriteset_Base() {this.visible=true;this.renderable=true;this.worldAlpha=1;}
Spriteset_Base.prototype.renderCanvas=function(){calls.push('children');};
const ctx={save(){calls.push('save');},restore(){calls.push('restore');},
 setTransform(...v){assert.deepEqual(v,[1,0,0,1,0,0]);},
 fillRect(...v){calls.push({alpha:this.globalAlpha,style:this.fillStyle,box:v,blend:this.globalCompositeOperation});}};
const renderer=Object.assign(new CanvasRenderer(),{context:ctx,view:{width:816,height:624}});
vm.runInNewContext(fs.readFileSync(__dirname+'/../../src/mz/mz_canvas_screen.js','utf8'),
 {Spriteset_Base,PIXI:{CanvasRenderer},$gameScreen:{brightness:()=>brightness}});
const sprites=new Spriteset_Base();
sprites.renderCanvas(renderer);assert.deepEqual(calls,['children']);
brightness=0;calls=[];sprites.renderCanvas(renderer);
assert.deepEqual(calls,['children','save',{alpha:1,style:'#000000',box:[0,0,816,624],blend:'source-over'},'restore']);
brightness=127.5;calls=[];sprites.renderCanvas(renderer);assert.equal(calls[2].alpha,0.5);
sprites.visible=false;calls=[];sprites.renderCanvas(renderer);assert.deepEqual(calls,['children']);
sprites.visible=true;calls=[];sprites.renderCanvas({});assert.deepEqual(calls,['children']);
brightness=0;ctx.fillRect=()=>{throw new Error('draw failure');};calls=[];
assert.throws(()=>sprites.renderCanvas(renderer),/draw failure/);assert.equal(calls.at(-1),'restore');
console.log('MZ Canvas brightness/ordering/renderer/state restoration PASS');
