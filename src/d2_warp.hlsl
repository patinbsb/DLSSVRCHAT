cbuffer Warp : register(b0) {
 float4 H[3]; uint4 OutputRect; uint4 SourceRect; uint4 Sizes; // source dimensions, raw slice, output slice
 uint4 Flags; // 0 raw passthrough, 1 bilinear source, 2 DLSS source; xform; source flipped (2 under GPU control: v7 sRGB source); GPU control
 uint4 Carrier; // v7: carrier image rectangle in eye-texture pixels (x, y, w, h); w=0 none
 uint4 Depth; // v7 depth reprojection: depth grid step, grid width, grid height, enabled
 uint4 OverlayInfo; // x UI passthrough; y DLSS filter; z linear light (1), minification (2), manual sRGB decode (4); w post-warp RCAS (0-100)
 float4 Unjitter[3]; // pose-jitter phase B (src/unjitter.h): output pixel -> pixel of the stamped eye camera, rows of a homography; [2].w != 0 enables it
 uint4 Debug; // (2026-11-30, debug overlays) x: the last 16 draws of this eye, 2 bits each, newest lowest (1 new VRChat frame, 2 held, 3 late); y bit 0: the frame-timing strip on
};
Texture2DArray<float4> Input : register(t0);
StructuredBuffer<uint> Presentation:register(t1);
Texture2DArray<float4> CurrentEye:register(t2);
Texture2DArray<float> ReferenceDepth:register(t3); // linear eye depth of the accepted source, 0 invalid
Texture2DArray<float> OverlayMask:register(t4); // this tick's overlay mask over the eye rectangle (SourceRect)
Texture2DArray<float4> WarpFill:register(t5); // premultiplied UI and coverage fill, applied after RCAS
Texture2DArray<float> CurrentDepth:register(t12); // this frame's full-res D4N1 decoded depth
Texture2DArray<float4> ReferenceEye:register(t7);
Texture2DArray<float> ReferenceOverlayMask:register(t10); // accepted reference frame's OverlayMask (eye snapshot orientation)
RWTexture2DArray<float4> Output : register(u0);
RWTexture2DArray<float4> FillOutput : register(u1);
SamplerState ClampLinear : register(s0);
// (2026-12-01) The size of the picture P addresses (the proxy, the DLSS output). The Record button's warp writes a smaller
// texture but keeps OutputRect.zw at the proxy's size (dispatch() only launches fewer groups), and passes that size again in
// Debug.zw with Debug.y bit 1, so OutSz equals OutputRect.zw today; it makes P's size explicit for the "P / size" lookups.
// (A black ring inside the offline replay's recorded pictures is not from these lookups and does not appear in live videos.)
static float2 OutSz;
#include "rcas.hlsli"
float2 OutputSize(){uint w,h,n;Input.GetDimensions(w,h,n);return float2(w,h);}
// v12: a separable (B, C) cubic through 9 bilinear taps (the 4x4 kernel's middle pairs merged per
// axis; valid while the middle weights are positive). Catmull-Rom is (0, 1/2), Mitchell (1/3, 1/3).
float2 CubicNear(float2 x,float B,float C){return ((12-9*B-6*C)*x*x*x+(-18+12*B+6*C)*x*x+(6-2*B))/6;}
float2 CubicFar(float2 x,float B,float C){return ((-B-6*C)*x*x*x+(6*B+30*C)*x*x+(-12*B-48*C)*x+(8*B+24*C))/6;}
float3 Cubic(float2 uv,float2 size,float B,float C,uint clampRing){
 float2 pos=uv*size,c1=floor(pos-.5)+.5,f=pos-c1;
 float2 w0=CubicFar(1+f,B,C),w1=CubicNear(f,B,C),w2=CubicNear(1-f,B,C),w3=CubicFar(2-f,B,C);
 float2 w12=w1+w2,o12=w2/w12;float2 t0=(c1-1)/size,t3=(c1+2)/size,t12=(c1+o12)/size;
 float3 r=0;
 r+=Input.SampleLevel(ClampLinear,float3(t0.x,t0.y,0),0).rgb*w0.x*w0.y;r+=Input.SampleLevel(ClampLinear,float3(t12.x,t0.y,0),0).rgb*w12.x*w0.y;r+=Input.SampleLevel(ClampLinear,float3(t3.x,t0.y,0),0).rgb*w3.x*w0.y;
 r+=Input.SampleLevel(ClampLinear,float3(t0.x,t12.y,0),0).rgb*w0.x*w12.y;r+=Input.SampleLevel(ClampLinear,float3(t12.x,t12.y,0),0).rgb*w12.x*w12.y;r+=Input.SampleLevel(ClampLinear,float3(t3.x,t12.y,0),0).rgb*w3.x*w12.y;
 r+=Input.SampleLevel(ClampLinear,float3(t0.x,t3.y,0),0).rgb*w0.x*w3.y;r+=Input.SampleLevel(ClampLinear,float3(t12.x,t3.y,0),0).rgb*w12.x*w3.y;r+=Input.SampleLevel(ClampLinear,float3(t3.x,t3.y,0),0).rgb*w3.x*w3.y;
 r/=(w0.x+w12.x+w3.x)*(w0.y+w12.y+w3.y);
 if(clampRing){int2 b=int2(c1-.5);float3 a0=Input.Load(int4(b,0,0)).rgb,a1=Input.Load(int4(b+int2(1,0),0,0)).rgb,a2=Input.Load(int4(b+int2(0,1),0,0)).rgb,a3=Input.Load(int4(b+1,0,0)).rgb;r=clamp(r,min(min(a0,a1),min(a2,a3)),max(max(a0,a1),max(a2,a3)));}
 return r;
}
// Goal 2026-11-20 (firstTickFillSharp): Catmull-Rom of the current eye texture (the fill's upscale; bilinear made the filled
// hand softer, moving-region gradient 0.84). Same 9-tap form as Cubic above.
// (own idea 40: the reference frame's eye, 3x3 mean one eye pixel apart, at source pixel src)
float3 ReferenceMean(float2 src,float2 pitch){float3 m=0;[unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++)m+=ReferenceEye.SampleLevel(ClampLinear,float3((src+float2(dx,dy)*pitch)/float2(Sizes.xy),0),0).rgb;return m/9;}
float3 CubicEye(float2 eyePixel,float slice,float C){ // (C 0.5 Catmull-Rom, 0.75 the sharper cubic)
 uint ew,eh,en;CurrentEye.GetDimensions(ew,eh,en);const float2 size=float2(ew,eh);
 float2 pos=eyePixel,c1=floor(pos-.5)+.5,f=pos-c1;
 float2 w0=CubicFar(1+f,0,C),w1=CubicNear(f,0,C),w2=CubicNear(1-f,0,C),w3=CubicFar(2-f,0,C);
 float2 w12=w1+w2,o12=w2/w12;float2 t0=(c1-1)/size,t3=(c1+2)/size,t12=(c1+o12)/size;
 float3 r=0;
 r+=CurrentEye.SampleLevel(ClampLinear,float3(t0.x,t0.y,slice),0).rgb*w0.x*w0.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t12.x,t0.y,slice),0).rgb*w12.x*w0.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t3.x,t0.y,slice),0).rgb*w3.x*w0.y;
 r+=CurrentEye.SampleLevel(ClampLinear,float3(t0.x,t12.y,slice),0).rgb*w0.x*w12.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t12.x,t12.y,slice),0).rgb*w12.x*w12.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t3.x,t12.y,slice),0).rgb*w3.x*w12.y;
 r+=CurrentEye.SampleLevel(ClampLinear,float3(t0.x,t3.y,slice),0).rgb*w0.x*w3.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t12.x,t3.y,slice),0).rgb*w12.x*w3.y;r+=CurrentEye.SampleLevel(ClampLinear,float3(t3.x,t3.y,slice),0).rgb*w3.x*w3.y;
 return max(r/((w0.x+w12.x+w3.x)*(w0.y+w12.y+w3.y)),0);
}
float Sinc(float x){float a=x*3.14159265359;return a<1e-5?1:sin(a)/a;}
float3 Decode(float3 c){return c<=.04045?c/12.92:pow((max(c,0)+.055)/1.055,2.4);}
float Kernel(float x,uint mode){
 x=abs(x);
 if(mode==0)return max(1-x,0);
 if(mode==5)return x<3?Sinc(x)*Sinc(x/3):0;
 float B=mode==3?1./3:mode==4?.2:0;
 float C=mode==3?1./3:mode==4?.4:mode==6?.75:.5;
 return x<1?CubicNear(x,B,C).x:x<2?CubicFar(x,B,C).x:0;
}
// Two adjacent lobes of the same sign are one hardware bilinear tap. Opposite signs
// stay separate so the interpolation coordinate remains between the two texels.
float2 NextTap(inout int pixel,int end,float centre,float scale,float size,uint mode){
 float a=Kernel((pixel-centre)/scale,mode);
 float b=pixel<end?Kernel((pixel+1-centre)/scale,mode):0;
 float coord=pixel+.5;
 ++pixel;
 if((OverlayInfo.z&4)==0&&a*b>0){
  coord+=b/(a+b);
  a+=b;
  ++pixel;
 }
 return float2(coord/size,a);
}
float3 ResampleTap(float2 uv){
 float3 color=Input.SampleLevel(ClampLinear,float3(uv,0),0).rgb;
 return (OverlayInfo.z&4)!=0?Decode(color):color;
}
float3 Resample(float2 uv,float2 size,uint mode,float2 scale){
 float2 pos=clamp(uv,-1,2)*size-.5;
 float support=mode==5?3:mode==0?1:2;
 int2 lo=int2(ceil(pos-support*scale)),hi=int2(floor(pos+support*scale));
 float3 sum=0;
 float total=0;
 float2 columns[10];
 int count=0;
 if(hi.x-lo.x<10){
  int x=lo.x;
  [loop]while(x<=hi.x){columns[count]=NextTap(x,hi.x,pos.x,scale.x,size.x,mode);++count;}
 }
 int y=lo.y;
 [loop]while(y<=hi.y){
  float2 ty=NextTap(y,hi.y,pos.y,scale.y,size.y,mode);
  if(count>0){
   [loop]for(int k=0;k<count;++k){
    float2 tx=columns[k];
    float weight=tx.y*ty.y;
    sum+=weight*ResampleTap(float2(tx.x,ty.x));
    total+=weight;
   }
  }else{
   int x=lo.x;
   [loop]while(x<=hi.x){
    float2 tx=NextTap(x,hi.x,pos.x,scale.x,size.x,mode);
    float weight=tx.y*ty.y;
    sum+=weight*ResampleTap(float2(tx.x,ty.x));
    total+=weight;
   }
  }
 }
 float3 result=sum/max(total,1e-5);
 if(mode==2){
  int2 b=int2(floor(pos));
  float3 a=Input.Load(int4(clamp(b,0,int2(size)-1),0,0)).rgb;
  float3 c=Input.Load(int4(clamp(b+int2(1,0),0,int2(size)-1),0,0)).rgb;
  float3 d=Input.Load(int4(clamp(b+int2(0,1),0,int2(size)-1),0,0)).rgb;
  float3 e=Input.Load(int4(clamp(b+1,0,int2(size)-1),0,0)).rgb;
  if((OverlayInfo.z&4)!=0){a=Decode(a);c=Decode(c);d=Decode(d);e=Decode(e);}
  result=clamp(result,min(min(a,c),min(d,e)),max(max(a,c),max(d,e)));
 }
 return result;
}
float3 Filtered(float2 uv,uint mode,bool advanced){
 if(advanced&&((OverlayInfo.z&6)!=0||mode==5)){
  float2 size=OutputSize();
  float2 footprint=float2(1,1);
  if((OverlayInfo.z&2)!=0)footprint=max(size/max(float2(OutputRect.zw),1),1);
  return Resample(uv,size,mode,footprint);
 }
 if(advanced&&mode==6)return Cubic(uv,OutputSize(),0,.75,0);
 if(mode==1||mode==2)return Cubic(uv,OutputSize(),0,.5,mode==2);
 if(mode==3)return Cubic(uv,OutputSize(),1./3,1./3,0);
 if(mode==4)return Cubic(uv,OutputSize(),.2,.4,0);
 return Input.SampleLevel(ClampLinear,float3(uv,0),0).rgb;
}
float3 Encode(float3 c){return c<=.0031308?c*12.92:1.055*pow(max(c,0),1/2.4)-.055;}
void ApplyFill(inout float3 color,inout float4 fill,float3 source,float weight,bool deferFill){
 if(deferFill)fill=lerp(fill,float4(source,1),weight);
 else color=lerp(color,source,weight);
}
// Linear eye depth of the accepted source at a source pixel; invalid (0) counts as 1000 m.
// Depth.x: the grid's depth step in bits 0..7; bits 8..15, when nonzero, the step that sets the march density (the Step 6
// oracle holds it at the decoded grid's step, so full-resolution depth changes only the depth, not the march).
uint GridStep(){return max(Depth.x&255u,1u);}
uint MarchStep(){uint m=(Depth.x>>8)&255u;return m?m:GridStep();}
int2 DepthCell(float2 centerCoord,uint step){return int2(floor((centerCoord-.5)/float(max(step,1u))+.5));}
// Depth.w 2 (Step 6 addressing, offline switch D2_DEPTH_ADDRESSING): the nearest sample by the avatar's own placement,
// sample (X, Y) at pixel ((X d) & ~1, Y d) of an even-width picture, measured from the pixel centre s - 0.5.
float SurfaceDepth(float2 s){
 int2 cell;
 if(Depth.w==2){float d=float(GridStep());float2 p=s-.5;int2 c0=int2(floor(p/d));
  float x0=float(uint(max(c0.x,0)*GridStep())&~1u),x1=float(uint(max(c0.x+1,0)*GridStep())&~1u);
  cell=int2(abs(p.x-x1)<abs(p.x-x0)?c0.x+1:c0.x,int(round(p.y/d)));}
 else cell=DepthCell(s,GridStep());
 cell=clamp(cell,0,int2(Depth.yz)-1);float z=ReferenceDepth.Load(int4(cell,0,0));return z>0?z:1000;}
// (2026-12-01, the -27 headset: "hand blur still happening on auto while using sticks". The depth march below moves each pixel by
// the camera's translation since the reference frame, and while walking with the stick that is locomotion, which the wearer's
// own body travels with: the hand and sleeve were pushed by the walk and the gaps stretched into horizontal streaks. OverlayInfo.z
// bit 20, set by the CPU while ownBodyMotion applies (Automatic: camera faster than ownBodySpeed): the march passes through own
// body samples (v5 class 1, grown across the hand by d2_decode.hlsl classgrow), and a pixel whose rotation-only position is own
// body takes it from there.)
bool OwnBodyAt(float2 s){ // (2026-12-02, the -28 headset: streaks at the outline, "the light is missing some pixels around the
 // edges": the outline's depth samples often hold the background's depth, so own body within one sample counts)
 const int2 c0=DepthCell(s,GridStep());bool own=false;
 [unroll]for(int y=-1;y<=1;y++)[unroll]for(int x=-1;x<=1;x++){const int2 cell=clamp(c0+int2(x,y),0,int2(Depth.yz)-1);
  const float z=ReferenceDepth.Load(int4(cell,0,0));own=own||(z>0&&(asuint(z)&7u)==1u);} // (z>0: the depth floor counts, OwnNowAt)
 return own;}
float MarchDepth(float2 s){
 if((OverlayInfo.z&0x100000u)!=0&&OwnBodyAt(s))return 1000;
 return SurfaceDepth(s);}
// Own body (D4N1 class 1) at this frame's pixel-exact depth cell.
bool OwnNowAt(float2 e){
 const uint d=max(Depth.x&255u,1u);const float z=CurrentDepth.Load(int4(clamp(DepthCell(e,d),int2(0,0),int2(Depth.yz)-1),0,0));
 return z>0&&(asuint(z)&7u)==1u;}
void WarpPixel(uint3 id,bool advanced){
 if(any(id.xy>=OutputRect.zw))return;
 // An older swapchain texture's draw (d2_decode.hlsl present, Presentation[26]): the proxy keeps its picture.
 if(Flags.w!=0&&Presentation[26]!=0)return;
 bool deferFill=advanced&&OverlayInfo.w>0;
 // Phase B: the compositor reprojects this picture toward a display pose that carries the driver's
 // jitter. P is where this output pixel lies in the stamped eye camera's picture once that jitter
 // is cancelled; every path below addresses the picture at P instead of at the pixel centre.
 OutSz=(Debug.y&2u)!=0&&Debug.z>0&&Debug.w>0?float2(Debug.zw):float2(OutputRect.zw);
 float2 P=float2(id.xy)+.5;
 if(Unjitter[2].w!=0){float3 h=float3(P,1),u=float3(dot(Unjitter[0].xyz,h),dot(Unjitter[1].xyz,h),dot(Unjitter[2].xyz,h));if(u.z>1e-6)P=u.xy/u.z;}
 float3 color;
 float4 fill=0;
 bool gpuControl=Flags.w!=0;
 if(Flags.x==0||(gpuControl&&Presentation[0]==0)){
  float2 uv=(SourceRect.xy+P/OutSz*SourceRect.zw)/(gpuControl?H[0].xy:float2(Sizes.xy));
  if(gpuControl&&Flags.z==2&&Presentation[25]!=0){ // v12: this read's own eye pixel -> visible source map (d2_decode.hlsl present)
   float3 e=float3(P,1),q=0;[unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++)q[r]+=asfloat(Presentation[16+r*3+c])*e[c];
   uv=q.z>1e-6?(q.xy/q.z+float2(SourceRect.xy))/H[0].xy:uv;
  }else if(Flags.z==2&&H[2].w>.5){ // v7: last accepted eye pixel -> visible source mapping (H[0].zw, H[1], H[2].xyz); v12: also the CPU fallback
   float3x3 M=float3x3(H[0].z,H[0].w,H[1].x,H[1].y,H[1].z,H[1].w,H[2].x,H[2].y,H[2].z);float3 q=mul(M,float3(P,1));
   uv=q.z>1e-6?q.xy/q.z/H[0].xy:uv;
  }
  color=gpuControl?CurrentEye.SampleLevel(ClampLinear,float3(uv,Sizes.z),0).rgb:Input.SampleLevel(ClampLinear,float3(uv,Sizes.z),0).rgb;
  if(Flags.y==1)color=Encode(color);
  if(deferFill)fill=float4(color,1);
 }else{
  // Hidden-area mask (HAM) early-out: VRChat's fixed HAM pixels are black with alpha 0.
  // Checking a 5-tap cross (+/-2 input px, ~4 output px margin) skips depth march, 9-tap cubic,
  // mirror/UI guards, and stereo fill on ~20-25% of all Valve Index pixels.
  if(gpuControl&&Flags.z==2&&Flags.x==2&&!deferFill){
   bool inStrip=false;
   if((Debug.y&1u)!=0){const int2 so=int2(id.xy)-int2(int(OutputRect.z)/2-16*9,int(OutputRect.w)*3/10);inStrip=so.x>=-3&&so.y>=-3&&so.x<16*18+1&&so.y<19;}
   if(!inStrip){
    uint ewH,ehH,enH;CurrentEye.GetDimensions(ewH,ehH,enH);
    const int2 eMax=int2(ewH,ehH)-1;
    const int2 ecH=clamp(int2(floor(SourceRect.xy+P/OutSz*SourceRect.zw)),int2(0,0),eMax);
    const float4 h0=CurrentEye.Load(int4(ecH,Sizes.z,0));
    if(h0.a==0&&all(h0.rgb==0)){
     const float4 h1=CurrentEye.Load(int4(clamp(ecH+int2(-2,0),int2(0,0),eMax),Sizes.z,0));
     const float4 h2=CurrentEye.Load(int4(clamp(ecH+int2(2,0),int2(0,0),eMax),Sizes.z,0));
     const float4 h3=CurrentEye.Load(int4(clamp(ecH+int2(0,-2),int2(0,0),eMax),Sizes.z,0));
     const float4 h4=CurrentEye.Load(int4(clamp(ecH+int2(0,2),int2(0,0),eMax),Sizes.z,0));
     if(h1.a==0&&all(h1.rgb==0)&&h2.a==0&&all(h2.rgb==0)&&h3.a==0&&all(h3.rgb==0)&&h4.a==0&&all(h4.rgb==0)){
      Output[uint3(OutputRect.xy+id.xy,Sizes.w)]=float4(0,0,0,1);
      return;
     }
    }
   }
  }
  float3 p=float3(P,1);if(gpuControl?Presentation[10]!=0:Flags.z!=0)p.y=OutSz.y-p.y;
  float3 q;
  if(gpuControl){q=0;[unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++)q[r]+=asfloat(Presentation[1+r*3+c])*p[c];}
  else q=float3(dot(H[0].xyz,p),dot(H[1].xyz,p),dot(H[2].xyz,p));
  // V7 depth reprojection: find where this eye pixel's ray first meets the accepted source's
  // depth. A source point at linear depth z lands on pixel p0 + a/z (the epipolar line), so the
  // ray is marched near to far in uniform steps of 1/z, then bisected. Marching from the near end
  // keeps a near surface's leading edge, which a search started at the rotation-only pixel loses
  // once the camera offset exceeds a few cm (v10 widens the origin guard to 10 cm).
  // (2026-12-02, ownBodyEye, OverlayInfo.z bit 21; the -29 headset with the stencil avatar: "still looks like a streaky mess"
  // walking with the stick and moving the hand) The one-tick-old DLSS picture holds the own body where it was, and the area it
  // uncovered has no reference data. Every pixel that is own body now, or was own body in the reference where this pixel reads
  // from (the rotation-only position or the march's landing), shows the current eye frame instead.
  // (ownBodyEye 2, OverlayInfo.z bit 22, the optical-flow test of 2026-12-02: only the uncovered part, a pixel that is not own
  // body now but was in the reference; the body itself keeps the warped DLSS picture, which a flow file can move)
  bool ownEye=false,ownNow=false,mirrorNow=false,mirrorFillEye=false,uiFillEye=false;const bool eyeAll=(OverlayInfo.z&0x200000u)!=0,eyeUncovered=(OverlayInfo.z&0x400000u)!=0,eyeSmart=eyeAll&&eyeUncovered;
  const bool mirrorReprojOn=(OverlayInfo.z&0x800000u)!=0;
  const bool uiGuardOn=(OverlayInfo.z&0x1000000u)!=0;
  float curZVal=0;float2 p0Save=0;bool haveP0=false;
  if(gpuControl&&Flags.z==2&&Depth.w!=0&&q.z>1e-6){
   float3 g=float3(asfloat(Presentation[12]),asfloat(Presentation[13]),asfloat(Presentation[14]));
   float2 p0=q.xy/q.z,a=p0*g.z-g.xy;
   p0Save=p0;haveP0=true;
   {const float2 de=p.xy/OutSz*float2(SourceRect.zw);const uint dd=max(Depth.x&255u,1u);
    curZVal=CurrentDepth.Load(int4(clamp(DepthCell(de,dd),int2(0,0),int2(Depth.yz)-1),0,0));
    mirrorNow=curZVal>.06&&(asuint(curZVal)&7u)==2u;}
   if(eyeAll||eyeUncovered){ownNow=curZVal>0&&(asuint(curZVal)&7u)==1u;ownEye=(eyeAll&&!eyeSmart&&ownNow)||(!ownNow&&OwnBodyAt(p0));}
   if((OverlayInfo.z&0x100000u)!=0&&OwnBodyAt(p0))a=0; // (own body: rotation-only avoids wrong-way depth parallax)
   if(dot(a,a)>1e-8){
    float wMax=1/max(.2,.01-g.z),span=length(a)*wMax;uint n=clamp(uint(ceil(span/(1.5*float(MarchStep())))),1,32);
    float front=wMax,behind=0;
    [loop]for(uint i=0;i<=n;i++){float w=wMax*(1-float(i)/n);if(w*MarchDepth(p0+a*w)<=1){behind=w;front=i?wMax*(1-float(i-1)/n):w;break;}}
    // (5 halvings at the grid's march step; a coarser march (marchScale, weekend run) adds one per doubling of the step)
    const uint halvings=5+firstbithigh(max(MarchStep()/GridStep(),1u));
    [loop]for(uint k=0;k<halvings;k++){float w=.5*(front+behind);if(w*MarchDepth(p0+a*w)<=1)behind=w;else front=w;}
    q=float3(p0+a*behind,1);
    if((eyeAll||eyeUncovered)&&!ownNow)ownEye=ownEye||OwnBodyAt(q.xy);
   }
  }
  // Smart own-body mode (ownBodyEye == 3): keep rotation-warped 2x DLSS on still own body,
  // fall back to crisp CubicEye when hands/body move or uncover background.
  if(eyeSmart&&ownNow&&Flags.x==2){
   bool keepDlss=false;
   uint rw,rh,rn;ReferenceEye.GetDimensions(rw,rh,rn);
   if(haveP0&&rw>0&&rh>0&&OwnBodyAt(p0Save)&&all(p0Save>=2.0)&&all(p0Save<=float2(Sizes.xy)-2.0)){
    const float2 eyeO=SourceRect.xy+P/OutSz*SourceRect.zw;
    uint ew,eh,en;CurrentEye.GetDimensions(ew,eh,en);
    const int2 ec=clamp(int2(floor(eyeO)),int2(0,0),int2(ew,eh)-1);
    const float4 mc=CurrentEye.Load(int4(ec,Sizes.z,0));
    if(!(mc.a==0&&all(mc.rgb==0))){
     float3 meanCur=0,minCur=1,maxCur=0;
     [unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++){
      float3 ce=CurrentEye.Load(int4(clamp(ec+int2(dx,dy),int2(0,0),int2(ew,eh)-1),Sizes.z,0)).rgb;
      if(Flags.y==1)ce=Encode(ce);else ce=saturate(ce);
      meanCur+=ce;minCur=min(minCur,ce);maxCur=max(maxCur,ce);
     }
     meanCur/=9.0;
     const float3 spanC=maxCur-minCur;
     const float edgeC=max(spanC.r,max(spanC.g,spanC.b));
     const float3 dOwn=abs(meanCur-ReferenceMean(p0Save,float2(1,1)));
     const float effOwn=max(0.0,max(dOwn.r,max(dOwn.g,dOwn.b))-0.20*edgeC);
     if(effOwn<=0.025){q=float3(p0Save,1);keepDlss=true;}
    }
   }
   if(!keepDlss)ownEye=true;
  }
  // DLSSFLOW4 Mirror reflection judder guard (class 2): keep depth-warped 2x DLSS where stationary reflected
  // room agrees with ReferenceDepth + ReferenceEye; switch to rotation-only 2x DLSS at p0Save on wearer's own
  // reflection; fall back to crisp CubicEye on disocclusions/fast movers. Zero frame mixing.
  if(mirrorReprojOn&&mirrorNow&&Flags.x==2&&haveP0&&q.z>1e-6&&!ownEye){
   const float2 qDep=q.xy/q.z;
   uint rw,rh,rn;ReferenceEye.GetDimensions(rw,rh,rn);
   if(rw>0&&rh>0){
    const float2 eyeO=SourceRect.xy+P/OutSz*SourceRect.zw;
    uint ew,eh,en;CurrentEye.GetDimensions(ew,eh,en);
    const int2 ec=clamp(int2(floor(eyeO)),int2(0,0),int2(ew,eh)-1);
    const float4 mc=CurrentEye.Load(int4(ec,Sizes.z,0));
    if(!(mc.a==0&&all(mc.rgb==0))){
     float3 meanCur=0,minCur=1,maxCur=0;
     [unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++){
      float3 ce=CurrentEye.Load(int4(clamp(ec+int2(dx,dy),int2(0,0),int2(ew,eh)-1),Sizes.z,0)).rgb;
      if(Flags.y==1)ce=Encode(ce);else ce=saturate(ce);
      meanCur+=ce;minCur=min(minCur,ce);maxCur=max(maxCur,ce);
     }
     meanCur/=9.0;
     const float3 spanC=maxCur-minCur;
     const float edgeC=max(spanC.r,max(spanC.g,spanC.b));
     const bool insideDep=all(qDep>=2.0)&&all(qDep<=float2(Sizes.xy)-2.0);
     bool badDep=!insideDep;
     if(insideDep){
      const float zDep=SurfaceDepth(qDep);
      const bool disoccDep=curZVal<.5e3&&zDep<.5e3&&abs(zDep-curZVal)>0.25*max(curZVal,zDep);
      const float3 dd=abs(meanCur-ReferenceMean(qDep,float2(1,1)));
      const float effDep=max(0.0,max(dd.r,max(dd.g,dd.b))-0.20*edgeC);
      badDep=disoccDep||effDep>0.035;
     }
     if(badDep){
      bool goodRot=false;
      if(length(qDep-p0Save)>0.5){
       const bool insideRot=all(p0Save>=2.0)&&all(p0Save<=float2(Sizes.xy)-2.0);
       if(insideRot){
        const float zRot=SurfaceDepth(p0Save);
        const bool disoccRot=curZVal<.5e3&&zRot<.5e3&&abs(zRot-curZVal)>0.25*max(curZVal,zRot);
        const float3 dr=abs(meanCur-ReferenceMean(p0Save,float2(1,1)));
        const float effRot=max(0.0,max(dr.r,max(dr.g,dr.b))-0.20*edgeC);
        goodRot=!disoccRot&&effRot<=0.030;
       }
      }
      if(goodRot)q=float3(p0Save,1);
      else mirrorFillEye=true;
     }
    }
   }
  }
  // Sample OverlayMask once for UI/Personal-Mirror guard and anti-ringing.
  float uiM=0;
  if(gpuControl&&Flags.z==2&&uiGuardOn){
   uint omW,omH,omN;OverlayMask.GetDimensions(omW,omH,omN);
   if(omW>0&&omH>0)uiM=OverlayMask.SampleLevel(ClampLinear,float3(P/OutSz,0),0);
  }
  // DLSSFLOW4 Personal Mirror & Overlay Motion/Judder Guard:
  // VRChat renders the Personal Mirror and UI overlays after CarrierD4N1 (OverlayMask > 0.25).
  // 1) Inside current OverlayMask (uiM > 0.25): verify depth-warped (world menu), rotation-only, and
  //    screen-fixed (HUD) positions against ReferenceEye + ReferenceOverlayMask; keep 2x DLSS where
  //    stationary, else fall back to crisp CubicEye (zero frame mixing).
  // 2) Outside current OverlayMask (uiM <= 0.25): if the reprojected reference lookup q.xy lands on
  //    ReferenceOverlayMask (newly uncovered background behind a moving Personal Mirror/laser/HUD),
  //    fall back to CubicEye instead of pasting a 1-tick-old double-image ghost from Reference.
  if(uiGuardOn&&OverlayInfo.x==0&&Flags.x==2&&!ownEye&&!mirrorFillEye&&haveP0&&q.z>1e-6){
   uint romW,romH,romN;ReferenceOverlayMask.GetDimensions(romW,romH,romN);
   const bool haveRefOv=romW>0&&romH>0;
   const bool refFlipped=Presentation[10]!=0;
   const float2 invSizes=1.0/float2(Sizes.xy);
   const float2 qDep=q.xy/q.z;
   if(uiM>0.25){
    uint rw,rh,rn;ReferenceEye.GetDimensions(rw,rh,rn);
    if(rw>0&&rh>0){
     const float2 eyeO=SourceRect.xy+P/OutSz*SourceRect.zw;
     uint ew,eh,en;CurrentEye.GetDimensions(ew,eh,en);
     const int2 ec=clamp(int2(floor(eyeO)),int2(0,0),int2(ew,eh)-1);
     const float4 mc=CurrentEye.Load(int4(ec,Sizes.z,0));
     if(!(mc.a==0&&all(mc.rgb==0))){
      float3 meanCur=0,minCur=1,maxCur=0;
      [unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++){
       float3 ce=CurrentEye.Load(int4(clamp(ec+int2(dx,dy),int2(0,0),int2(ew,eh)-1),Sizes.z,0)).rgb;
       if(Flags.y==1)ce=Encode(ce);else ce=saturate(ce);
       meanCur+=ce;minCur=min(minCur,ce);maxCur=max(maxCur,ce);
      }
      meanCur/=9.0;
      const float3 spanC=maxCur-minCur;
      const float edgeC=max(spanC.r,max(spanC.g,spanC.b));
      bool okUi=false;
      if(all(qDep>=2.0)&&all(qDep<=float2(Sizes.xy)-2.0)){
       float2 uv1=qDep*invSizes;if(refFlipped)uv1.y=1.0-uv1.y;
       const bool refWasOv1=!haveRefOv||ReferenceOverlayMask.SampleLevel(ClampLinear,float3(uv1,0),0)>0.25;
       if(refWasOv1){
        const float3 d1=abs(meanCur-ReferenceMean(qDep,float2(1,1)));
        if(max(0.0,max(d1.r,max(d1.g,d1.b))-0.20*edgeC)<=0.035)okUi=true;
       }
      }
      if(!okUi&&all(p0Save>=2.0)&&all(p0Save<=float2(Sizes.xy)-2.0)){
       float2 uv2=p0Save*invSizes;if(refFlipped)uv2.y=1.0-uv2.y;
       const bool refWasOv2=!haveRefOv||ReferenceOverlayMask.SampleLevel(ClampLinear,float3(uv2,0),0)>0.25;
       if(refWasOv2){
        const float3 d2=abs(meanCur-ReferenceMean(p0Save,float2(1,1)));
        if(max(0.0,max(d2.r,max(d2.g,d2.b))-0.20*edgeC)<=0.030){q=float3(p0Save,1);okUi=true;}
       }
      }
      if(!okUi){
       const float2 eFixed=p.xy/OutSz*float2(Sizes.xy);
       if(all(eFixed>=2.0)&&all(eFixed<=float2(Sizes.xy)-2.0)){
        float2 uv3=eFixed*invSizes;if(refFlipped)uv3.y=1.0-uv3.y;
        const bool refWasOv3=!haveRefOv||ReferenceOverlayMask.SampleLevel(ClampLinear,float3(uv3,0),0)>0.25;
        if(refWasOv3){
         const float3 d3=abs(meanCur-ReferenceMean(eFixed,float2(1,1)));
         if(max(0.0,max(d3.r,max(d3.g,d3.b))-0.20*edgeC)<=0.030){q=float3(eFixed,1);okUi=true;}
        }
       }
      }
      if(!okUi)uiFillEye=true;
     }
    }
   }else if(haveRefOv&&all(qDep>=1.0)&&all(qDep<=float2(Sizes.xy)-1.0)){
    // 5-tap +/-1.5 input px check catches DLSS/cubic filter bleed around the trailing overlay edge.
    float refOv=0;
    [unroll]for(uint k=0;k<5;k++){
     float2 o=k==0?0:float2(k&1?1.5:-1.5,k&2?1.5:-1.5);
     float2 uvr=(qDep+o)*invSizes;if(refFlipped)uvr.y=1.0-uvr.y;
     refOv=max(refOv,ReferenceOverlayMask.SampleLevel(ClampLinear,float3(uvr,0),0));
    }
    if(refOv>0.25)uiFillEye=true;
   }
  }
  float2 uv=q.xy/q.z/float2(Sizes.xy);
  if(Flags.x==2&&advanced&&OverlayInfo.y==6&&uiM>0.25&&!uiFillEye&&!ownEye&&!mirrorFillEye)
   color=Cubic(uv,OutputSize(),0,.75,1);
  else
   color=Filtered(uv,Flags.x==2?OverlayInfo.y:0,advanced);
  if(advanced&&Flags.x==2&&(OverlayInfo.z&1)!=0)color=Encode(saturate(color));
  if(Flags.x==1&&!(gpuControl&&Flags.z==2))color=Encode(color);
  float fillWeight=0;float3 fillEye=0;
  if((ownEye||mirrorFillEye||uiFillEye)&&Flags.x==2){const float2 eyeO=SourceRect.xy+P/OutSz*SourceRect.zw;const float4 m=CurrentEye.Load(int4(int2(floor(eyeO)),Sizes.z,0));
   if(!(m.a==0&&all(m.rgb==0))){fillEye=CubicEye(eyeO,Sizes.z,.5);if(Flags.y==1)fillEye=Encode(fillEye);fillWeight=1;}}
  if(fillWeight>0)color=lerp(color,fillEye,fillWeight);
  // Debug overlay (D4N1 classes: 1 own body blue, 2 mirror magenta, 3 transparent/UI yellow, 0 world none).
  {const uint dbg=(OverlayInfo.z>>16)&7u;
   if(dbg!=0&&gpuControl&&Flags.z==2){
    const float2 de=p.xy/OutSz*float2(SourceRect.zw);const uint dd=max(Depth.x&255u,1u);
    const float dz=CurrentDepth.Load(int4(clamp(DepthCell(de,dd),int2(0,0),int2(Depth.yz)-1),0,0));
    float3 tint=0;float a=0;
    if(dbg==1u&&(OverlayInfo.z&0x80000u)!=0&&dz>.06){const uint c=asuint(dz)&7u;
     tint=c==1u?float3(0,.35,1):(c==2u?float3(1,0,1):(c==3u?float3(1,1,0):float3(0,0,0)));a=c==0u||c>3u?0:.45;}
    else if(dbg==2u){if(dz>500){tint=1;a=.5;}else if(dz>0){tint=lerp(float3(1,0,0),float3(0,0,1),saturate(log2(dz/.25)/log2(200.)));a=.5;}else{tint=0;a=.6;}}
    else if(dbg==3u){tint=float3(1,0,0);a=.6*fillWeight;}
    else if(dbg==4u&&q.z>1e-6){const float mv=length((q.xy/q.z/float2(Sizes.xy)-P/OutSz)*OutSz);
     // (2026-11-30, the user: "the motion view overlay is quite jarring") clear under 1 px, then a light tint that builds
     // with the distance: green 2 px, yellow 8, red 32 (alpha .12 to .35); nothing is darkened.
     const float t=saturate(log2(1+mv)/5);tint=t<.7?lerp(float3(0,1,0),float3(1,1,0),saturate((t-.32)/.38)):lerp(float3(1,1,0),float3(1,0,0),(t-.7)/.3);a=mv<1?0:lerp(.12,.35,t);}
    color=lerp(color,tint,a);}}
  // V7 coverage fill: where this eye pixel maps outside the source envelope (head turned past
  // the margin), show VRChat's native render of this frame, which surrounds the carrier
  // rectangle. A 4-source-pixel ramp hides the seam. Inside the carrier rectangle there is no
  // native pixel, so the clamped DLSS edge stays.
  if(gpuControl&&Flags.z==2&&Presentation[11]!=0){
   float2 s=q.xy/q.z;float edge=q.z>1e-6?min(min(s.x,s.y),min(float(Sizes.x)-s.x,float(Sizes.y)-s.y)):-1;float keep=saturate((edge-1)/4);
   float2 eye=SourceRect.xy+P/OutSz*SourceRect.zw;
   bool native=Carrier.z==0||any(eye<float2(Carrier.xy)-1)||any(eye>float2(Carrier.xy+Carrier.zw)+1);
   if(keep<1&&native){float3 n=CurrentEye.SampleLevel(ClampLinear,float3(eye/H[0].xy,Sizes.z),0).rgb;if(Flags.y==1)n=Encode(n);if(deferFill)ApplyFill(color,fill,n,1-keep,true);else color=lerp(n,color,keep);}
  }
  // Hidden-area fill (2026-11-11 headset report: black edges when turning sharply or walking backwards). VRChat's
  // hidden-area mask is black with alpha 0 at fixed eye pixels, and in native-eye mode the carrier rectangle is the
  // whole picture, so the coverage fill above never runs. A reprojected sample that lands in the reference's mask
  // or outside its picture showed that black (or a clamped edge) inside the visible eye. The mask is the same in
  // every frame of this eye, so the current eye's alpha at the source pixel says whether the sample is masked;
  // those pixels show VRChat's own picture of this frame at this eye pixel instead (the same fill as above).
  if(gpuControl&&Flags.z==2&&Carrier.z!=0&&q.z>1e-6){
   float2 s=q.xy/q.z,scale=float2(Carrier.zw)/float2(Sizes.xy);bool flipped=Presentation[10]!=0;
   float masked=0;
   [unroll]for(uint k=0;k<5;k++){
    float2 o=k==0?0:float2(k&1?2.5:-2.5,k&2?2.5:-2.5),t=s+o; // the centre and four diagonal neighbours: DLSS spreads the mask edge over a few pixels
    if(any(t<0)||any(t>=float2(Sizes.xy))){masked+=.2;continue;}
    float2 e=float2(Carrier.x+t.x*scale.x,flipped?Carrier.y+Carrier.w-t.y*scale.y:Carrier.y+t.y*scale.y);
    // (goal 2026-11-24, Block 6 alternateEyes 2, OverlayInfo.z bit 8: the reference is the other eye, whose mask is elsewhere;
    // its own DLSS input (ReferenceEye, black where masked when the mask is not sanitized) says where its picture is masked)
    if((OverlayInfo.z&8u)!=0){if(all(ReferenceEye.Load(int4(int2(t),0,0)).rgb==0))masked+=.2;continue;}
    float4 m=CurrentEye.Load(int4(int2(e),Sizes.z,0));if(m.a==0&&all(m.rgb==0))masked+=.2;
   }
   if(masked>0){float2 eye=SourceRect.xy+P/OutSz*SourceRect.zw;float3 n=CurrentEye.SampleLevel(ClampLinear,float3(eye/H[0].xy,Sizes.z),0).rgb;if(Flags.y==1)n=Encode(n);ApplyFill(color,fill,n,saturate(masked*2),deferFill);}
  }
  // UI passthrough: what VRChat drew over its picture (menus, nameplates) is shown from the eye texture at its own
  // eye position. (The eye pixel under a translucent menu already is the menu over the current world.)
  if(gpuControl&&Flags.z==2&&(OverlayInfo.x!=0||((OverlayInfo.z>>16)&7u)==5u)){
   float2 eye=SourceRect.xy+P/OutSz*SourceRect.zw;
   float m=OverlayMask.SampleLevel(ClampLinear,float3((eye-SourceRect.xy)/SourceRect.zw,0),0);
   if(OverlayInfo.x!=0&&m>0){float3 n=CurrentEye.SampleLevel(ClampLinear,float3(eye/H[0].xy,Sizes.z),0).rgb;if(Flags.y==1)n=Encode(n);ApplyFill(color,fill,n,saturate(m),deferFill);}
   if(((OverlayInfo.z>>16)&7u)==5u)ApplyFill(color,fill,float3(1,.5,0),.55*saturate(m*4),deferFill); // (debug overlay 5: the UI overlay mask)
  }
 }
 // (debug overlay, the frame-timing strip, Debug.y bit 0): 16 tiles above the centre, oldest left: green a new VRChat frame,
 // grey the same frame again, red a draw that came more than 1.5 display periods after this eye's previous one.
 if((Debug.y&1u)!=0){const int2 o=int2(id.xy)-int2(int(OutputRect.z)/2-16*9,int(OutputRect.w)*3/10);
  if(o.x>=-3&&o.y>=-3&&o.x<16*18+1&&o.y<19){float3 sc=float3(0,0,0);const int i=o.x/18;const int2 r=o-int2(i*18,0);
   if(o.x>=0&&o.y>=0&&i<16&&r.x<16&&o.y<16){const uint code=(Debug.x>>(2u*uint(15-i)))&3u;sc=code==1u?float3(0,.9,0):(code==2u?float3(.45,.45,.45):(code==3u?float3(1,0,0):float3(.1,.1,.1)));}
   color=sc;if(deferFill)fill=float4(sc,1);}}
 // (2026-12-01, Record: Debug.y bit 2, set only for the record warp) This eye pixel lies in VRChat's hidden-area mask (black,
 // alpha 0): the headset never shows it, but DLSS's input there is filled from the picture (sanitizeMask), so DLSS paints
 // smeared picture into it and the video showed streaks running into the black. The video shows it black, as the eye does.
 if((Debug.y&4u)!=0&&gpuControl){float2 eye=SourceRect.xy+P/OutSz*SourceRect.zw;float4 m=CurrentEye.Load(int4(int2(clamp(eye,0,H[0].xy-1)),Sizes.z,0));
  if(m.a==0&&all(m.rgb==0)){color=0;if(deferFill)fill=float4(0,0,0,1);}}
 if(deferFill){
  Output[uint3(id.xy,0)]=float4(saturate(color),1);
  FillOutput[uint3(id.xy,0)]=fill;
 }else Output[uint3(OutputRect.xy+id.xy,Sizes.w)]=float4(saturate(color),1);
}

[numthreads(8,8,1)]
void warp(uint3 id:SV_DispatchThreadID){WarpPixel(id,false);}

[numthreads(8,8,1)]
void warpAdvanced(uint3 id:SV_DispatchThreadID){WarpPixel(id,true);}

float3 WarpAt(int2 p){
 return Input.Load(int4(clamp(p,0,int2(OutputRect.zw)-1),0,0)).rgb;
}

[numthreads(8,8,1)]
void sharpenWarp(uint3 id:SV_DispatchThreadID){
 if(any(id.xy>=OutputRect.zw))return;
 if(Flags.w!=0&&Presentation[26]!=0)return;
 float4 fill=WarpFill.Load(int4(id.xy,0,0));
 int2 p=int2(id.xy);
 float3 c=fill.rgb;
 if(fill.a<1){
  float3 sharp=Rcas(WarpAt(p),WarpAt(p+int2(0,-1)),WarpAt(p+int2(-1,0)),
                    WarpAt(p+int2(1,0)),WarpAt(p+int2(0,1)),OverlayInfo.w*.01);
  c+=sharp*(1-fill.a);
 }
 Output[uint3(OutputRect.xy+id.xy,Sizes.w)]=float4(saturate(c),1);
}
