// Mirror of the TEXTURE-BASED cloudDensity, so it can be measured.
const CB_LO=900, CB_HI=2400, WIND_DIR=2.1;
function uhash(x,y,z,period){
  x=((x%period)+period)%period; y=((y%period)+period)%period; z=((z%period)+period)%period;
  let vx=(Math.imul(x,1664525)+1013904223)|0, vy=(Math.imul(y,1664525)+1013904223)|0,
      vz=(Math.imul(z,1664525)+1013904223)|0;
  vx=(vx+Math.imul(vy,vz))|0; vy=(vy+Math.imul(vz,vx))|0; vz=(vz+Math.imul(vx,vy))|0;
  vx^=vx>>>16; vy^=vy>>>16; vz^=vz>>>16;
  vx=(vx+Math.imul(vy,vz))|0;
  return (vx>>>0)/4294967296;
}
function vnoise(x,y,z,period){
  const ix=Math.floor(x),iy=Math.floor(y),iz=Math.floor(z);
  let fx=x-ix,fy=y-iy,fz=z-iz;
  fx=fx*fx*(3-2*fx); fy=fy*fy*(3-2*fy); fz=fz*fz*(3-2*fz);
  const L=(a,b,t)=>a+(b-a)*t;
  const h=(dx,dy,dz)=>uhash(ix+dx,iy+dy,iz+dz,period);
  return L(L(L(h(0,0,0),h(1,0,0),fx),L(h(0,1,0),h(1,1,0),fx),fy),
           L(L(h(0,0,1),h(1,0,1),fx),L(h(0,1,1),h(1,1,1),fx),fy),fz);
}
function vfbm(x,y,z,period){let v=0,a=0.5,f=1;
  for(let i=0;i<5;i++){v+=a*vnoise(x*f,y*f,z*f,period*f);f*=2;a*=0.5;}return v;}
function worley(x,y,z,cells){
  const sx=x*cells,sy=y*cells,sz=z*cells;
  const ix=Math.floor(sx),iy=Math.floor(sy),iz=Math.floor(sz);
  let best=9;
  for(let dz=-1;dz<=1;dz++)for(let dy=-1;dy<=1;dy++)for(let dx=-1;dx<=1;dx++){
    const cx=ix+dx,cy=iy+dy,cz=iz+dz;
    const px=cx+uhash(cx,cy,cz,cells), py=cy+uhash(cx+71,cy+71,cz+71,cells),
          pz=cz+uhash(cx+149,cy+149,cz+149,cells);
    best=Math.min(best,Math.hypot(sx-px,sy-py,sz-pz));
  }
  return Math.max(0,1-best);
}
const remap=(v,a,b,c,d)=>c+(v-a)/(b-a)*(d-c);
// SHAPE texture lookup (what the GPU samples)
function shapeTex(u,v,w){
  u=u-Math.floor(u); v=v-Math.floor(v); w=w-Math.floor(w);
  const perlin=Math.max(0,Math.min(1,(vfbm(u*6,v*6,w*6,6)-0.25)*2));
  const wor=worley(u,v,w,6);
  const pw=Math.max(0,Math.min(1,remap(perlin,wor-1,1,0,1)));
  return [pw, worley(u,v,w,10), worley(u,v,w,16), worley(u,v,w,24)];
}
function detailTex(u,v,w){
  u=u-Math.floor(u); v=v-Math.floor(v); w=w-Math.floor(w);
  return [worley(u,v,w,6),worley(u,v,w,12),worley(u,v,w,20)];
}
const hash2=(x,y)=>uhash(Math.floor(x*8)+8192,Math.floor(y*8)+8192,1,1e9);
function noise2(x,y){const ix=Math.floor(x),iy=Math.floor(y);let fx=x-ix,fy=y-iy;
  fx=fx*fx*(3-2*fx);fy=fy*fy*(3-2*fy);const L=(a,b,t)=>a+(b-a)*t;
  return L(L(hash2(ix,iy),hash2(ix+1,iy),fx),L(hash2(ix,iy+1),hash2(ix+1,iy+1),fx),fy);}
function fbm2(x,y){let v=0,a=0.5;for(let i=0;i<5;i++){v+=a*noise2(x,y);
  const nx=1.6*x+1.2*y,ny=-1.2*x+1.6*y;x=nx;y=ny;a*=0.5;}return v;}
const ss=(a,b,x)=>{const u=Math.max(0,Math.min(1,(x-a)/(b-a)));return u*u*(3-2*u);};

function density(px,y,pz,T,SC,CUTa,EROa){
  T=T||0; SC=SC===undefined?0.16:SC;
  const t=(y-CB_LO)/(CB_HI-CB_LO); if(t<0||t>1)return 0;
  const wd=[Math.cos(WIND_DIR),Math.sin(WIND_DIR)];
  const xzx=px+wd[0]*T*0.012*(1+t*0.35), xzz=pz+wd[1]*T*0.012*(1+t*0.35);
  const profile=Math.min(ss(0,0.09,t),1-ss(0.34,1,t));
  const sh=shapeTex(xzx*SC, xzz*SC, t*0.30+T*0.020);
  const CUT=arguments[5]!==undefined?arguments[5]:0.55;
  const ERO=arguments[6]!==undefined?arguments[6]:0.35;
  const fbmW=sh[1]*0.625+sh[2]*0.25+sh[3]*0.125;
  let d=Math.max(0,(sh[0]-CUT)/(1-CUT));
  if(d>0) d=Math.max(0,remap(d,fbmW*ERO,1,0,1));
  d*=profile;
  const sy=xzx*-0.85+xzz*0.52;
  d*=0.55+0.45*Math.max(0,Math.sin(sy*1.7)*0.5+0.5);
  d+=(fbm2(xzx*0.42+55,xzz*0.42)-0.62)*0.40;
  if(d<=0)return 0;
  if(d<0.85){
    const dt=detailTex(xzx*0.95,xzz*0.95,t*1.4+T*0.06);
    const det=dt[0]*0.625+dt[1]*0.25+dt[2]*0.125;
    d=remap(d,det*(0.35+0.30*t),1,0,1);
  }
  return Math.max(0,Math.min(1,d*1.55));
}
module.exports={density,shapeTex,CB_LO,CB_HI};
