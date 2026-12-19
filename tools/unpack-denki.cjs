// Offline, intentionally restricted to the exact Drumulizer v1/v2 CFF font.
// Usage: node tools/unpack-denki.cjs input.woff2 output.otf
// Preserve design/fonts/OFL.txt alongside packaged copies.
const fs = require('node:fs');
const crypto = require('node:crypto');
const zlib = require('node:zlib');
const assert = require('node:assert/strict');
const [src,dst] = process.argv.slice(2);
assert(src && dst && /\.otf$/i.test(dst), 'input.woff2 output.otf');
const sha = x => crypto.createHash('sha256').update(x).digest('hex');
const w = fs.readFileSync(src);
assert.equal(sha(w), 'a194069493691193ba344b38b084623ce588f0527341f6e7c61917fae770e4ab',
             'Unexpected asset. Revalidate against v1 before conversion.');
assert.equal(w.toString('ascii',0,8),'wOF2OTTO');
const tags = {0:'cmap',1:'head',2:'hhea',3:'hmtx',4:'maxp',5:'name',6:'OS/2',
              7:'post',13:'CFF ',23:'vhea',24:'vmtx',28:'GSUB'};
let p=48;
const n=w.readUInt16BE(12);
const tables=[];
for (let i=0;i<n;++i) {
  const id=w[p++]; assert(tags[id] && id < 63);
  let x=0,b;
  do { b=w[p++]; x=x*128+(b&127); } while (b&128);
  tables.push({tag:tags[id],size:x});
}
const data=zlib.brotliDecompressSync(w.subarray(p,p+w.readUInt32BE(20)));
const out=Buffer.alloc(w.readUInt32BE(16));
const e=Math.floor(Math.log2(n)),stride=16*(2**e);
out.write('OTTO');
[n,stride,e,16*n-stride].forEach((v,i)=>out.writeUInt16BE(v,4+i*2));
function sum(b) {
  let value=0;
  for(let j=0;j<b.length;j+=4) value=(value+b.readUInt32BE(j))>>>0;
  return value;
}
let off=12+n*16, cursor=0, adj=0;
for (const t of tables) {
  t.off=off;
  data.copy(out,off,cursor,cursor+t.size);
  cursor+=t.size;
  if(t.tag==='head') { adj=off+8; out.writeUInt32BE(0,adj); }
  off+=(t.size+3)&~3;
  t.check=sum(out.subarray(t.off,off));
}
assert(adj && cursor===data.length && off===out.length);
tables.sort((a,b)=>Buffer.compare(Buffer.from(a.tag),Buffer.from(b.tag)));
tables.forEach((t,i)=>{
  const pos=12+16*i;
  out.write(t.tag,pos);
  [t.check,t.off,t.size].forEach((v,j)=>out.writeUInt32BE(v,pos+4+4*j));
});
out.writeUInt32BE((0xB1B0AFBA-sum(out))>>>0,adj);
assert.equal(sum(out),0xB1B0AFBA);
fs.writeFileSync(dst,out,{flag:'wx'});
console.log(sha(out),out.length,dst);
