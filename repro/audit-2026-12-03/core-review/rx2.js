const fs = require('fs');
const lines = fs.readFileSync('cases.tsv', 'utf8').split('\n').filter(Boolean);
let capsOnly = 0, same = 0, differ = 0, yeetErr = 0, jsErr = 0, bothErr = 0; const ex = new Map();
for (const line of lines) {
  const [pat, flags, hex, yeet] = line.split('\t');
  const input = Buffer.from(hex, 'hex').toString('latin1');
  let js;
  try { const m = new RegExp(pat, flags).exec(input); js = m ? (m.index + ',' + (m.index + m[0].length) + m.slice(1).map(g => '|' + (g === undefined ? '' : g)).join('')) : 'none'; js = js.replace(/\n/g, '~'); }
  catch (e) { js = 'ERROR'; }
  if (yeet === 'ERROR' && js === 'ERROR') { bothErr++; continue; }
  if (yeet === 'ERROR') { yeetErr++; if (ex.size < 40) ex.set('YEET REFUSES /' + pat + '/' + flags, ''); continue; }
  if (js === 'ERROR') { jsErr++; if (ex.size < 40) ex.set('JS REFUSES   /' + pat + '/' + flags, 'yeet ' + yeet); continue; }
  const span = x => x.split("|")[0];
  if (yeet === js) same++; else if (span(yeet) === span(js)) capsOnly++; else { differ++; const key = '/' + pat + '/' + flags; if (ex.size < 40 || key.length < 12) ex.set(key, 'on ' + JSON.stringify(input) + ': yeet ' + yeet + '   js ' + js); }
}
console.log(`${lines.length} cases: ${same} identical, ${capsOnly} same match but different captures, ${differ} DIFFERENT MATCH, ${bothErr} refused by both, ${yeetErr} refused only by yeet, ${jsErr} refused only by js`);
[...ex.entries()].sort((a, b) => a[0].length - b[0].length).slice(0, 22).forEach(([k, v]) => console.log('   ' + k.padEnd(30) + ' ' + v));
