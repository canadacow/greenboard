const fs=require('fs');
const dir='scratch/ab/';
const ctx={};
new Function('exports', fs.readFileSync(dir+'baseline_A.js','utf8')+`
  exports.N=N; exports.hAt=hAt; exports.seaAt=seaAt; exports.SUN=SUN;
`)(ctx);
const {N,hAt,seaAt,SUN}=ctx;
const hv=[SUN[0],SUN[1],SUN[2]+1];
const hl=Math.hypot(...hv); const H=hv.map(c=>c/hl);
let vals=[];
for(let j=0;j<N;j+=2) for(let i=0;i<N;i+=2){
  const d=-hAt(i,j); if(d<=0) continue;
  const u=i/N*6, v=j/N*6;
  const shoal=1+(1-Math.min(1,d/240))*1.6;
  const s=seaAt(u,v);
  let nx=-s.dx*0.95*shoal, ny=-s.dy*0.95*shoal;
  nx+=-(hAt(i+2,j)-hAt(i-2,j))/900*0.35;
  ny+=-(hAt(i,j+2)-hAt(i,j-2))/900*0.35;
  const il=1/Math.sqrt(nx*nx+ny*ny+1);
  nx*=il; ny*=il; const nz=il;
  vals.push(Math.max(0,nx*H[0]+ny*H[1]+nz*H[2]));
}
vals.sort((a,b)=>b-a);
console.log('ndh distribution over water:');
[0,0.001,0.01,0.05,0.25,0.5].forEach(p=>{
  const v=vals[Math.floor(vals.length*p)];
  console.log('  top '+(p*100).toFixed(1)+'%: ndh='+v.toFixed(4)+
    '  ^90='+(Math.pow(v,90)*700).toFixed(1)+
    '  ^30='+(Math.pow(v,30)*260).toFixed(1)+
    '  ^10='+(Math.pow(v,10)*110).toFixed(1));
});
console.log();
console.log('max ndh:', vals[0].toFixed(4), ' -> a perfect mirror would be 1.0');
