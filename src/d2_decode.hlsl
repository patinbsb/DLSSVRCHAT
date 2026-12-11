// DLSSFLOW4 native carrier (D4N1), GPU extraction, repair, and full-res foveated depth expansion.
// CPU reference: src/carrier_native.h. Unity encoder: unity/CarrierD4N1.shader.
//
// Report layout (256 uints = 1 KiB; contacts removed):
//   [1] 1, [3] eye, [4] EW, [5] EH + 128, [7] 128, [8] EW, [9] EH, [10] 0, [18] 0, [16] [17] eye size,
//   [19] 1 (decoded depth step = full-res EW x EH), [27] 320 (meta bytes), [28] 2 (RS codewords),
//   [34] EW, [35] EH (decoded depth grid), [38] 1, [39] 1, [64..127] derived source KDC1, [128..191] eye KDC1,
//   [192] transport code (0 ok, 1 no bootstrap, 2 conflicting copies, 3 geometry, 4 damaged, 5 packet contract),
//   [193] corrected bytes, [195] rows flipped, [196] failed codewords, [197] nonzero padding, [198] header mismatch,
//   [200] present reason, [202] color changed, [203] failed meta codewords, [204] meta ok image damaged,
//   [206] 7 (decoded), [207] filled edge, [208..211] overlay & mask counts, [212..227] bootstrap header,
//   [228] warp skipped, [229] decode skipped, [230] valid depth pixels, [231] far depth (>500m),
//   [232] carrier version (1 = D4N1 v1), [233] first depth symbol (1020),
//   [234..237] per-class pixel counts (0 world, 1 own body, 2 mirror, 3 transparent/UI),
//   [238..242] D4X1 RS-protected extension (238 present 0/1, 239 avatarScale, 240 nearClip, 241 farClip, 242 stencilRef),
//   [243] active 1x1 fovea edge blocks, [244] damaged blocks, [245] repaired blocks, [246] class+mode copy recovered,
//   [248..255] D4N1 block geometry: ow, oh, fx0, fy0, fx1, fy1, nFovea, S.

cbuffer DecodeConfig:register(b0){
 uint Width,Height,Slice,AllowMono;
 uint SourceWidth,SourceHeight,BandCapacity,Overlay;
 uint OriginX,OriginY,DepthFlip,SanitizeMask;
 uint SkipAllowed,Generation,FarPlane,DepthQuant;
};
#define EraseFill ((AllowMono&4u)==0u)

Texture2DArray<float4> Eye:register(t0);
StructuredBuffer<uint> Field:register(t1);       // exp[512], log[256], then eye pixel of every band symbol
StructuredBuffer<uint> Previous:register(t2);
Texture2DArray<float4> CompareColor:register(t3);
Texture2DArray<float>  OverlayMask:register(t4);
Texture2DArray<float>  AnomalyIn:register(t5);

RWStructuredBuffer<uint> Bytes:register(u0);     // metadata bytes (correct/validate) OR Blocks[2*S] (reconstruct..expanddepth)
RWStructuredBuffer<uint> Report:register(u1);
RWTexture2DArray<unorm float4> Color:register(u2);
RWStructuredBuffer<uint> Presentation:register(u3);
RWByteAddressBuffer Arguments:register(u4);      // [0..2] correct, [4..6] 2D pixel passes, [8..10] 1D block passes
RWStructuredBuffer<uint> Pair:register(u5);
RWTexture2DArray<float> Depth:register(u6);      // full-res EW x EH linear eye depth (metres), 2-bit class in 3 LSBs
RWTexture2DArray<unorm float> Flags:register(u7);

groupshared uint fieldExp[512],fieldLog[256];
uint rsPow(uint n){return fieldExp[n%255];}
uint rsMul(uint a,uint b){return a&&b?fieldExp[fieldLog[a]+fieldLog[b]]:0;}
uint rsDiv(uint a,uint b){return a&&b?fieldExp[fieldLog[a]+255-fieldLog[b]]:0;}
#define RS_OUT inout
#define RS_GROUP
groupshared uint bytes[255],erased[255],syndrome[16],systemRows[272],recovery,partialSyndromes[256],erasureTotal;
groupshared uint eraseLocator[17],modified[16],locator[17],previous[17],saved[17],combined[17],positions[16],roots[16];
#define RS_LOOP [loop]
#include "rs_shared.h"

#define N_MAGIC  0x314E3444u
#define N_BOOT   128u
#define N_WORDS  2u
#define N_BYTES  320u
#define N_EXT_BYTES 352u
#define N_EXT_MAGIC 0x31583444u
#define N_DEPTH  1020u
#define N_HEADER 212u
#define N_REPORT 256u

uint Capacity(){return BandCapacity;}
uint Anchor(uint copy){return ((Capacity()*copy/3)/2)*2;}
uint Physical(uint n){[unroll]for(uint c=0;c<3;c++)if(n>=Anchor(c))n+=N_BOOT;return n;}
uint Alpha(uint n,uint flip){
 uint pixel=Field[768+n],y=pixel/Width;if(flip)y=Height-1-y;
 return uint(round(saturate(Eye.Load(int4(pixel%Width,y,Slice,0)).a)*255));
}
uint HashWords(uint values[64]){uint h=2166136261;[loop]for(uint k=0;k<63;k++)h=(h^values[k])*16777619;return h;}
uint HashHeader(uint values[16]){uint h=2166136261;[loop]for(uint k=0;k<15;k++)h=(h^values[k])*16777619;return h;}

float DepthFromCode13(uint code){return code!=0u?.05*exp2(float(code-1u)/8190.*log2(20000.)):0;}
float DepthFromCode9(uint code){return code!=0u?.05*exp2(float(code-1u)/510.*log2(20000.)):0;}
uint DepthCode13(float z){
 if(!(z>0)||!isfinite(z))return 0;
 z=clamp(z,.05,1000.);
 return min(uint(round(log2(z/.05)/log2(20000.)*8190.))+1u,8191u);
}
uint BlockClass(uint v){return (v&0x8000u)!=0u?((v>>9)&3u):((v>>13)&3u);}
uint BlockMode(uint v){return (v>>15)&1u;}
uint CopyNibbleD4(uint a){
 if(abs(int(a%16)-8)>2)return 0;
 const uint n=a>>4,c3=n&7u;
 const uint p=(1u^c3^(c3>>1)^(c3>>2))&1u;
 return (n>>3)==p?8u|c3:0u;
}
uint OuterBlockIndex(uint ox,uint oy,uint ow,uint fx0,uint fy0,uint fx1,uint fy1,uint nFovea){
 const uint nTop=fy0*ow;
 const uint nLeft=(fy1-fy0)*fx0;
 const uint nRight=(fy1-fy0)*(ow-fx1);
 if(oy<fy0)return nFovea+oy*ow+ox;
 if(oy<fy1){
  if(ox<fx0)return nFovea+nTop+(oy-fy0)*fx0+ox;
  return nFovea+nTop+nLeft+(oy-fy0)*(ow-fx1)+(ox-fx1);
 }
 return nFovea+nTop+nLeft+nRight+(oy-fy1)*ow+ox;
}

groupshared uint bootWords[6][16],bootAmbiguous[6];
[numthreads(128,1,1)]void bootstrap(uint3 id:SV_DispatchThreadID,uint lane:SV_GroupIndex){
 if(lane<16){[unroll]for(uint k=0;k<6;k++)bootWords[k][lane]=0;}
 if(lane<6)bootAmbiguous[lane]=0;
 GroupMemoryBarrierWithGroupSync();
 [unroll]for(uint k=0;k<6;k++){
  uint a=Alpha(Anchor(k%3)+lane,k/3);
  if(a%16==0)InterlockedOr(bootAmbiguous[k],1);
  InterlockedOr(bootWords[k][lane/8],(a>>4)<<((lane%8)*4));
 }
 GroupMemoryBarrierWithGroupSync();
 if(lane!=0)return;
 Arguments.Store3(0,uint3(0,1,1));
 Arguments.Store3(16,uint3((Width+7)/8,(Height+7)/8,1));
 Arguments.Store3(32,uint3(0,1,1));
 [loop]for(uint k=0;k<N_REPORT;k++)Report[k]=0;
 bool have=false;uint orientation=0;uint h[16];[unroll]for(uint k=0;k<16;k++)h[k]=0;
 [loop]for(uint flip=0;flip<2;flip++)[loop]for(uint copy=0;copy<3;copy++){
  uint c=flip*3+copy;uint candidate[16];[unroll]for(uint k=0;k<16;k++)candidate[k]=bootWords[c][k];
  if(bootAmbiguous[c]!=0||candidate[0]!=N_MAGIC||candidate[1]!=1u||HashHeader(candidate)!=candidate[15])continue;
  if(have){[unroll]for(uint k=0;k<16;k++)if(h[k]!=candidate[k]){Report[192]=2;return;}if(orientation!=flip){Report[192]=2;return;}}
  [unroll]for(uint k=0;k<16;k++)h[k]=candidate[k];have=true;orientation=flip;
 }
 if(!have){
  [loop]for(uint c=0;c<6;c++)if(bootAmbiguous[c]==0&&bootWords[c][0]==0x314E3344u){Report[192]=6;return;}
  Report[192]=1;return;
 }
 [unroll]for(uint k=0;k<16;k++)Report[N_HEADER+k]=h[k];
 Report[195]=orientation;
 Report[16]=h[3];Report[17]=h[4];
 uint ew=h[3],eh=h[4],cap=Capacity();
 bool fits=h[2]<=1&&ew==Width&&eh==Height&&ew>=256&&eh>=64&&h[5]==cap&&h[9]<=1&&cap>=3*N_BOOT+N_DEPTH+5u;
 [unroll]for(uint k=12;k<15;k++)fits=fits&&h[k]==0;
 uint ow=(ew+3)/4,oh=(eh+3)/4,maxBlocks=fits?(cap-3*N_BOOT-N_DEPTH)/5u:0u;
 uint fx0=0,fy0=0,fx1=0,fy1=0,nFovea=0,S=0;bool geomOk=false;
 static const uint margins[5]={225u,250u,300u,350u,500u};
 [unroll]for(uint mi=0;mi<5;mi++){
  if(fits&&!geomOk){
   uint m=margins[mi];
   uint x0=(ow*m)/1000u,x1=ow-x0;if(x1<=x0){x0=0;x1=0;}
   uint y0=(oh*m)/1000u,y1=oh-y0;if(y1<=y0){y0=0;y1=0;}
   uint nf=4u*(x1-x0)*(y1-y0);
   uint no=ow*oh-(x1-x0)*(y1-y0);
   if(nf+no<=maxBlocks){fx0=x0;fy0=y0;fx1=x1;fy1=y1;nFovea=nf;S=nf+no;geomOk=true;}
  }
 }
 if(!geomOk||h[6]!=ow||h[7]!=oh||(h[8]&0xffffu)!=fx0||(h[8]>>16)!=fy0||(h[10]&0xffffu)!=fx1||(h[10]>>16)!=fy1||h[11]!=S){Report[192]=3;return;}
 Report[1]=1;Report[3]=h[2];Report[4]=ew;Report[5]=eh+128;Report[7]=128;Report[8]=ew;Report[9]=eh;Report[10]=0;Report[18]=0;
 Report[19]=1;Report[27]=N_BYTES;Report[28]=N_WORDS;Report[34]=ew;Report[35]=eh;Report[38]=1;Report[39]=1;Report[206]=7;
 Report[232]=1;Report[233]=N_DEPTH;
 Report[248]=ow;Report[249]=oh;Report[250]=fx0;Report[251]=fy0;Report[252]=fx1;Report[253]=fy1;Report[254]=nFovea;Report[255]=S;
 Arguments.Store3(0,uint3(N_WORDS,1,1));
 Arguments.Store3(32,uint3((S+63u)/64u,1,1));
}

[numthreads(256,1,1)]void correct(uint3 group:SV_GroupID,uint3 lane:SV_GroupThreadID){
 fieldExp[lane.x]=Field[lane.x];fieldExp[lane.x+256]=Field[lane.x+256];fieldLog[lane.x]=Field[512+lane.x];
 const uint words=N_WORDS;uint word=min(group.x,words-1);
 [loop]for(uint k=lane.x;k<255;k+=256){
  uint n=(k*words+word)*2;
  uint a=Alpha(Physical(n),Report[195]),b=Alpha(Physical(n+1),Report[195]);
  bytes[k]=(a>>4)|((b>>4)<<4);erased[k]=(a%16==0||b%16==0)?1:0;
 }
 GroupMemoryBarrierWithGroupSync();
 uint root=lane.x/16,part=lane.x%16,value=0,eraseCount=0,exponent=((254u-part)*root)%255u;
 [loop]for(uint k=part;k<255;k+=16){
  uint b=bytes[k];value^=b?fieldExp[fieldLog[b]+exponent]:0;
  if(root==0)eraseCount+=erased[k];
  exponent+=255u-root*16u;if(exponent>=255u)exponent-=255u;
 }
 partialSyndromes[lane.x]=value|(eraseCount<<8);GroupMemoryBarrierWithGroupSync();
 [unroll]for(uint stride=8;stride>0;stride/=2){
  if(part<stride){uint a=partialSyndromes[lane.x],b=partialSyndromes[lane.x+stride];partialSyndromes[lane.x]=((a^b)&255u)|(((a>>8)+(b>>8))<<8);}
  GroupMemoryBarrierWithGroupSync();
 }
 if(part==0)syndrome[root]=partialSyndromes[lane.x]&255u;if(lane.x==0)erasureTotal=partialSyndromes[0]>>8;
 GroupMemoryBarrierWithGroupSync();
 if(lane.x==0){recovery=rsDecode();if(recovery==0xffffffff){InterlockedAdd(Report[196],1);InterlockedAdd(Report[203],1);}else InterlockedAdd(Report[193],recovery);}
 GroupMemoryBarrierWithGroupSync();
 if(recovery==0xffffffff||group.x>=words||Report[192]!=0)return;
 [loop]for(uint k=lane.x;k<239;k+=256){uint n=word*239+k;Bytes[n]=bytes[k];if(n>=N_EXT_BYTES&&bytes[k]!=0)InterlockedAdd(Report[197],1);}
}

uint Word(uint n){uint v=0;[unroll]for(uint b=0;b<4;b++)v|=Bytes[n*4+b]<<(b*8);return v;}
[numthreads(64,1,1)]void validate(uint3 id:SV_DispatchThreadID){
 if(Report[192]!=0||Report[203]!=0)return;
 uint block=id.x;
 if(block<16){if(Word(block)!=Report[N_HEADER+block])InterlockedAdd(Report[198],1);}
 else if(block<80)Report[128+block-16]=Word(block);
}

[numthreads(1,1,1)]void finalize(uint3 id:SV_DispatchThreadID){
 if(Report[192]!=0)return;
 if(Report[203]!=0||Report[198]!=0){Report[192]=4;return;}
 uint words[64];[loop]for(uint n=0;n<64;n++)words[n]=Report[128+n];
 if(words[0]!=0x3143444b||words[1]!=1||words[2]!=256||words[3]>2||words[4]>1||words[5]!=0||words[6]!=64||words[7]!=32||words[58]>1||words[61]!=0||words[62]!=0||HashWords(words)!=words[63]||((words[3]==2)!=(words[4]==0))){Report[192]=5;return;}
 [loop]for(uint n=8;n<58;n++)if(!isfinite(asfloat(words[n]))){Report[192]=5;return;}
 if(abs(abs(asfloat(words[44]))-1)>.001){Report[192]=5;return;}
 if((AllowMono&1u)==0&&(words[3]!=Report[3]||words[4]!=1)){Report[192]=5;return;}
 words[3]=2;words[4]=0;words[48]=asuint(float(Report[4]));words[49]=asuint(float(Report[5]));words[59]=(Report[N_HEADER+9]&1)!=0?asuint(float(Report[4])):0;words[63]=HashWords(words);
 [loop]for(uint n=0;n<64;n++)Report[64+n]=words[n];
 uint ext[8];bool extZero=true;[unroll]for(uint ek=0;ek<8;ek++){ext[ek]=Word(80u+ek);if(ext[ek]!=0u)extZero=false;}
 if(!extZero){
  uint eh=2166136261u;[unroll]for(uint ek=0;ek<7;ek++)eh=(eh^ext[ek])*16777619u;
  if(ext[0]!=N_EXT_MAGIC||ext[5]!=0u||ext[6]!=0u||eh!=ext[7]||!isfinite(asfloat(ext[1]))||!isfinite(asfloat(ext[2]))||!isfinite(asfloat(ext[3]))){Report[192]=4;Report[204]=1;}
  else{Report[238]=1u;Report[239]=ext[1];Report[240]=ext[2];Report[241]=ext[3];Report[242]=ext[4];}
 }
 if(Report[196]!=0||Report[197]!=0){Report[192]=4;Report[204]=1;}
 if(SkipAllowed!=0){
  float now=asfloat(Report[181]),newest=asfloat(Presentation[27]);bool known=Presentation[28]==Generation+1;
  if(known&&now<newest&&now>newest-.25){Report[229]=1;Arguments.Store3(16,uint3(0,0,0));Arguments.Store3(32,uint3(0,0,0));}
 }
}

uint Nibble(uint logical,uint flip,inout bool erased,inout bool damaged){
 uint a=Alpha(Physical(logical),flip);
 erased=erased||(a%16)==0;
 damaged=damaged||abs(int(a%16)-8)>2;
 return a>>4;
}
bool MaskedEyePixel(float4 eye){return eye.a==0&&all(eye.rgb==0);}
float4 NativePixel(int2 pixel,int2 size){
 int2 at=clamp(pixel,0,size-1);
 if(Report[195])at.y=int(Height)-1-at.y;
 return Eye.Load(int4(at,Slice,0));
}
float3 ExtendEyeColour(int2 pixel,int2 size){
 float2 toCentre=float2(size)*.5-float2(pixel);
 const int radius=4;
 int2 inward=int2(round(toCentre*rsqrt(max(dot(toCentre,toCentre),1))*radius));
 if(MaskedEyePixel(NativePixel(pixel+inward,size)))return 0;
 float3 colour=0;int best=radius*radius+1;
 [loop]for(int dy=-radius;dy<=radius;++dy){
  [loop]for(int dx=-radius;dx<=radius;++dx){
   const int distance=dx*dx+dy*dy;
   if(distance>=best)continue;
   const float4 candidate=NativePixel(pixel+int2(dx,dy),size);
   if(!MaskedEyePixel(candidate)){best=distance;colour=candidate.rgb;}
  }
 }
 return colour;
}

groupshared uint colorChanged,deadPixels,depthBody,depthFar,classCount[4];
// u0 is bound to o.blocks (Blocks[2*S]) for reconstruct, depthmask, erasefill, erasefinal, expanddepth.
[numthreads(8,8,1)]void reconstruct(uint3 id:SV_DispatchThreadID,uint lane:SV_GroupIndex){
 if(lane==0){colorChanged=0;deadPixels=0;}
 GroupMemoryBarrierWithGroupSync();
 if(id.x<Width&&id.y<Height){
  bool anomalous=false;
  if(Overlay!=0&&Report[206]==7&&(Report[192]==0||Report[192]==4)){
   float4 e=Eye.Load(int4(id.xy,Slice,0));uint a=uint(round(saturate(e.a)*255));
   bool dead=a==0&&all(e.rgb==0);anomalous=a%16!=8&&!dead;
   if(dead)InterlockedAdd(deadPixels,1);
  }
  Flags[uint3(id.xy,0)]=anomalous?1:0;
 }
 if(Report[192]==0){
  uint cw=Report[8],ch=Report[9];
  if(id.x<cw&&id.y<ch){
   uint row=id.y;if(Report[195])row=Height-1-row;float4 e=Eye.Load(int4(id.x,row,Slice,0));
   float3 picture=e.rgb;
   const bool deadMask=!SanitizeMask&&MaskedEyePixel(e);
   [branch]if(SanitizeMask&&MaskedEyePixel(e))picture=ExtendEyeColour(int2(id.xy),int2(cw,ch));
   uint3 rgb=(uint3)round(saturate(picture)*255);
   Color[uint3(id.xy,0)]=float4(rgb,deadMask?0u:255u)/255.0;
   bool changed=SourceWidth!=cw||SourceHeight!=ch;
   if(!changed){uint3 prior=(uint3)round(saturate(CompareColor.Load(int4(id.xy,0,0)).rgb)*255);changed=any(prior!=rgb);}
   if(changed)InterlockedOr(colorChanged,1);
   // Decode D4N1 block i = id.y * cw + id.x (S < cw * ch always).
   const uint S=Report[255],bi=id.y*cw+id.x;
   if(bi<S){
    uint base=N_DEPTH+bi*4u,value=0;bool isErased=false,damaged=false;
    [unroll]for(uint j=0;j<4;j++)value|=Nibble(base+j,Report[195],isErased,damaged)<<(j*4);
    uint cp=CopyNibbleD4(Alpha(Physical(N_DEPTH+S*4u+bi),Report[195]));
    uint p3=BlockClass(value)|(BlockMode(value)<<2);
    if(EraseFill&&!damaged&&!isErased&&cp>=8u&&(cp&7u)!=p3)damaged=true;
    bool bad=isErased||(damaged&&EraseFill);
    if(bad&&EraseFill){
     Bytes[bi]=0x10000u|(cp<<20);
     InterlockedAdd(Report[244],1);
     if(cp>=8u)InterlockedAdd(Report[246],1);
    }else if(isErased){
     Bytes[bi]=0u;
    }else{
     Bytes[bi]=value;
     if(BlockMode(value)!=0u)InterlockedAdd(Report[243],1);
    }
   }
  }
 }
 GroupMemoryBarrierWithGroupSync();
 if(lane==0&&colorChanged)InterlockedOr(Report[202],1);
 if(lane==0&&deadPixels)InterlockedAdd(Report[211],deadPixels);
}

groupshared uint around[24][24],tileCount[9],maskedCount;
[numthreads(8,8,1)]void overlay(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint3 local:SV_GroupThreadID,uint lane:SV_GroupIndex){
 if(lane<9)tileCount[lane]=0;if(lane==0)maskedCount=0;
 GroupMemoryBarrierWithGroupSync();
 [unroll]for(uint k=0;k<9;k++){
  uint2 at=uint2(k%3,k/3)*8+local.xy;int2 p=int2(group.xy*8)+int2(at)-8;uint v=0;
  if(p.x>=0&&p.y>=0&&p.x<int(Width)&&p.y<int(Height))v=AnomalyIn.Load(int4(p,0,0))>.5?1:0;
  around[at.y][at.x]=v;if(v)InterlockedAdd(tileCount[k],1);
 }
 GroupMemoryBarrierWithGroupSync();
 bool near=false;[unroll]for(uint t=0;t<9;t++)near=near||tileCount[t]>=8;
 uint2 c=local.xy+8;uint votes=0;[unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++)votes+=around[c.y+dy][c.x+dx];
 bool masked=near&&(around[c.y][c.x]!=0||votes>=3);
 // Close interior holes (e.g. Personal Mirror MirrorAlpha=248 where 248%16==8) without dilating outer silhouettes:
 // fill only when enclosed by anomalous pixels on at least 3 of 4 cardinal directions within 6 px in around[24][24].
 if(near&&!masked){
  bool hasL=false,hasR=false,hasU=false,hasD=false;
  [unroll]for(uint d=1;d<=6;d++){
   hasL=hasL||(around[c.y][c.x-d]!=0);hasR=hasR||(around[c.y][c.x+d]!=0);
   hasU=hasU||(around[c.y-d][c.x]!=0);hasD=hasD||(around[c.y+d][c.x]!=0);
  }
  const uint sides=(hasL?1u:0u)+(hasR?1u:0u)+(hasU?1u:0u)+(hasD?1u:0u);
  if(sides>=3u)masked=true;
 }
 if(id.x<Width&&id.y<Height){Flags[uint3(id.xy,0)]=masked?1:0;if(masked)InterlockedAdd(maskedCount,1);}
 GroupMemoryBarrierWithGroupSync();
 if(lane==0){if(tileCount[4]>=8)InterlockedAdd(Report[208],1);if(maskedCount)InterlockedAdd(Report[209],maskedCount);}
}

// Marks blocks whose symbols lie under OverlayMask as damaged (keeping clean copy nibbles).
[numthreads(64,1,1)]void depthmask(uint3 id:SV_DispatchThreadID){
 const uint S=Report[255],bi=id.x;
 if(Report[192]!=0||Report[206]!=7||Report[209]==0||bi>=S)return;
 uint base=N_DEPTH+bi*4u;bool covered=false;
 [unroll]for(uint j=0;j<4;j++){
  uint pixel=Field[768+Physical(base+j)],y=pixel/Width;if(Report[195])y=Height-1-y;
  covered=covered||OverlayMask.Load(int4(pixel%Width,y,0,0))>.5;
 }
 if(covered){
  InterlockedAdd(Report[210],1);
  if(EraseFill){
   if((Bytes[bi]&0x10000u)==0u){
    uint c=Physical(N_DEPTH+S*4u+bi),pixel=Field[768+c],y=pixel/Width;if(Report[195])y=Height-1-y;
    uint cp=OverlayMask.Load(int4(pixel%Width,y,0,0))>.5?0u:CopyNibbleD4(Alpha(c,Report[195]));
    Bytes[bi]=0x10000u|(cp<<20);
    InterlockedAdd(Report[244],1);if(cp>=8u)InterlockedAdd(Report[246],1);
   }
  }else Bytes[bi]=0u;
 }
}

// Repairs damaged blocks from valid neighbours in the same stream, writing results to Bytes[S + bi] (zero thread-order races).
[numthreads(64,1,1)]void erasefill(uint3 id:SV_DispatchThreadID){
 const uint S=Report[255],bi=id.x;
 if(Report[192]!=0||Report[244]==0||bi>=S)return;
 const uint cur=Bytes[bi];
 if((cur&0x10000u)==0u){Bytes[S+bi]=cur;return;}
 const uint ow=Report[248],oh=Report[249],fx0=Report[250],fy0=Report[251],fx1=Report[252],fy1=Report[253],nFovea=Report[254];
 const uint fw=2u*(fx1-fx0),fh=2u*(fy1-fy0);
 const bool isFov=bi<nFovea;
 int cx=0,cy=0;
 if(isFov){cx=int(bi%fw);cy=int(bi/fw);}
 else{
  uint k=bi-nFovea,nTop=fy0*ow,nLeft=(fy1-fy0)*fx0,nRight=(fy1-fy0)*(ow-fx1);
  if(k<nTop){cx=int(k%ow);cy=int(k/ow);}
  else if(k<nTop+nLeft){uint t=k-nTop;cx=int(t%fx0);cy=int(fy0+t/fx0);}
  else if(k<nTop+nLeft+nRight){uint t=k-nTop-nLeft;cx=int(fx1+t%(ow-fx1));cy=int(fy0+t/(ow-fx1));}
  else{uint t=k-nTop-nLeft-nRight;cx=int(t%ow);cy=int(fy1+t/ow);}
 }
 const uint kp=(cur>>20)&15u;
 const bool haveClass=kp>=8u;const uint wantCls=kp&3u;
 uint outV=haveClass?((wantCls&3u)<<13):0u;bool found=false;
 [loop]for(uint stage=0;stage<2&&!found;stage++){
  if(stage==0&&!haveClass)continue;
  const bool matchCls=(stage==0);
  const int maxR=matchCls?4:2;
  [loop]for(int r=1;r<=maxR&&!found;r++){
   const int dx4[4]={0,0,-r,r},dy4[4]={-r,r,0,0};
   [unroll]for(uint d=0;d<4;d++){
    if(found)continue;
    int nx=cx+dx4[d],ny=cy+dy4[d];
    uint ni=S;
    if(isFov){if(nx>=0&&nx<int(fw)&&ny>=0&&ny<int(fh))ni=uint(ny)*fw+uint(nx);}
    else{if(nx>=0&&nx<int(ow)&&ny>=0&&ny<int(oh)&&!(uint(nx)>=fx0&&uint(nx)<fx1&&uint(ny)>=fy0&&uint(ny)<fy1))ni=OuterBlockIndex(uint(nx),uint(ny),ow,fx0,fy0,fx1,fy1,nFovea);}
    if(ni>=S)continue;
    uint nv=Bytes[ni];
    if((nv&0x10000u)!=0u)continue;
    if(matchCls&&BlockClass(nv)!=wantCls)continue;
    float nz=(nv&0x8000u)!=0u?DepthFromCode9(nv&0x1ffu):DepthFromCode13(nv&0x1fffu);
    if(nz>0){
     uint cls=haveClass?wantCls:BlockClass(nv);
     outV=(DepthCode13(nz)&0x1fffu)|((cls&3u)<<13);
     found=true;
    }
   }
  }
 }
 if(found)InterlockedAdd(Report[245],1);
 Bytes[S+bi]=outV;
}

[numthreads(64,1,1)]void erasefinal(uint3 id:SV_DispatchThreadID){
 const uint S=Report[255],bi=id.x;
 if(Report[192]!=0||Report[244]==0||bi>=S)return;
 Bytes[bi]=Bytes[S+bi];
}

// Expands the foveated D4N1 block grid (2x2 fovea + 1x1 edge bitmasks, 4x4 periphery) into full-res EW x EH Depth.
[numthreads(8,8,1)]void expanddepth(uint3 id:SV_DispatchThreadID,uint lane:SV_GroupIndex){
 if(lane==0){depthBody=0;depthFar=0;}
 if(lane<4)classCount[lane]=0;
 GroupMemoryBarrierWithGroupSync();
 if(Report[192]==0&&id.x<Report[8]&&id.y<Report[9]){
  const uint cw=Report[8],ch=Report[9];
  const uint ow=Report[248],oh=Report[249],fx0=Report[250],fy0=Report[251],fx1=Report[252],fy1=Report[253],nFovea=Report[254];
  const uint fw=2u*(fx1-fx0),fh=2u*(fy1-fy0);
  const uint ox=id.x/4u,oy=id.y/4u;
  float z=0;uint cls=0;
  if(ox>=fx0&&ox<fx1&&oy>=fy0&&oy<fy1){
   const uint fx=(id.x-fx0*4u)/2u,fy=(id.y-fy0*4u)/2u;
   const uint v=Bytes[fy*fw+fx];
   if((v&0x8000u)!=0u){
    const uint fgCls=(v>>9)&3u;
    // Scan 3x3 smooth fovea neighbours once: used both for mirror-crack healing and background fill.
    float bestZ=0,mirZ=0;uint bestCls=0,mirNbr=0,nonMirSmooth=0;
    [unroll]for(int dy=-1;dy<=1;dy++)[unroll]for(int dx=-1;dx<=1;dx++){
     if(dx==0&&dy==0)continue;
     int nfx=int(fx)+dx,nfy=int(fy)+dy;
     if(nfx<0||nfx>=int(fw)||nfy<0||nfy>=int(fh))continue;
     uint nv=Bytes[uint(nfy)*fw+uint(nfx)];
     if((nv&0x8000u)!=0u)continue;
     float nz=DepthFromCode13(nv&0x1fffu);uint nc=(nv>>13)&3u;
     if(nz>0){
      if(nc==2u){mirNbr++;if(nz>mirZ)mirZ=nz;}else nonMirSmooth++;
      bool curDiff=(nc!=fgCls),bestDiff=(bestZ>0&&bestCls!=fgCls);
      if(bestZ<=0||(curDiff&&!bestDiff)||(curDiff==bestDiff&&nz>bestZ)){bestZ=nz;bestCls=nc;}
     }
    }
    // Mirror-grid crack healing: bilinear filtering on VRChat's mirror RT can blend alpha=8/255 with 0/255 -> 4/255 (world),
    // promoting 0.7m glass depth over reflected depth inside a 2x2 block. Only glass/UI (fgCls 0 or 3) edge blocks
    // surrounded solely by smooth mirror neighbours (>=2 mirror, 0 non-mirror) are healed; genuine fgCls==2 reflected
    // foreground silhouettes keep their 1x1 edge mask.
    if((fgCls==0u||fgCls==3u)&&mirNbr>=2u&&nonMirSmooth==0u&&mirZ>0){
     z=mirZ;cls=2u;
    }else{
     const uint bit=(id.x&1u)|((id.y&1u)<<1);
     const uint mask4=(v>>11)&15u;
     if(((mask4>>bit)&1u)!=0u){
      z=DepthFromCode9(v&0x1ffu);cls=fgCls;
     }else{
      if(bestZ<=0){bestZ=DepthFromCode9(v&0x1ffu);bestCls=fgCls;}
      z=bestZ;cls=bestCls;
     }
    }
   }else{
    z=DepthFromCode13(v&0x1fffu);cls=(v>>13)&3u;
   }
  }else{
   const uint v=Bytes[OuterBlockIndex(ox,oy,ow,fx0,fy0,fx1,fy1,nFovea)];
   z=DepthFromCode13(v&0x1fffu);cls=(v>>13)&3u;
  }
  if(DepthQuant>0&&z>0&&isfinite(z)){
   const float lo=log2(.05),hi=log2(1000.),steps=float((1u<<DepthQuant)-1u);
   z=exp2(lo+round((log2(clamp(z,.05,1000.))-lo)/(hi-lo)*steps)/steps*(hi-lo));
  }
  const uint row=DepthFlip!=0?ch-1u-id.y:id.y;
  bool masked=false;
  if(SanitizeMask)masked=z<asfloat(Report[173])*.5||MaskedEyePixel(NativePixel(int2(id.x,row),int2(cw,ch)));
  const float stored=masked||!(z>0)||!isfinite(z)?0:z;
  if(stored>0)InterlockedAdd(classCount[cls&3u],1);
  if(stored>=.01){InterlockedAdd(depthBody,1);if(stored>500)InterlockedAdd(depthFar,1);}
  float outZ=stored>500&&asfloat(FarPlane)>0?asfloat(FarPlane):stored;
  if(outZ>0)outZ=asfloat((asuint(outZ)&~7u)|(cls&3u));
  Depth[uint3(id.x,row,0)]=outZ;
 }
 GroupMemoryBarrierWithGroupSync();
 if(lane==0&&depthBody){InterlockedAdd(Report[230],depthBody);if(depthFar)InterlockedAdd(Report[231],depthFar);}
 if(lane<4&&classCount[lane])InterlockedAdd(Report[234+lane],classCount[lane]);
}

float3x3 Inverse3(float3x3 m){float3 a=cross(m[1],m[2]),b=cross(m[2],m[0]),c=cross(m[0],m[1]);return transpose(float3x3(a,b,c))/dot(m[0],a);}
[numthreads(1,1,1)]void present(uint3 id:SV_DispatchThreadID){
 Presentation[0]=0;Presentation[11]=0;Presentation[25]=0;Report[200]=1;Report[201]=1;Report[207]=0;
 bool held=Report[192]==4&&Report[204]==1,verified=Report[192]==0||held;Report[205]=held?1:0;
 uint reason=1;float3x3 h=0;float3 parallax=0;
 bool fresh=Previous[70]<=Previous[77]||(Previous[82]!=0&&Previous[70]<=Previous[82]&&Report[181]==Previous[81]);
 if(verified&&fresh&&Previous[71]!=0&&Previous[72]==Report[3]){
  float3 origin=float3(asfloat(Previous[40]),asfloat(Previous[41]),asfloat(Previous[42]));
  float3 destination=float3(asfloat(Report[168]),asfloat(Report[169]),asfloat(Report[170]));
  if(length(origin-destination)>asfloat(Previous[80]))reason=2;
  else {
   float3x3 fromRotation,toRotation;
   [unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++){fromRotation[r][c]=asfloat(Report[136+r*4+c]);toRotation[r][c]=asfloat(Previous[8+r*4+c]);}
   float sw=Previous[64],sh=Previous[65],crop=Previous[66],ow=Previous[68],oh=Previous[69];
   float sf=asfloat(Previous[44]),df=asfloat(Report[172]);
   float3x3 sourceProjection=float3x3(asfloat(Previous[24]),asfloat(Previous[25]),asfloat(Previous[78]),asfloat(Previous[28]),asfloat(Previous[29]),asfloat(Previous[79]),0,0,-1);
   float3x3 destProjection=float3x3(asfloat(Report[152]),asfloat(Report[153]),asfloat(Report[154]),asfloat(Report[156]),asfloat(Report[157]),asfloat(Report[158]),0,0,-1);
   float3x3 sourcePixels=float3x3(sw*.5,0,sw*.5-Previous[73],0,-sh*.5*sf,sh*.5-crop-Previous[74],0,0,1);
   float3x3 destPixels=float3x3(ow*.5,0,ow*.5,0,-oh*.5*df,oh*.5,0,0,1);
   float3x3 toSource=mul(mul(sourcePixels,sourceProjection),toRotation);
   h=mul(mul(toSource,Inverse3(fromRotation)),Inverse3(mul(destPixels,destProjection)));
   parallax=mul(toSource,origin-destination);
   bool covered=true,fillable=Report[206]==7;
   [unroll]for(uint y=0;y<3;y++)[unroll]for(uint x=0;x<3;x++){
    float3 p=mul(h,float3(x==0?.5:(x==1?ow*.5:ow-.5),y==0?.5:(y==1?oh*.5:oh-.5),1));
    float2 q=p.xy/p.z;bool inside=p.z>1e-6&&all(q>=2.5)&&q.x<=Previous[75]-2.5&&q.y<=Previous[76]-2.5;
    if(!inside){covered=false;if(p.z<=1e-6||(x==1&&y==1))fillable=false;}
   }
   bool filled=!covered&&fillable;reason=covered||filled?0:3;Report[207]=filled?1:0;
  }
 }
 uint eye=min(Report[3],1u),time=Report[181];
 if(verified&&(reason==2||reason==3)){uint slot=Pair[eye*8]%7;Pair[eye*8+1+slot]=time;Pair[eye*8]=slot+1;}
 if(reason==0){
  bool partnerFailed=false;
  [unroll]for(uint k=0;k<7;k++){if(Pair[(1-eye)*8+1+k]==time)partnerFailed=true;}
  if(partnerFailed)reason=4;
 }
 Report[200]=reason;
 if(reason!=0&&verified&&Report[206]==7&&Report[195]==0){
  float3x3 srcRot,dstRot;
  [unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++){srcRot[r][c]=asfloat(Report[136+r*4+c]);dstRot[r][c]=asfloat(Report[136+r*4+c]);}
  float sw=Report[8],sh=Report[9],ow=Previous[68],oh=Previous[69];
  float sf=asfloat(Report[172]),df=asfloat(Report[172]);
  float3x3 sp=float3x3(asfloat(Report[152]),asfloat(Report[153]),asfloat(Report[154]),asfloat(Report[156]),asfloat(Report[157]),asfloat(Report[158]),0,0,-1);
  float3x3 dp=sp;
  float3x3 spx=float3x3(sw*.5,0,sw*.5,0,-sh*.5*sf,sh*.5,0,0,1);
  float3x3 dpx=float3x3(ow*.5,0,ow*.5,0,-oh*.5*df,oh*.5,0,0,1);
  float3x3 m=mul(mul(mul(mul(spx,sp),srcRot),Inverse3(dstRot)),Inverse3(mul(dpx,dp)));
  [unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++)Presentation[16+r*3+c]=asuint(m[r][c]);
  Presentation[25]=all(isfinite(m[0]))&&all(isfinite(m[1]))&&all(isfinite(m[2]))?1:0;
 }
 if(reason==0){
  [unroll]for(uint r=0;r<3;r++)[unroll]for(uint c=0;c<3;c++)Presentation[1+r*3+c]=asuint(h[r][c]);
  Presentation[10]=Report[195];Presentation[11]=Report[207];[unroll]for(uint k=0;k<3;k++)Presentation[12+k]=asuint(parallax[k]);Presentation[0]=1;
 }
 Presentation[26]=0;Report[228]=0;
 if(verified){
  float now=asfloat(time),newest=asfloat(Presentation[27]);bool known=Presentation[28]==Previous[84]+1;
  bool older=known&&now<newest&&now>newest-.25;
  if((older&&Previous[83]!=0)||Report[229]!=0){Presentation[26]=1;Report[228]=1;}
  if(!older){Presentation[27]=time;Presentation[28]=Previous[84]+1;}
 }
 // First-tick flag (bit 19 = 0x80000) for ML BlockGateNet.
 Presentation[29]=reason==0&&Previous[85]!=0&&(asfloat(Report[181])>asfloat(Previous[81])||((Previous[85]&0x50000u)!=0&&asfloat(Report[181])==asfloat(Previous[81])))?(Previous[85]|(asfloat(Report[181])>asfloat(Previous[81])?0x80000u:0u)):0;
 Presentation[30]=Previous[86];Presentation[31]=Previous[87];
}
