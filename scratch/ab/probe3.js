const fs=require('fs');
const ctx={};
new Function('exports', fs.readFileSync('scratch/ab/baseline_A.js','utf8')+`
  exports.N=N; exports.hAt=hAt;`)(ctx);
const {N,hAt}=ctx;
// how much of the frame is shallow enough to see the bottom at all?
let bands={};
let tot=0;
for(let j=0;j<N;j+=2) for(let i=0;i<N;i+=2){
  const d=-hAt(i,j); if(d<=0) continue;
  tot++;
  // the sand term survives as exp(-d*k). at what depth is it still visible?
  const kr=Math.exp(-d*0.055), kg=Math.exp(-d*0.016), kb=Math.exp(-d*0.0075);
  const vis=(kr+kg+kb)/3;
  const key = vis>0.5?'>50%':vis>0.2?'20-50%':vis>0.05?'5-20%':'<5%';
  bands[key]=(bands[key]||0)+1;
}
console.log('how much seabed colour survives to the surface:');
Object.entries(bands).sort().forEach(([k,v])=>
  console.log('  '+k.padEnd(8)+' '+v+' px  ('+(100*v/tot).toFixed(1)+'% of water)'));
// depth distribution
let ds=[];
for(let j=0;j<N;j+=2) for(let i=0;i<N;i+=2){
  const d=-hAt(i,j); if(d>0) ds.push(d);
}
ds.sort((a,b)=>a-b);
console.log();
console.log('water depth distribution:');
[0.05,0.25,0.5,0.75].forEach(p=>
  console.log('  p'+(p*100)+' = '+ds[Math.floor(ds.length*p)].toFixed(0)+' m'));
