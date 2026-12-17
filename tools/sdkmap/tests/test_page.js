// tools/sdkmap/tests/test_page.js <page.html>: runs the page script against a stub DOM (no browser): Size by layout, hash state, game cell, effort rules.
// No game data. SPDX-License-Identifier: MIT
'use strict';
const fs = require('fs'), vm = require('vm'), assert = require('assert');
async function load(path) {
const html = fs.readFileSync(path, 'utf8');
const blob = /<script type="application\/octet-stream" id="D">(.*?)<\/script>/s.exec(html)[1];
const js = /<script>(.*?)<\/script>/s.exec(html)[1];
function el(id) {
  const o = { id, innerHTML: '', textContent: '', style: {}, clientWidth: 1200, offsetHeight: 20, attrs: {}, h: {}, scrollTop: 0, open: false,
    setAttribute(k, v) { this.attrs[k] = v; }, getAttribute() { return null; }, addEventListener(t, f) { (this.h[t] = this.h[t] || []).push(f); },
    querySelector() { return null; }, insertBefore() {}, appendChild() {}, firstChild: null, querySelectorAll() { return []; }, closest() { return null; }, focus() {} };
  return o;
}
const els = {}; ['D', 'map', 'tip', 'mb', 'side', 'hd', 'lg', 'cr', 'nav', 'app'].forEach(i => els[i] = el(i));
els.D.textContent = blob;
const note = el('note');
const win = el('window'); const doc = el('document');
doc.getElementById = i => els[i]; doc.querySelector = s => s == '.note' ? note : null; doc.body = el('body');
doc.createElement = () => Object.assign(el('c'), { getContext: () => ({ font: '', measureText: s => ({ width: String(s).length * 7 }) }) });
const loc = { hash: '', pathname: '/x', search: '' };
const hist = { state: null, replaceState(s, t, u) { this.state = s; if (typeof u == 'string') loc.hash = u.indexOf('#') >= 0 ? u.substr(u.indexOf('#')) : ''; }, pushState(s, t, u) { this.state = s; if (typeof u == 'string') loc.hash = u.indexOf('#') >= 0 ? u.substr(u.indexOf('#')) : ''; } };
const sb = { window: win, document: doc, location: loc, history: hist, atob, Response, Blob, DecompressionStream, Uint8Array, console, setTimeout, clearTimeout,
  getComputedStyle: () => ({}), innerWidth: 1400, innerHeight: 900, devicePixelRatio: 1 };
win.addEventListener = (t, f) => (win.h[t] = win.h[t] || []).push(f);
Object.assign(win, sb); sb.window = sb;
sb.addEventListener = win.addEventListener; sb.h = win.h;
const ctx = vm.createContext(sb);
vm.runInContext(js, ctx);
const run = c => vm.runInContext(c, ctx);
const fire = (o, t, e) => (o.h[t] || []).forEach(f => f(e || {}));
const nav = (attr, val) => fire(els.nav, 'click', { target: { getAttribute: k => k == attr ? val : null } });
const hash = h => { loc.hash = h; fire(win, 'hashchange'); };
const names = () => run('shown.map(function(c){return c.n;})');
const area = i => { let best = 0; const re = new RegExp('<rect data-i="' + i + '" x="[^"]*" y="[^"]*" width="([\\d.]+)" height="([\\d.]+)"', 'g'); let m; while ((m = re.exec(els.map.innerHTML))) best = Math.max(best, m[1] * m[2]); return best; };
function walkLeaves(n, f) { if (n.z !== undefined) { f(n); return; } n.k.forEach(k => walkLeaves(k, f)); }
for (let i = 0; i < 100 && !run('typeof shown!="undefined"&&shown.length'); i++) await new Promise(r => setTimeout(r, 50));
assert(run('shown.length') > 0, 'page did not draw: ' + els.hd.textContent);
return { run, fire, nav, hash, names, area, els, loc, win, doc };
}

function walkLeaves(n, f) { if (n.z !== undefined) { f(n); return; } n.k.forEach(k => walkLeaves(k, f)); }
// area share of every drawn top-level cell vs its measure share (the layout is the filtered tree's layout)
function checkLayout(P, label) {
  const cells = P.run('shown'); const sz = [], ar = []; let tot = 0, atot = 0;
  cells.forEach((c, i) => { const s = P.run('size')(c); if (s > 0) { sz.push(s); ar.push(P.area(i)); tot += s; atot += ar[ar.length - 1]; } });
  assert(sz.length >= 1, label + ': nothing drawn');
  sz.forEach((s, i) => assert(Math.abs(s / tot - ar[i] / atot) < 0.08, label + ': area share ' + (ar[i] / atot).toFixed(3) + ' vs measure share ' + (s / tot).toFixed(3)));
  return { n: sz.length, tot };
}
async function generic(path) {
  const P = await load(path), run = P.run, hash = P.hash, nav = P.nav, loc = P.loc, names = P.names, els = P.els;
  // 1. game cell hidden by default, shown by #game=1
  assert(!names().includes('game code'), 'game cell must be hidden by default');
  const bytes0 = run('size(cur())');
  hash('#game=1'); assert.strictEqual(run('GM'), 1);
  assert(names().includes('game code'), 'game cell shown with #game=1');
  const bytes1 = run('size(cur())'); assert(bytes1 > bytes0, 'totals include the game cell when shown');
  assert.strictEqual(run('D.views[0].root.k.filter(function(k){return k.gm;})[0].b[3]'), bytes1 - bytes0, 'game cell is in the stays-lifted state');
  hash('#game=1&state=gray'); assert.strictEqual(run('SF.join()'), 'gray'); assert(!names().includes('game code'), 'a state filter that excludes design removes the game cell');
  hash('#state=gray'); assert(!names().includes('game code')); 
  hash(''); assert.strictEqual(run('size(cur())'), bytes0);
  // 2. toggles write the hash and keep the other keys
  hash('#state=gray');
  nav('data-gm', '1'); assert(/game=1/.test(loc.hash) && /state=gray/.test(loc.hash), loc.hash);
  nav('data-z', 'effort'); assert(/size=effort/.test(loc.hash) && /game=1/.test(loc.hash) && /state=gray/.test(loc.hash), loc.hash);
  nav('data-z', 'bytes'); assert(!/size=/.test(loc.hash), 'default measure is not written: ' + loc.hash);
  nav('data-gm', '1'); assert(!/game=/.test(loc.hash), loc.hash);
  hash('#size=count'); assert.strictEqual(run('ZMS'), 'count'); hash('#size=bogus'); assert.strictEqual(run('ZMS'), 'bytes');
  hash('');
  // 3. layout follows the measure at the top level
  for (const z of ['bytes', 'count', 'effort']) {
    hash(z == 'bytes' ? '' : '#size=' + z);
    assert.strictEqual(run('ZM'), z);
    const r = checkLayout(P, z); assert(r.n >= 2, z + ': need two drawn cells');
    if (z == 'count') assert.strictEqual(r.tot, run('D.views[0].R0.c.reduce(function(a,b){return a+b;},0)'), 'count = leaf function count');
  }
  // 4. a design leaf has effort 0 and no area in effort mode; the panel lists it
  const root = run('D.views[0].root'); let designLeaves = 0, nonzeroDesign = 0;
  walkLeaves(root, l => { (l.mem || [l]).forEach(m => { if (m.s == 3) { designLeaves++; if (m.e) nonzeroDesign++; } }); });
  assert(designLeaves > 0 && nonzeroDesign == 0, 'design leaves: ' + designLeaves + ', with effort: ' + nonzeroDesign);
  hash('#size=effort&game=1');
  assert(run('size(D.views[0].root)') > 0);
  assert.strictEqual(run('D.views[0].root.e[3]'), 0, 'design state carries no effort');
  assert(!names().includes('game code'), 'game code (effort 0) is not drawn in effort mode');
  assert(/Stays lifted by design or bypassed: 0 effort \([\d,]+ bytes\)/.test(els.lg.innerHTML), 'panel lists the zero-effort bytes');
  assert(/estimate/.test(els.lg.innerHTML), 'effort labelled estimate');
  assert(/Game code vs SDK/.test(els.lg.innerHTML) && /proxy for build time/.test(els.lg.innerHTML), 'comparison line with game shown');
  assert(/of the estimated effort is done/.test(els.lg.innerHTML));
  hash('#size=effort'); assert(!/Game code vs SDK/.test(els.lg.innerHTML), 'no comparison line without the toggle');
  // 5. filters remove and re-lay out (no dimming)
  hash('');
  const full = run('size(cur())'), gray = run('D.views[0].R0.b[4]');
  hash('#state=gray');
  assert.strictEqual(run('size(cur())'), gray, 'state filter: totals are the gray bytes');
  let bad = 0; walkLeaves(run('rootOf()'), l => { (l.mem || [l]).forEach(m => { if (m.s != 4) bad++; }); }); assert.strictEqual(bad, 0, 'only gray leaves are left');
  assert(!/opacity="\.2"/.test(els.map.innerHTML), 'no dimming');
  checkLayout(P, 'state filter');
  assert(new RegExp('Filtered: ' + gray.toLocaleString('en-US') + ' of ' + full.toLocaleString('en-US') + ' bytes shown').test(els.lg.innerHTML), 'Filtered line');
  hash('#state=gray&size=count'); checkLayout(P, 'state filter by count');
  run('clearAll()'); assert(!/state=/.test(loc.hash)); hash(''); assert.strictEqual(run('size(cur())'), full); assert(/id="fl" style="visibility:hidden"/.test(els.lg.innerHTML), "filter line keeps its space, hidden, when no filter is on"); assert(!/Filtered: [1-9]/.test(els.lg.innerHTML));
  // drill path survives a filter change when the node still exists, else goes up
  hash(''); const top = run('cur().k'); let gi = -1; top.forEach((k, i) => { if (gi < 0 && k.k && !k.og && k.b[4] > 0 && k.b[0] > 0) gi = i; });
  if (gi >= 0) {
    run('go([' + gi + '],0,false)'); const nm = names()[1];
    hash('#state=gray');
    assert.strictEqual(names()[1], nm, 'drill path survives the filter');
    hash('#state=design'); assert(names().length == 1 || names()[1] != nm || run('cur().b[3]') > 0, 'path goes up when the node is gone');
  }
  hash('');
  console.log('ok page: hash state, layout by bytes/count/effort, game cell, design effort 0, filter re-layout');
}
async function bucket(path) {
  // fixture: port A has a big nn::os and a tiny nn::util, port B a big nn::util and a tiny nn::fs: nn::os is lumped into 'other modules' on the combined map and gets its own cell on A
  const P = await load(path), run = P.run, hash = P.hash;
  const topNames = () => run('cur().k.map(function(k){return k.n;})');
  assert(topNames().includes('other modules'), 'full view groups small modules: ' + topNames());
  assert(!topNames().includes('nn::os'), 'nn::os is inside other modules in the full view');
  hash('#port=fixA');
  assert(topNames().includes('nn::os'), 'filtered to fixA, nn::os has its own cell: ' + topNames());
  assert(!topNames().includes('nn::fs'), 'modules fixA does not use are gone');
  checkLayout(P, 'port filter');
  hash('#port=fixB'); assert(!topNames().includes('nn::os'), 'fixB has no nn::os');
  hash('');
  assert(!topNames().includes('nn::os') && topNames().includes('other modules'), 'unfiltered again: nn::os lumped');
  console.log('ok bucket: other-modules bucketing re-run on the filtered tree');
}


async function other(path) {
  // fixture: one module (nn::util) of 30 equal functions, 3 blue + 27 gray, all small under --min-pct 10: one other cell holds them
  const P = await load(path), run = P.run, hash = P.hash, loc = P.loc, shownN = P.names, names = () => run('names()');
  const click = i => P.fire(P.els.map, 'click', { target: { getAttribute: k => k == 'data-i' ? String(i) : null } });
  const idx = nm => shownN().findIndex(x => x == nm || (nm == 'other' && /^other \(/.test(x)));
  const cnt = n => { let c = 0; (function w(x) { if (x.z !== undefined) return; if (x.o) c++; (x.k || []).forEach(w); })(n); return c; };
  // one other per group, anywhere in the tree
  const bad = run('(function(){var bad=0;function w(n){if(n.z!==undefined)return;var o=0,i;for(i=0;i<n.k.length;i++){if(n.k[i].o)o++;w(n.k[i]);}if(o>1)bad++;}w(rootOf());return bad;})()');
  assert.strictEqual(bad, 0, 'at most one other cell per group');
  click(idx('nn::util')); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util']));
  const oi = idx('other'); assert(oi >= 0, 'nn::util has an other cell: ' + shownN());
  const oc = run('shown[' + oi + ']'); assert(oc.k.length >= 10 && run('shown[' + oi + '].b.filter(function(x){return x>0;}).length') >= 2, 'mixed-state stacked cell');
  assert.strictEqual(oc.b.reduce((a, b) => a + b, 0), run('size(shown[' + oi + '])'), 'segments sum to the cell size');
  const tipTxt = run('nodeTip')(oc, ['r', 'nn::util', 'other'], run('size(cur())')); assert(/unimplemented/.test(tipTxt) && /partial/.test(tipTxt) && /Y0|Y1/.test(tipTxt) && /nn::util > other/.test(tipTxt), tipTxt);
  click(oi); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util', 'other']), 'breadcrumb nn::util > other');
  assert(/path=nn%3A%3Autil\/~other/.test(loc.hash), 'hash keeps the path: ' + loc.hash);
  assert(/nn::util &gt; <b>other<\/b>/.test(P.els.cr.innerHTML) || /<b>other<\/b>/.test(P.els.cr.innerHTML), 'breadcrumb html');
  assert(run('cur().k.every(function(c){return c.z!==undefined;})') && run('cur().k.length') == oc.k.length, 'members individually, no nested other (re-bucket cannot shrink)');
  // reload: the same hash resolves to the same path
  const h = loc.hash; run('P=[]'); hash(''); hash(h); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util', 'other']), 'path restored from the hash');
  // state filter: non-matching members go, the bar re-shares
  hash(h + '&state=blue'); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util']), 'only 3 blue members, none small: no other cell, path goes up to nn::util');
  hash(h + '&state=gray'); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util', 'other']), 'path survives the state filter');
  assert(run('cur().k.every(function(c){return c.s==4;})') && run('cur().b[4]') > 0 && run('cur().b[2]') == 0 && run('cur().k.length') < oc.k.length, 'only gray members left, the bar re-shares: ' + run('cur().b'));
  // back goes up (Esc), and the hash drops the last element
  P.fire(P.doc, 'keydown', { key: 'Escape' }); assert.strictEqual(JSON.stringify(names().slice(1)), JSON.stringify(['nn::util'])); assert(!/~other/.test(loc.hash), loc.hash);
  console.log('ok other: one cell per group, drill, breadcrumb, hash path, state filter re-share');
}

async function unnamed(path) {
  const P = await load(path), run = P.run, hash = P.hash, nav = P.nav, loc = P.loc, names = P.names, els = P.els;
  const grpName = 'unnamed internal code';
  assert(!names().includes(grpName), 'hidden by default');
  assert(!/Unnamed internal code<\/button>[^]*aria-pressed="true"/.test(els.nav.innerHTML) && /data-un="1" aria-pressed="false"/.test(els.nav.innerHTML), 'toggle exists, off');
  assert(/Unnamed internal code: [\d,]+ bytes \([\d.]+% of SDK text\) in \d+ modules\./.test(els.lg.innerHTML), 'panel line, also with the toggle off');
  const b0 = run('size(cur())');
  hash('#unnamed=1'); assert.strictEqual(run('UN'), 1); assert(names().includes(grpName), 'shown with #unnamed=1');
  const b1 = run('size(cur())'); assert(b1 > b0);
  assert.strictEqual(run('D.views[0].root.k.filter(function(k){return k.gm==2;})[0].b[5]'), b1 - b0, 'unnamed state bytes');
  assert(/Unnamed internal code<\/button><small>/.test(els.lg.innerHTML) && /data-sf="unnamed"/.test(els.lg.innerHTML), 'state row appears with the toggle');
  hash(''); assert(!/data-sf="unnamed"/.test(els.lg.innerHTML), 'no state row without the toggle');
  hash('#unnamed=1&game=1'); assert(names().includes(grpName) && names().includes('game code'), 'both toggles combine');
  assert.strictEqual(run('size(cur())') - run('D.views[0].RR[1].b.reduce(function(a,b){return a+b;},0)'), b1 - b0, 'game on: totals add the unnamed bytes once');
  hash('#unnamed=1&state=unnamed'); assert.strictEqual(run('SF.join()'), 'unnamed'); assert.strictEqual(JSON.stringify(names()), JSON.stringify([grpName]));
  let bad = 0; run('(function(){var n=rootOf(),r=[];return n.k;})()').forEach(k => { walkLeaves(k, l => { if (l.s != 5) bad++; }); }); assert.strictEqual(bad, 0, 'unnamed state filter keeps only unnamed leaves');
  assert.strictEqual(run('size(cur())'), b1 - b0);
  hash('#unnamed=1&state=gray'); assert(!names().includes(grpName) || run('rootOf().k.every(function(k){return k.gm!=2;})'), 'gray filter removes the unnamed group');
  hash('#state=gray'); nav('data-un', '1');
  assert(/unnamed=1/.test(loc.hash) && /state=gray/.test(loc.hash), loc.hash);
  nav('data-gm', '1'); nav('data-z', 'count');
  assert(/unnamed=1/.test(loc.hash) && /game=1/.test(loc.hash) && /size=count/.test(loc.hash), loc.hash);
  nav('data-un', '1'); assert(!/unnamed=/.test(loc.hash), loc.hash); nav('data-gm', '1'); nav('data-z', 'bytes');
  hash('#unnamed=1&size=count'); const lf = []; walkLeaves(run('D.views[0].root.k.filter(function(k){return k.gm==2;})[0]'), l => lf.push(l));
  assert(lf.length >= 1 && lf.every(l => l.cnt >= 1 && l.e === 0 && l.s == 5), 'count estimated, effort 0');
  assert(run('shown.some(function(c){return c.n=="' + grpName + '";})'), 'drawn in count mode');
  hash('#unnamed=1&size=effort'); assert(!names().includes(grpName), 'effort 0: not drawn in effort mode');
  hash('#unnamed=1'); assert(/estimated/.test(run('leafTip')(lf[0])), 'tooltip says estimated');
  hash('');
  console.log('ok unnamed: toggle, hash with game/state/size, state row, panel line, estimated count, effort 0');
}
async function unnamedport(path) {
  const P = await load(path), run = P.run, hash = P.hash;
  hash('#unnamed=1'); const lf = []; walkLeaves(run('D.views[0].root.k.filter(function(k){return k.gm==2;})[0]'), l => lf.push(l));
  assert(lf.length >= 1 && lf.every(l => l.pm >= 1), 'port mask on the unnamed cells');
  const full = run('size(cur())');
  hash('#unnamed=1&port=fixA'); const a = run('size(cur())'); assert(a <= full && run('PF') == 1);
  const per = run('D.views[0].RR[2].pb'); assert(per[0] > 0 && per[1] > 0, 'both ports have the module: ' + per);
  hash('#unnamed=1&port=fixB'); assert(run('rootOf().k.some(function(k){return k.gm==2;})'), 'port B has the unnamed module');
  hash('');
  console.log('ok unnamedport: unnamed cells follow the port filter');
}
(async () => { if (process.argv[3] == 'unnamed') await unnamed(process.argv[2]); else if (process.argv[3] == 'unnamedport') await unnamedport(process.argv[2]); else if (process.argv[3] == 'other') await other(process.argv[2]); else if (process.argv[3] == 'bucket') await bucket(process.argv[2]); else await generic(process.argv[2]); })().catch(e => { console.error('FAIL', e.message); process.exit(1); });
