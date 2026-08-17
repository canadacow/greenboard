// Faithful JS mirror of variant_B.glsl's cloud field, so the rendered
// result can be measured instead of guessed at.
const WIND_DIR=2.1, CB_LO=900, CB_HI=2400, WORLD=6;
const fr=x=>x-Math.floor(x);
function uhash(x,y,z){const M=0xFFFFFFFF;
 let vx=(x*1664525+1013904223)&M, vy=(y*1664525+1013904223)&M, vz=(z*1664525+1013904223)&M;
 vx=(vx+Math.imul(vy,vz))&M; vy=(vy+Math.imul(vz,vx))&M; vz=(vz+Math.imul(vx,vy))&M;
 vx^=vx>>>16; vy^=vy>>>16; vz^=vz>>>16;
 vx=(vx+Math.imul(vy,vz))&M;
 return (vx>>>0)/4294967296;}
const h3=(x,y,z)=>uhash(Math.floor(x*8)+8192,Math.floor(y*8)+8192,Math.floor(z*8)+8192);
function n3(x,y,z){const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
 let fx=x-ix,fy=y-iy,fz=z-iz;
 fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);fz=fz*fz*(3-2*fz);
 const L=(a,b,t)=>a+(b-a)*t;
 return L(L(L(h3(ix,iy,iz),h3(ix+1,iy,iz),fx),L(h3(ix,iy+1,iz),h3(ix+1,iy+1,iz),fx),fy),
          L(L(h3(ix,iy,iz+1),h3(ix+1,iy,iz+1),fx),L(h3(ix,iy+1,iz+1),h3(ix+1,iy+1,iz+1),fx),fy),fz);}
function fbm3(x,y,z){let v=0,a=0.5;for(let i=0;i<4;i++){v+=a*n3(x,y,z);x*=2.02;y*=2.02;z*=2.02;a*=0.5;}return v;}
function worley(x,y,z){const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
 const fx=x-ix,fy=y-iy,fz=z-iz;let best=9;
 for(let dz=-1;dz<=1;dz++)for(let dy=-1;dy<=1;dy++)for(let dx=-1;dx<=1;dx++){
  const rx=dx+h3(ix+dx,iy+dy,iz+dz)-fx;
  const ry=dy+h3(ix+dx+17.3,iy+dy+17.3,iz+dz+17.3)-fy;
  const rz=dz+h3(ix+dx+43.1,iy+dy+43.1,iz+dz+43.1)-fz;
  best=Math.min(best,Math.hypot(rx,ry,rz));}
 return best;}
const h2=(x,y)=>uhash(Math.floor(x*8)+8192,Math.floor(y*8)+8192,1);
function n2(x,y){const ix=Math.floor(x),iy=Math.floor(y);let fx=x-ix,fy=y-iy;
 fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);const L=(a,b,t)=>a+(b-a)*t;
 return L(L(h2(ix,iy),h2(ix+1,iy),fx),L(h2(ix,iy+1),h2(ix+1,iy+1),fx),fy);}
function fbm2(x,y){let v=0,a=0.5;for(let i=0;i<5;i++){v+=a*n2(x,y);
 const nx=1.6*x+1.2*y,ny=-1.2*x+1.6*y;x=nx;y=ny;a*=0.5;}return v;}
const ss=(a,b,x)=>{const u=Math.max(0,Math.min(1,(x-a)/(b-a)));return u*u*(3-2*u);};

function density(px,y,pz,T){
 T=T||0;
 const t=(y-CB_LO)/(CB_HI-CB_LO); if(t<0||t>1)return 0;
 const profile=Math.min(ss(0,0.09,t),1-ss(0.34,1,t));
 const wd=[Math.cos(WIND_DIR),Math.sin(WIND_DIR)];
 const dr=[wd[0]*T*0.012*(1+t*0.35), wd[1]*T*0.012*(1+t*0.35)];
 const xzx=px+dr[0], xzz=pz+dr[1];
 const wy=t+T*0.035;
 const wa=[fbm3(xzx*1.7+9,wy*1.7+9,xzz*1.7+9)-0.5, fbm3(xzx*1.7+23,wy*1.7+23,xzz*1.7+23)-0.5];
 const wb=[fbm3(xzx*4.3+51+T*0.06,wy*4.3+51,xzz*4.3+51)-0.5,
           fbm3(xzx*4.3+77+T*0.06,wy*4.3+77,xzz*4.3+77)-0.5];
 const wx=xzx+wa[0]*1.55+wb[0]*0.45, wz=xzz+wa[1]*1.55+wb[1]*0.45;
 const life=T*0.020;
 const w1=worley(wx*1.35,t*0.55+life,wz*1.35);
 const w2=worley(wx*3.60+11,t*0.90+life*2.1+11,wz*3.60+11);
 const region=Math.max(0,1-w1*1.55), cells=Math.max(0,1-w2*1.42);
 let d=region*(0.45+0.85*cells)*profile;
 const sy=xzx*-0.85+xzz*0.52;
 d*=0.55+0.45*Math.max(0,Math.sin(sy*1.7)*0.5+0.5);
 d+=(fbm2(xzx*0.42+55,xzz*0.42)-0.62)*0.40;
 if(d<=0)return 0;
 const ex=wx,ey=y/900,ez=wz;
 d-=(1-fbm3(ex*7.4+41,ey*7.4+41,ez*7.4+41))*0.09;
 d-=(1-fbm3(ex*17+7,ey*17+7,ez*17+7))*0.05;
 d-=(1-fbm3(ex*38+63,ey*38+63,ez*38+63))*0.025;
 d-=(1-fbm3(ex*11+91,ey*11+91,ez*11+91))*0.08*t;
 return Math.max(0,Math.min(1,d*4.0));}
module.exports={density,CB_LO,CB_HI,WORLD};
