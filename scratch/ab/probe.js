// Run the real baseline + variant and measure the difference directly.
const fs=require('fs');
const dir='scratch/ab/';
const A=fs.readFileSync(dir+'baseline_A.js','utf8');
const B=fs.readFileSync(dir+'variant_B.js','utf8');
const ctx={};
const run=new Function('exports', A+'\n'+B+`
  exports.N=N; exports.hAt=hAt; exports.waterA=waterA; exports.waterB=waterB;
  exports.seaAt=seaAt; exports.SUN=SUN;
`);
run(ctx);
const {N,hAt,waterA,waterB,seaAt,SUN}=ctx;
let diff=0, n=0, maxd=0;
let ndhStats=[], slopeStats=[];
for(let j=0;j<N;j+=3) for(let i=0;i<N;i+=3){
  if(hAt(i,j)>0) continue;
  const a=waterA(i,j), b=waterB(i,j);
  const d=Math.abs(a[0]-b[0])+Math.abs(a[1]-b[1])+Math.abs(a[2]-b[2]);
  diff+=d; n++; if(d>maxd) maxd=d;
  // what is the actual wave slope?
  const u=i/N*6, v=j/N*6;
  const s=seaAt(u,v);
  slopeStats.push(Math.hypot(s.dx,s.dy)*0.30);
}
slopeStats.sort((x,y)=>x-y);
console.log('water pixels sampled:', n);
console.log('mean |A-B| per pixel (sum of channels):', (diff/n).toFixed(3));
console.log('max  |A-B|:', maxd.toFixed(1));
console.log();
console.log('wave slope magnitude (nx,ny before normalise):');
[0.5,0.9,0.99].forEach(p=>{
  console.log('  p'+(p*100)+' = '+slopeStats[Math.floor(slopeStats.length*p)].toFixed(3));
});
// what normal does that give, and what ndh?
const hv=[SUN[0],SUN[1],SUN[2]+1];
const hl=Math.hypot(...hv);
const hvn=hv.map(c=>c/hl);
[0.1,0.3,0.6,1.0].forEach(sl=>{
  const il=1/Math.sqrt(sl*sl+1);
  const ndh=(sl*hvn[0]*0.7 + sl*hvn[1]*0.7 + il*hvn[2]);
  console.log('  slope '+sl+' -> ndh ~'+ndh.toFixed(3)+
              '  spark='+(Math.pow(Math.max(0,ndh),220)*900).toFixed(1));
});

// where is the glitter actually landing, and how bright?
let bright=[], inBand=0, tot=0;
for(let j=0;j<N;j+=2) for(let i=0;i<N;i+=2){
  if(hAt(i,j)>0) continue;
  const b=waterB(i,j), a=waterA(i,j);
  const lift=(b[0]-a[0])+(b[1]-a[1])+(b[2]-a[2]);
  bright.push(lift); tot++;
  if(lift>20) inBand++;
}
bright.sort((x,y)=>y-x);
console.log();
console.log('brightness lift B over A, per pixel (sum of 3 channels):');
[0,0.001,0.01,0.05,0.2,0.5].forEach(p=>{
  console.log('  top '+(p*100).toFixed(1)+'% = '+bright[Math.floor(bright.length*p)].toFixed(1));
});
console.log('pixels lifted >20:', inBand, '('+(100*inBand/tot).toFixed(2)+'%)');
