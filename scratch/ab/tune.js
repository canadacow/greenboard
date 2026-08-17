// Solve for erosion strength and gain numerically, instead of guessing
// and burning A/B rounds. The model is structurally right; the question
// is only how hard the three erosion terms bite.
const CB_LO=900, CB_HI=2400;
const fr=x=>x-Math.floor(x);
const hash3=(x,y,z)=>fr(Math.sin(x*127.1+y*311.7+z*74.7)*43758.5453);
function noise3(x,y,z){const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
 let fx=x-ix,fy=y-iy,fz=z-iz;
 fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);fz=fz*fz*(3-2*fz);
 const L=(a,b,t)=>a+(b-a)*t;
 return L(L(L(hash3(ix,iy,iz),hash3(ix+1,iy,iz),fx),L(hash3(ix,iy+1,iz),hash3(ix+1,iy+1,iz),fx),fy),
          L(L(hash3(ix,iy,iz+1),hash3(ix+1,iy,iz+1),fx),L(hash3(ix,iy+1,iz+1),hash3(ix+1,iy+1,iz+1),fx),fy),fz);}
function fbm3(x,y,z){let v=0,a=0.5;for(let i=0;i<5;i++){v+=a*noise3(x,y,z);x*=2.02;y*=2.02;z*=2.02;a*=0.5;}return v;}
function worley(x,y,z){const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
 const fx=x-ix,fy=y-iy,fz=z-iz;let best=9;
 for(let dz=-1;dz<=1;dz++)for(let dy=-1;dy<=1;dy++)for(let dx=-1;dx<=1;dx++){
  const rx=dx+hash3(ix+dx,iy+dy,iz+dz)-fx;
  const ry=dy+hash3(ix+dx+17.3,iy+dy+17.3,iz+dz+17.3)-fy;
  const rz=dz+hash3(ix+dx+43.1,iy+dy+43.1,iz+dz+43.1)-fz;
  best=Math.min(best,Math.hypot(rx,ry,rz));}
 return best;}
const hash2=(x,y)=>fr(Math.sin(x*127.1+y*311.7)*43758.5453);
function noise2(x,y){const ix=Math.floor(x),iy=Math.floor(y);let fx=x-ix,fy=y-iy;
 fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);const L=(a,b,t)=>a+(b-a)*t;
 return L(L(hash2(ix,iy),hash2(ix+1,iy),fx),L(hash2(ix,iy+1),hash2(ix+1,iy+1),fx),fy);}
function fbm2(x,y){let v=0,a=0.5;for(let i=0;i<5;i++){v+=a*noise2(x,y);
 const nx=1.6*x+1.2*y,ny=-1.2*x+1.6*y;x=nx;y=ny;a*=0.5;}return v;}
const ss=(a,b,x)=>{const u=Math.max(0,Math.min(1,(x-a)/(b-a)));return u*u*(3-2*u);};

function density(px,y,pz,P){
 const t=(y-CB_LO)/(CB_HI-CB_LO); if(t<0||t>1)return 0;
 const profile=Math.min(ss(0,0.09,t),1-ss(0.34,1,t));
 const w1=worley(px*1.35,t*0.55,pz*1.35);
 const w2=worley(px*3.60+11,t*0.90+11,pz*3.60+11);
 const region=Math.max(0,1-w1*1.55), cells=Math.max(0,1-w2*1.42);
 let d=region*(0.45+0.85*cells)*profile;
 const sy=px*-0.85+pz*0.52;
 d*=0.55+0.45*Math.max(0,Math.sin(sy*1.7)*0.5+0.5);
 d+=(fbm2(px*0.42+55,pz*0.42)-P.syn)*0.40;
 if(d<=0)return 0;
 const ex=px,ey=y/900,ez=pz;
 // erosion is normalised: fbm3 averages ~0.5, so (1-fbm3) averages ~0.5
 // and a coefficient of 0.26 removes ~0.13 on average, not 0.26
 d-=(fbm3(ex*3.1+13,ey*3.1+13,ez*3.1+13)*-1+1)*P.e1;
 d-=(fbm3(ex*7.4+41,ey*7.4+41,ez*7.4+41)*-1+1)*P.e2;
 d-=(fbm3(ex*17+7,ey*17+7,ez*17+7)*-1+1)*P.e3;
 d-=(fbm3(ex*11+91,ey*11+91,ez*11+91)*-1+1)*P.e4*t;
 return Math.max(0,Math.min(1,d*P.gain));}

function evaluate(P){
 let cov=0,n=0,dens=[],peak=0;
 for(let j=0;j<130;j++)for(let i=0;i<130;i++){
  const px=i/130*6,pz=j/130*6; let mx=0,col=0;
  for(let s=0;s<12;s++){const y=CB_LO+(s+0.5)/12*(CB_HI-CB_LO);
   const d=density(px,y,pz,P); mx=Math.max(mx,d); col+=d;}
  n++; if(mx>0.05)cov++; dens.push(col/12); peak=Math.max(peak,mx);}
 dens.sort((a,b)=>a-b);
 return {cov:100*cov/n, peak:peak, p99:dens[Math.floor(n*0.99)],
         med:dens[n>>1]};}

// search: coverage 20-45% AND peak density high enough to be opaque
let best=null;
for(const gain of [1.55,2.0,2.6,3.2,4.0])
 for(const es of [0.5,0.65,0.8,1.0])
  for(const syn of [0.50,0.56,0.62]){
   const P={gain,e1:0.26*es,e2:0.15*es,e3:0.08*es,e4:0.22*es,syn};
   const r=evaluate(P);
   // want coverage in band and a genuinely opaque core
   if(r.cov<18||r.cov>46) continue;
   const score=Math.abs(r.cov-32)/32 + Math.max(0,0.85-r.peak)*2.5;
   if(!best||score<best.score) best={score,P,r,gain,es,syn};
  }
if(best){
 console.log('BEST  gain',best.gain,' erosion x',best.es,' synoptic',best.syn);
 console.log('  coverage',best.r.cov.toFixed(0)+'%  peak density',best.r.peak.toFixed(2),
             ' p99 column',best.r.p99.toFixed(3));
} else console.log('no parameter set met the constraints');
