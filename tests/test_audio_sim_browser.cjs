const {test} = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const root = path.resolve(__dirname, '..');
const html = fs.readFileSync(path.join(root, 'DOC/setting_editor.html'), 'utf8');
const scripts = [...html.matchAll(/<script[^>]*>([\s\S]*?)<\/script>/g)].map(match => match[1]);
const defaultConfig = JSON.parse(fs.readFileSync(path.join(root, 'DOC/default_setting.json'), 'utf8'));
const context = vm.createContext({TextEncoder, TextDecoder, performance, structuredClone, setTimeout, clearTimeout, setInterval, clearInterval});
vm.runInContext(scripts[0] + '\nglobalThis.Client = AudioSimClient; globalThis.Transport = WebSerialAudioSimTransport;', context);
const Client = context.Client;
const snapshot = () => ({parameters:structuredClone(defaultConfig.vario_parameter_sets[0].parameters), climb_rate_mps:1,volume:1,sink_enabled:true,stationary:false});

test('disconnect deasserts DTR first and releases the writer even if stream close fails', async () => {
  const transport = new context.Transport(); const operations=[];
  transport.port={setSignals:async () => operations.push('DTR'),close:async () => operations.push('port')};
  transport.writer={close:async () => { operations.push('writer'); throw new Error('unplugged'); },releaseLock:() => operations.push('unlock')};
  await transport.close();
  assert.deepEqual(operations,['DTR','writer','unlock','port']);
  assert.equal(transport.writer,null);
});

class FakeTransport {
  constructor() { this.writes = []; this.auto = true; this.session = 0; this.state = 'IDLE'; }
  async open() {}
  async close() { this.closed = true; }
  async write(line) { this.writes.push(line); if (this.auto) this.reply(line); }
  reply(line = this.writes.at(-1), extra = '') {
    const [prefix,id,command] = line.trim().split(' ');
    assert.equal(prefix, 'AUDIO_SIM');
    if (command === 'START') { this.session++; this.state = 'PLAYING'; }
    if (command === 'CONFIG') this.state = 'PLAYING';
    if (command === 'PAUSE') this.state = 'PAUSED';
    if (command === 'STOP') this.state = 'IDLE';
    this.onLine(`AUDIO_SIM ${id} OK version=1 state=${this.state} session=${this.session} reason=NONE mode=1 frequency_hz=700 sounding=1 average_mps=1.000 revision=2 applied_revision=2 ${extra}`);
  }
}
async function fixture() {
  const transport = new FakeTransport(); let now = 0;
  const client = new Client(transport, () => {}, {now:() => now,autoPump:false});
  await client.connect(); client.setSnapshot(snapshot()); await client.start();
  return {client,transport,advance:amount => now += amount};
}

test('sends all 23 selected parameters atomically and keeps runtime choices out of settings', async () => {
  const {client,transport} = await fixture();
  const line = transport.writes[1];
  assert.match(line, / START /);
  assert.equal(Object.keys(snapshot().parameters).length,23);
  for (const key of Object.keys(snapshot().parameters)) assert.ok(line.includes(` ${key}=`));
  assert.ok(Buffer.byteLength(line.trim()) < 2048);
  assert.doesNotMatch(line, /PARAM|DEBUG|sea_level_pressure_pa/);
  await client.stop(); assert.equal(client.session,0); assert.equal(client.stopping,null);
  await client.start(); assert.equal(client.running,true); await client.disconnect();
});
test('debounces configuration and coalesces input at 10 Hz while only one request is pending', async () => {
  const {client,transport,advance} = await fixture();
  let value = snapshot(); value.parameters.lift_freq_base_hz += 20;
  client.setSnapshot(value); advance(199); await client.pump();
  assert.doesNotMatch(transport.writes.at(-1), / CONFIG /);
  advance(1); await client.pump(); assert.match(transport.writes.at(-1), / CONFIG /);
  transport.auto = false; advance(100);
  value.climb_rate_mps = 2; client.setSnapshot(value);
  const first = client.pump(); assert.match(transport.writes.at(-1), / PING /);
  value.climb_rate_mps = 4; client.setSnapshot(value);
  const count = transport.writes.length; await client.pump(); assert.equal(transport.writes.length,count);
  transport.reply(); await first;
  transport.auto = true; await client.pump(); assert.match(transport.writes.at(-1), /INPUT .*climb_rate_mps=4/);
  advance(99); value.climb_rate_mps = 5; client.setSnapshot(value); await client.pump();
  assert.equal(transport.writes.length,count+1);
  advance(1); await client.pump(); assert.match(transport.writes.at(-1), /climb_rate_mps=5/);
  await client.disconnect();
});
test('invalid selected input pauses silently, repairs resume via complete CONFIG, stop does not restart', async () => {
  const {client,transport,advance} = await fixture();
  client.setSnapshot(null); await client.pump(); assert.match(transport.writes.at(-1), / PAUSE /);
  assert.equal(client.running,true); assert.equal(client.paused,true);
  advance(250); await client.pump(); assert.match(transport.writes.at(-1), / PING /);
  client.setSnapshot(snapshot()); advance(200); await client.pump(); assert.match(transport.writes.at(-1), / CONFIG /);
  await client.stop(); const count = transport.writes.length;
  client.setSnapshot(snapshot()); advance(1000); await client.pump(); assert.equal(transport.writes.length,count);
  await client.disconnect();
});
test('stop waits for pending START and then cancels the acknowledged session', async () => {
  const transport = new FakeTransport();
  const client = new Client(transport,()=>{},{autoPump:false});
  await client.connect(); client.setSnapshot(snapshot()); transport.auto=false;
  const starting=client.start(); const stopping=client.stop();
  transport.auto=true; transport.reply(); await starting; await stopping;
  assert.match(transport.writes.at(-1), / STOP session=1/);
  assert.equal(client.running,false); assert.equal(client.session,0); await client.disconnect();
});
test('ignores mixed monitor/log and late responses, detects external session end', async () => {
  const {client,transport,advance} = await fixture();
  transport.auto=false; advance(250); const ping=client.pump();
  transport.onLine('VARIO climb_rate_mps=2'); transport.onLine('AUDIO_SIM 999 OK state=PLAYING');
  assert.ok(client.pending);
  const id=transport.writes.at(-1).split(' ')[1];
  transport.onLine(`AUDIO_SIM ${id} ERR error=SESSION state=IDLE session=0 reason=SWITCH`); await ping;
  assert.equal(client.running,false); assert.equal(client.session,0); assert.equal(client.connected,true);
  await client.disconnect();
});
test('switching identically configured profiles still applies a complete new configuration', async () => {
  const {client,transport,advance}=await fixture();
  const value=snapshot(); value.profileNumber=2; client.setSnapshot(value);
  advance(200); await client.pump(); assert.match(transport.writes.at(-1), / CONFIG /);
  assert.doesNotMatch(transport.writes.at(-1), /profileNumber/);
  await client.disconnect();
});
test('unsupported firmware and 1-second timeout close transport with no automatic restart', async () => {
  const old = new FakeTransport(); old.write=async () => old.onLine('ERR UNKNOWN_COMMAND');
  const incompatible = new Client(old,()=>{},{autoPump:false});
  await assert.rejects(incompatible.connect(), /対応していません/); assert.equal(old.closed,true);
  const {client,transport,advance} = await fixture();
  transport.auto=false; advance(250); await client.pump();
  assert.equal(client.running,false); assert.equal(client.connected,false); assert.equal(transport.closed,true);
  const count=transport.writes.length; transport.reply(); advance(2000); await client.pump(); assert.equal(transport.writes.length,count);
});

class Element {
  constructor() { this.children=[]; this.listeners={}; this.dataset={}; this.value=''; this.checked=false; this.classList={add(){},remove(){}}; }
  append(...children) { this.children.push(...children); }
  replaceChildren(...children) { this.children=children; }
  setAttribute(key,value) { this[key]=value; }
  addEventListener(event,listener) { this.listeners[event]=listener; }
  showModal() { this.open=true; }
  close() { this.open=false; }
}
test('editor integration preserves JSON and dirty state, ignores errors outside selected profile', () => {
  const nodes=new Map();
  const get=id => { if (!nodes.has(id)) nodes.set(id,new Element()); return nodes.get(id); };
  get('simRate').value='0'; get('simVolume').value='1'; get('simSink').checked=true;
  const document={getElementById:get,createElement:()=>new Element(),addEventListener(){}};
  const window={isSecureContext:true,addEventListener(){},showOpenFilePicker(){},showSaveFilePicker(){}};
  const ctx=vm.createContext({document,window,navigator:{serial:{}},TextEncoder,TextDecoder,performance,structuredClone,setTimeout,clearTimeout,setInterval,clearInterval,confirm:()=>true});
  for (const script of scripts) vm.runInContext(script,ctx);
  const editor=window.settingEditorTest;
  editor.loadDocument(JSON.stringify(defaultConfig));
  const before=editor.canonicalText(); assert.equal(editor.state().dirty,false);
  get('simVolume').value='3'; get('simVolume').listeners.change();
  assert.equal(editor.canonicalText(),before); assert.equal(editor.state().dirty,false);
  assert.equal(editor.simulationSnapshot().volume,3);
  editor.setValue('shared',null,'sea_level_pressure_pa',0);
  assert.ok(editor.simulationSnapshot());
  editor.setValue('profile',2,'lift_freq_base_hz',0);
  assert.ok(editor.simulationSnapshot());
  editor.setValue('profile',1,'lift_freq_base_hz',0);
  assert.equal(editor.simulationSnapshot(),null);
  editor.setValue('profile',1,'lift_freq_base_hz',defaultConfig.vario_parameter_sets[0].parameters.lift_freq_base_hz);
  get('simRate').value=''; get('simRate').listeners.input(); assert.equal(editor.simulationSnapshot(),null);
});
