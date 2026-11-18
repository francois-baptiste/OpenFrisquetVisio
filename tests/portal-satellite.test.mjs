import {readFileSync} from 'node:fs';
import {test} from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';

const flush = async () => { for (let n=0;n<10;n++) await Promise.resolve(); };
const html=readFileSync(new URL('../web/satellite.html',import.meta.url),'utf8');
const script=html.match(/<script>([\s\S]*?)<\/script>/)[1];

function node(tag) {
  const handlers=new Map(),classes=new Set(),attributes={};
  let value='';
  return {tag,children:[],handlers,attributes,textContent:'',disabled:false,
    get value(){return value;},set value(v){value=String(v);}, // comme un <input> réel
    get className(){return [...classes].join(' ');},set className(v){classes.clear();for(const c of String(v).split(/\s+/))if(c)classes.add(c);},
    classList:{toggle(c,on){on?classes.add(c):classes.delete(c);},contains:c=>classes.has(c)},
    append(...items){this.children.push(...items.map(i=>typeof i==='string'?{textContent:i,children:[]}:i));},
    setAttribute(k,v){attributes[k]=v;},remove(){this.removed=true;},
    addEventListener(type,fn){handlers.set(type,fn);},
    fire(type){return handlers.get(type)?.({preventDefault(){}});}};
}
function all(root,predicate,out=[]) { if(predicate(root))out.push(root); for(const c of root.children||[])all(c,predicate,out); return out; }
const text=root=>(root.textContent||'')+(root.children||[]).map(text).join('');

const zone=(over={})=>({id:1,enabled:true,source:'Satellite virtuel',editable:true,reason:'',associated:true,mode:'Confort',regime:'Confort',
  boost:false,autoAvailable:true,derogationAvailable:true,derogation:false,derogationEnd:null,setpoint:20,ambient:19.4,ambientAgeSec:30,
  comfort:20,reduced:17,frostProtection:8,boostOffset:2,lastSentSec:12,sendPending:false,...over});

function page(zones) {
  const elements={'#zones':node('div'),'#global':node('div'),'#clock':node('p'),'#reload':node('button')};
  const requests=[],intervals=[];
  let state={ok:true,clock:'18/11/2026 18:00',zones};
  const document={hidden:false,activeElement:null,querySelector:s=>elements[s],createElement:node};
  const context=vm.createContext({document,console,AbortController,JSON,Number,Map,Set,
    window:{addEventListener(){}},setTimeout:()=>0,clearTimeout(){},setInterval:(fn,ms)=>intervals.push({fn,ms}),
    fetch(url,options={}){requests.push({url,...options});
      const body=options.method==='POST'?JSON.parse(options.body):null;
      const reply=body&&body.comfort===99?{ok:false,err:'refus firmware'}:body?{ok:true,zone:{...zones[0],...body,mode:body.mode||zones[0].mode}}:state;
      return Promise.resolve({ok:reply.ok,json:()=>Promise.resolve(reply)});}});
  vm.runInContext(script,context);
  const panel=()=>elements['#zones'].children.filter(p=>!p.removed);
  const button=label=>all(elements['#zones'],n=>n.tag==='button'&&n.textContent===label)[0];
  const inputs=()=>all(elements['#zones'],n=>n.tag==='input');
  const forms=()=>all(elements['#zones'],n=>n.tag==='form');
  return {elements,requests,intervals,panel,button,inputs,forms,setState(s){state=s;}};
}

test('renders live state per enabled zone and polls every 5 s',async()=>{
  const p=page([zone({mode:'Dérogation Confort',derogation:true,derogationEnd:'18/11/2026 22:00'}),zone({id:2,enabled:false})]);await flush();
  assert.equal(p.panel().length,1);
  const content=text(p.panel()[0]);
  for(const expected of ['Zone 1','Consigne active','20,0 °C','Dérogation Confort','En cours','jusqu’au 18/11/2026 22:00','19,4 °C','il y a 30 s'])
    assert.ok(content.includes(expected),expected);
  assert.ok(p.button('Dérogation Confort').classList.contains('selected'));
  assert.equal(p.inputs().find(i=>i.id==='z1comfort').value,'20');
  assert.equal(p.intervals[0].ms,5000);
  assert.match(text(p.elements['#clock']),/Heure chaudière/);
});

test('read-only zones and unavailable modes are disabled',async()=>{
  const p=page([zone({editable:false,source:'Satellite physique',reason:'Zone pilotée par un satellite physique : lecture seule.',autoAvailable:false,derogationAvailable:false})]);await flush();
  const fieldset=all(p.elements['#zones'],n=>n.tag==='fieldset')[0];
  assert.equal(fieldset.disabled,true);
  assert.equal(p.button('Auto').disabled,true);assert.equal(p.button('Dérogation Réduit').disabled,true);
  assert.equal(p.button('Confort').disabled,false);
  assert.ok(text(p.panel()[0]).includes('lecture seule'));
});

test('mode buttons and forms post JSON, with client-side ordering check',async()=>{
  const p=page([zone()]);await flush();
  p.button('Boost').fire('click');await flush();
  assert.deepEqual(JSON.parse(p.requests.at(-1).body),{zone:1,mode:'Boost'});
  assert.equal(p.requests.at(-1).headers['Content-Type'],'application/json');
  const [temps,ambient]=p.forms();
  const field=id=>p.inputs().find(i=>i.id==='z1'+id);
  field('reduced').value='21';field('reduced').fire('input');
  const before=p.requests.length;temps.fire('submit');await flush();
  assert.equal(p.requests.length,before,'ordering error must not reach the firmware');
  assert.ok(text(p.panel()[0]).includes('Hors Gel ≤ Réduit ≤ Confort'));
  field('reduced').value='17,5';temps.fire('submit');await flush();
  assert.deepEqual(JSON.parse(p.requests.at(-1).body),{zone:1,comfort:20,reduced:17.5,frostProtection:8,boostOffset:2});
  field('ambient').value='19,8';ambient.fire('submit');await flush();
  assert.deepEqual(JSON.parse(p.requests.at(-1).body),{zone:1,ambient:19.8});
  field('comfort').value='99';field('comfort').fire('input');temps.fire('submit');await flush();
  assert.ok(text(p.panel()[0]).includes('refus firmware'));
});

test('polling keeps values the user is editing',async()=>{
  const p=page([zone()]);await flush();
  const comfort=p.inputs().find(i=>i.id==='z1comfort');
  comfort.value='21';comfort.fire('input');
  p.setState({ok:true,clock:null,zones:[zone({comfort:22,reduced:16})]});
  p.intervals[0].fn();await flush();
  assert.equal(comfort.value,'21');
  assert.equal(p.inputs().find(i=>i.id==='z1reduced').value,'16');
  assert.match(text(p.elements['#clock']),/inconnue/);
});
