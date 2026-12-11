// DLSSFLOW4 native carrier (D4N1), CPU reference (PROTOCOL.md). Included inside namespace d2 by carrier.h.
// The live bridge decodes on the GPU (src/d2_decode.hlsl); the avatar shader (Unity, Kumaly/DLSSFLOW4 Carrier D4N1)
// encodes. All three must agree byte for byte.
//
// Wire format (D4N1 v1):
//  - 4-bit symbols in alpha (alpha = 8 + 16 * nibble, +-7 tolerance; multiples of 16 = erased), 16 centred bands.
//  - Bootstrap: 3 x 128 symbols of the 16-word header at anchors ((capacity * copy / 3) / 2) * 2.
//  - Metadata: logical [0, 1020): 320 bytes (64 B header + 256 B KDC1 eye packet; 158 B spare zero) in 2 RS(255,239)
//    codewords. No contacts block.
//  - Foveated block grid (S = nFovea + nOuter blocks):
//      Outer grid: 4x4 cells, ow = ceil(EW/4), oh = ceil(EH/4).
//      Inner fovea: outer cells [fx0, fx1) x [fy0, fy1) (~55% x 55% centred), each subdivided into 2x2 blocks
//                   (fw = 2*(fx1-fx0), fh = 2*(fy1-fy0), nFovea = fw*fh).
//      Outer periphery: remaining nOuter = ow*oh - (fx1-fx0)*(fy1-fy0) 4x4 blocks (top, left, right, bottom strips).
//  - Block payloads: logical [1020, 1020 + 4*S), 16 bits (4 nibbles, low first) per block:
//      mode = 0 (bit 15 = 0, smooth): bits 0..12 = 13-bit log depth (0.05..1000 m), bits 13..14 = 2-bit class (0..3).
//      mode = 1 (bit 15 = 1, 2x2 fovea edge): bits 0..8 = 9-bit fg log depth, bits 9..10 = 2-bit fg class,
//                                             bits 11..14 = 4-bit 1x1 fg mask (bit0=(0,0),1=(1,0),2=(0,1),3=(1,1)).
//  - Protected copy: logical [1020 + 4*S, 1020 + 5*S), 1 nibble per block:
//      bits 0..1 = class, bit 2 = mode, bit 3 = odd parity (1 ^ b0 ^ b1 ^ b2).
//  - Classes (2-bit): 0 = world, 1 = own body (stencil), 2 = mirror (reflected depth), 3 = transparent/UI/mirror-edge.
#pragma once
constexpr uint32_t kNMagic=0x314E3444u,kNExtMagic=0x31583444u; // "D4N1", "D4X1"
constexpr uint32_t kNBoot=128,kNStrip=128,kNVersion=1;
constexpr uint32_t kNWords=2,kNBytes=320,kNExtBytes=352,kNDepth=1020;

using Header=std::array<uint32_t,16>;
inline uint32_t headerHash(const Header& h){uint32_t v=2166136261u;for(int n=0;n<15;n++)v=(v^h[n])*16777619u;return v;}
inline size_t anchor(size_t capacity,int copy){return ((capacity*copy/3)/2)*2;}
inline size_t dataSymbol(size_t capacity,size_t n){for(int copy=0;copy<3;copy++)if(n>=anchor(capacity,copy))n+=kNBoot;return n;}

struct Geometry {
 int ew=0,eh=0;
 int d=1,dw=0,dh=0;               // Decoded full-res depth output (EW x EH, step 1)
 int ow=0,oh=0;                   // Outer 4x4 grid
 int fx0=0,fy0=0,fx1=0,fy1=0;     // Fovea bounds in outer 4x4 cells
 int fw=0,fh=0;                   // Inner 2x2 fovea grid dimensions
 size_t nFovea=0,nOuter=0,S=0;    // Block counts
 size_t capacity=0;
};

// Computes the deterministic D4N1 foveated geometry for (ew, eh). Targets ~55% fovea (22.5% margin each side),
// shrinking automatically only if an extreme/tiny resolution needs fewer blocks to fit 3*128 + 1020 + 5*S <= capacity.
inline bool geometry(int ew,int eh,Geometry& g){
 g=Geometry{};g.ew=ew;g.eh=eh;
 if(ew<256||eh<64)return false;
 g.capacity=bandCapacity(ew,eh);
 if(g.capacity<3*kNBoot+kNDepth+5)return false;
 const size_t maxBlocks=(g.capacity-3*kNBoot-kNDepth)/5;
 g.ow=(ew+3)/4;g.oh=(eh+3)/4;
 g.d=1;g.dw=ew;g.dh=eh;
 static const int margins[5]={225,250,300,350,500}; // 55%, 50%, 40%, 30%, 0% (uniform d=4)
 for(int m:margins){
  int fx0=(g.ow*m)/1000,fx1=g.ow-fx0;if(fx1<=fx0){fx0=0;fx1=0;}
  int fy0=(g.oh*m)/1000,fy1=g.oh-fy0;if(fy1<=fy0){fy0=0;fy1=0;}
  int fw=2*(fx1-fx0),fh=2*(fy1-fy0);
  size_t nf=size_t(fw)*fh;
  size_t no=size_t(g.ow)*g.oh-size_t(fx1-fx0)*(fy1-fy0);
  if(nf+no<=maxBlocks){
   g.fx0=fx0;g.fy0=fy0;g.fx1=fx1;g.fy1=fy1;g.fw=fw;g.fh=fh;
   g.nFovea=nf;g.nOuter=no;g.S=nf+no;
   return true;
  }
 }
 return false;
}

inline size_t outerBlockIndex(const Geometry& g,int ox,int oy){
 const size_t nTop=size_t(g.fy0)*g.ow;
 const size_t nLeft=size_t(g.fy1-g.fy0)*g.fx0;
 const size_t nRight=size_t(g.fy1-g.fy0)*(g.ow-g.fx1);
 if(oy<g.fy0)return g.nFovea+size_t(oy)*g.ow+ox;
 if(oy<g.fy1){
  if(ox<g.fx0)return g.nFovea+nTop+size_t(oy-g.fy0)*g.fx0+ox;
  return g.nFovea+nTop+nLeft+size_t(oy-g.fy0)*(g.ow-g.fx1)+(ox-g.fx1);
 }
 return g.nFovea+nTop+nLeft+nRight+size_t(oy-g.fy1)*g.ow+ox;
}

inline void blockCoords(const Geometry& g,size_t i,int& bx,int& by,bool& isFovea){
 if(i<g.nFovea){
  isFovea=true;
  int fx=int(i%size_t(g.fw)),fy=int(i/size_t(g.fw));
  bx=g.fx0*4+fx*2;by=g.fy0*4+fy*2;
  return;
 }
 isFovea=false;
 size_t k=i-g.nFovea;
 const size_t nTop=size_t(g.fy0)*g.ow;
 const size_t nLeft=size_t(g.fy1-g.fy0)*g.fx0;
 const size_t nRight=size_t(g.fy1-g.fy0)*(g.ow-g.fx1);
 int ox=0,oy=0;
 if(k<nTop){ox=int(k%size_t(g.ow));oy=int(k/size_t(g.ow));}
 else if(k<nTop+nLeft){size_t t=k-nTop;ox=int(t%size_t(g.fx0));oy=g.fy0+int(t/size_t(g.fx0));}
 else if(k<nTop+nLeft+nRight){size_t t=k-nTop-nLeft;ox=g.fx1+int(t%size_t(g.ow-g.fx1));oy=g.fy0+int(t/size_t(g.ow-g.fx1));}
 else{size_t t=k-nTop-nLeft-nRight;ox=int(t%size_t(g.ow));oy=g.fy1+int(t/size_t(g.ow));}
 bx=ox*4;by=oy*4;
}

inline Header header(int ew,int eh,int eye,bool depthTexture){
 Geometry g;if(!geometry(ew,eh,g))throw std::runtime_error("D4N1 carrier does not fit the eye");
 Header h{};
 h[0]=kNMagic;h[1]=kNVersion;h[2]=uint32_t(eye);h[3]=uint32_t(ew);h[4]=uint32_t(eh);
 h[5]=uint32_t(g.capacity);h[6]=uint32_t(g.ow);h[7]=uint32_t(g.oh);
 h[8]=(uint32_t(g.fx0)&0xffffu)|((uint32_t(g.fy0)&0xffffu)<<16);
 h[9]=depthTexture?1u:0u;
 h[10]=(uint32_t(g.fx1)&0xffffu)|((uint32_t(g.fy1)&0xffffu)<<16);
 h[11]=uint32_t(g.S);
 h[15]=headerHash(h);
 return h;
}

inline bool bootstrap(const Image& im,bool flip,Header& accepted){
 bool found=false;size_t capacity=bandCapacity(im.w,im.h);if(capacity<3*kNBoot)return false;
 for(int copy=0;copy<3;copy++){
  Header h{};bool ambiguous=false;size_t base=anchor(capacity,copy);
  for(uint32_t n=0;n<kNBoot;n++){uint8_t a=im.rgba[bandSymbolIndex(im.w,im.h,base+n,flip)];ambiguous|=(a%16)==0;h[n/8]|=uint32_t(a>>4)<<((n%8)*4);}
  if(ambiguous||h[0]!=kNMagic||h[1]!=kNVersion||headerHash(h)!=h[15])continue;
  if(found&&h!=accepted)throw std::runtime_error("Conflicting D4N1 bootstrap headers");
  accepted=h;found=true;
 }
 return found;
}

inline Words sourcePacket(const Words& eye,int ew,int eh,bool depthTexture){
 Words w=eye;auto bitsOf=[](float v){uint32_t u;memcpy(&u,&v,4);return u;};
 w[3]=2;w[4]=0;w[48]=bitsOf(float(ew));w[49]=bitsOf(float(eh+int(kNStrip)));w[59]=depthTexture?bitsOf(float(ew)):0;w[63]=hash(w);return w;
}

// 13-bit smooth log depth (0.05..1000 m, 0.12% step) & 9-bit edge foreground log depth (0.05..1000 m, 1.9% step).
inline uint16_t depthCode13(float z){if(!(z>0)||!std::isfinite(z))return 0;z=std::min(std::max(z,.05f),1000.f);return uint16_t(std::min<long>(std::lround(std::log2(z/.05)/std::log2(20000.)*8190.)+1,8191));}
inline float depthFromCode13(uint32_t code){return code?float(.05*std::exp2(double(code-1)/8190.*std::log2(20000.))):0.f;}
inline uint16_t depthCode9(float z){if(!(z>0)||!std::isfinite(z))return 0;z=std::min(std::max(z,.05f),1000.f);return uint16_t(std::min<long>(std::lround(std::log2(z/.05)/std::log2(20000.)*510.)+1,511));}
inline float depthFromCode9(uint32_t code){return code?float(.05*std::exp2(double(code-1)/510.*std::log2(20000.))):0.f;}

inline uint16_t encodeSmoothBlock(float z,uint32_t cls){return uint16_t((depthCode13(z)&0x1fffu)|((cls&3u)<<13));}
inline uint16_t encodeEdgeBlock(float zFg,uint32_t clsFg,uint32_t mask4){return uint16_t((depthCode9(zFg)&0x1ffu)|((clsFg&3u)<<9)|((mask4&15u)<<11)|0x8000u);}
inline uint32_t blockClass(uint32_t v){return (v&0x8000u)?((v>>9)&3u):((v>>13)&3u);}
inline uint32_t blockMode(uint32_t v){return (v>>15)&1u;}

// Protected copy nibble: bits 0..1 = class (0..3), bit 2 = mode (0..1), bit 3 = odd parity.
inline uint32_t copyNibbleD4(uint32_t cls,uint32_t mode){uint32_t c3=(cls&3u)|((mode&1u)<<2);return c3|(((1u^c3^(c3>>1)^(c3>>2))&1u)<<3);}
// Returns 8 | (cls | mode<<2) when valid (+-2 around 8+16n and odd parity holds), else 0.
inline uint32_t decodeCopyNibbleD4(uint32_t a){if(std::abs(int(a%16)-8)>2)return 0;const uint32_t n=a>>4,c3=n&7u;return copyNibbleD4(c3&3u,c3>>2)==n?8u|c3:0u;}

// Encodes one 2x2 fovea block from its 4 full-res pixels (depth and 2-bit class).
inline uint16_t packFovea2x2(const float z[4],const uint8_t cls[4]){
 bool diffClass=false,anyValid=false,anyInvalid=false,hasOwn=false,hasMirror=false;
 float zMin=1e30f,zMax=0.f;
 for(int k=0;k<4;k++){
  if(cls[k]!=cls[0])diffClass=true;
  if(cls[k]==1)hasOwn=true;
  if(cls[k]==2)hasMirror=true;
  if(z[k]>0.f&&std::isfinite(z[k])){anyValid=true;zMin=std::min(zMin,z[k]);zMax=std::max(zMax,z[k]);}
  else anyInvalid=true;
 }
 bool edge=diffClass||(anyValid&&anyInvalid)||(anyValid&&zMax>zMin*1.15f);
 if(edge){
  uint32_t mask=0;
  if(hasOwn&&diffClass){
   for(int k=0;k<4;k++)if(cls[k]==1)mask|=(1u<<k);
  }else if(hasMirror&&diffClass){
   float zMir=1e30f,zOth=1e30f;
   for(int k=0;k<4;k++){if(z[k]>0.f&&std::isfinite(z[k])){if(cls[k]==2)zMir=std::min(zMir,z[k]);else zOth=std::min(zOth,z[k]);}}
   bool mirFg=zMir<=zOth;
   for(int k=0;k<4;k++)if((cls[k]==2)==mirFg)mask|=(1u<<k);
  }else if(anyValid){
   float zMid=anyInvalid?1e20f:std::sqrt(zMin*zMax);
   for(int k=0;k<4;k++)if(z[k]>0.f&&std::isfinite(z[k])&&z[k]<=zMid)mask|=(1u<<k);
  }
  if(mask!=0&&mask!=15u){
   float zFg=1e30f;uint8_t clsFg=0;
   for(int k=0;k<4;k++)if(mask&(1u<<k)){
    float zk=(z[k]>0.f&&std::isfinite(z[k]))?z[k]:0.f;
    if(zk>0.f&&zk<zFg){zFg=zk;clsFg=cls[k]&3u;}
    else if(zFg>=1e29f){clsFg=cls[k]&3u;}
   }
   return encodeEdgeBlock(zFg<1e29f?zFg:0.f,clsFg,mask);
  }
 }
 float z0=(z[0]>0.f&&std::isfinite(z[0]))?z[0]:0.f;
 return encodeSmoothBlock(z0,cls[0]&3u);
}

struct Native {
 struct Extension { bool present=false; float avatarScale=1.f,nearClip=0.01f,farClip=1000.f; uint32_t stencilRef=0; };
 Carrier carrier;
 Geometry g;
 Header h{};
 Extension ext{};
 std::vector<uint32_t> blocks;    // S raw 16-bit block words (bit 16 = damaged)
 std::vector<float> depth;        // Full-res EW x EH linear depth (metres)
 std::vector<uint8_t> classes;    // Full-res EW x EH 2-bit class (0..3, 255 invalid)
 uint32_t damagedBlocks=0,repairedBlocks=0,copyRecovered=0,edgeBlocks=0;
};

inline Native decodeNative(const Image& im,bool flip,const Header& h,bool allowMono){
 Native out;auto& g=out.g;
 if(h[0]!=kNMagic||h[1]!=kNVersion||h[2]>1||int(h[3])!=im.w||int(h[4])!=im.h||!geometry(im.w,im.h,g)||
    h[5]!=g.capacity||int(h[6])!=g.ow||int(h[7])!=g.oh||
    (h[8]&0xffffu)!=uint32_t(g.fx0)||(h[8]>>16)!=uint32_t(g.fy0)||
    h[9]>1||(h[10]&0xffffu)!=uint32_t(g.fx1)||(h[10]>>16)!=uint32_t(g.fy1)||h[11]!=g.S)
  throw std::runtime_error("D4N1 header geometry does not match the picture");
 for(int n=12;n<15;n++)if(h[n])throw std::runtime_error("D4N1 reserved header word not zero");
 out.h=h;size_t capacity=g.capacity;
 std::vector<uint8_t> bytes(kNWords*239);uint32_t corrected=0;
 for(size_t word=0;word<kNWords;word++){
  uint32_t code[255],erased[255]{};
  for(size_t k=0;k<255;k++){
   size_t n=(k*kNWords+word)*2;
   auto a=im.rgba[bandSymbolIndex(im.w,im.h,dataSymbol(capacity,n),flip)];
   auto b=im.rgba[bandSymbolIndex(im.w,im.h,dataSymbol(capacity,n+1),flip)];
   code[k]=(a>>4)|((b>>4)<<4);erased[k]=(a%16==0||b%16==0)?1u:0u;
  }
  auto count=d2rs::rsDecode(code,erased);
  if(count==0xffffffff)throw std::runtime_error("D4N1 metadata error correction limit exceeded");
  corrected+=count;
  for(size_t k=0;k<239;k++)bytes[word*239+k]=uint8_t(code[k]);
 }
 for(size_t n=kNExtBytes;n<bytes.size();n++)if(bytes[n])throw std::runtime_error("D4N1 nonzero padding");
 {uint32_t extW[8]{};memcpy(extW,bytes.data()+kNBytes,32);
  bool extZero=true;for(uint32_t w:extW)if(w!=0)extZero=false;
  if(!extZero){
   uint32_t eh=2166136261u;for(int k=0;k<7;k++)eh=(eh^extW[k])*16777619u;
   float sc=0.f,nc=0.f,fc=0.f;memcpy(&sc,&extW[1],4);memcpy(&nc,&extW[2],4);memcpy(&fc,&extW[3],4);
   if(extW[0]!=kNExtMagic||extW[5]!=0||extW[6]!=0||eh!=extW[7]||!std::isfinite(sc)||!std::isfinite(nc)||!std::isfinite(fc))
    throw std::runtime_error("D4N1 invalid D4X1 extension");
   out.ext.present=true;out.ext.avatarScale=sc;out.ext.nearClip=nc;out.ext.farClip=fc;out.ext.stencilRef=extW[4];
  }}
 Header inner{};Words eye{};memcpy(inner.data(),bytes.data(),64);memcpy(eye.data(),bytes.data()+64,256);
 if(inner!=h)throw std::runtime_error("D4N1 protected header disagrees with bootstrap");
 Carrier& c=out.carrier;c.eye=int(h[2]);c.w=im.w;c.h=im.h+int(kNStrip);c.cw=im.w;c.ch=im.h;c.y=int(kNStrip);c.flipped=flip;c.correctedBytes=corrected;
 c.destination=packet(eye);c.source=packet(sourcePacket(eye,im.w,im.h,h[9]&1));c.checksum=eye[63];
 if(!allowMono&&(eye[3]!=h[2]||eye[4]!=1))throw std::runtime_error("Eye packet is not a verified stereo eye");
 c.color.w=im.w;c.color.h=im.h;c.color.rgba.resize(size_t(im.w)*im.h*4);
 for(int y=0;y<im.h;y++){int row=flip?im.h-1-y:y;for(int x=0;x<im.w;x++){const uint8_t* p=&im.rgba[(size_t(row)*im.w+x)*4];uint8_t* q=&c.color.rgba[(size_t(y)*im.w+x)*4];q[0]=p[0];q[1]=p[1];q[2]=p[2];q[3]=255;}}

 // Decode raw S blocks + protected copy nibbles.
 out.blocks.assign(g.S,0);
 std::vector<uint8_t> knownCopy(g.S,0); // 8 | (cls | mode<<2), or 0
 for(size_t i=0;i<g.S;i++){
  uint32_t value=0;bool erased=false,damaged=false;
  for(int j=0;j<4;j++){
   uint8_t a=im.rgba[bandSymbolIndex(im.w,im.h,dataSymbol(capacity,kNDepth+i*4+j),flip)];
   erased|=(a%16)==0;damaged|=std::abs(int(a%16)-8)>2;
   value|=uint32_t(a>>4)<<(j*4);
  }
  uint8_t ca=im.rgba[bandSymbolIndex(im.w,im.h,dataSymbol(capacity,kNDepth+g.S*4+i),flip)];
  uint32_t cp=decodeCopyNibbleD4(ca);
  uint32_t p3=(blockClass(value)&3u)|(blockMode(value)<<2);
  if(!damaged&&!erased&&cp>=8u&&(cp&7u)!=p3)damaged=true;
  if(erased||damaged){
   out.blocks[i]=0x10000u|(cp<<20); // damaged sentinel
   knownCopy[i]=uint8_t(cp);
   out.damagedBlocks++;
   if(cp>=8u)out.copyRecovered++;
  }else{
   out.blocks[i]=value;
   if(blockMode(value))out.edgeBlocks++;
  }
 }

 // Repair damaged blocks from neighbours in the same grid (matching GPU erasefill).
 std::vector<uint32_t> repaired=out.blocks;
 auto isValid=[&](size_t idx){return idx<g.S&&(out.blocks[idx]&0x10000u)==0;};
 auto blockZ=[&](uint32_t v){return (v&0x8000u)?depthFromCode9(v&0x1ffu):depthFromCode13(v&0x1fffu);};
 for(size_t i=0;i<g.S;i++){
  if((out.blocks[i]&0x10000u)==0)continue;
  uint32_t kp=knownCopy[i];
  bool haveClass=kp>=8u;uint32_t wantCls=kp&3u;
  auto pickFrom=[&](int ox,int oy,bool isFov,bool matchCls,int maxR,uint32_t& bestV)->bool{
   for(int r=1;r<=maxR;r++){
    int dy[4]={-r,r,0,0},dx[4]={0,0,-r,r};
    for(int d=0;d<4;d++){
     int nx=ox+dx[d],ny=oy+dy[d];
     size_t ni=g.S;
     if(isFov){if(nx>=0&&nx<g.fw&&ny>=0&&ny<g.fh)ni=size_t(ny)*g.fw+nx;}
     else{if(nx>=0&&nx<g.ow&&ny>=0&&ny<g.oh&&!(nx>=g.fx0&&nx<g.fx1&&ny>=g.fy0&&ny<g.fy1))ni=outerBlockIndex(g,nx,ny);}
     if(!isValid(ni))continue;
     uint32_t nv=out.blocks[ni];
     if(matchCls&&blockClass(nv)!=wantCls)continue;
     float nz=blockZ(nv);
     if(nz>0.f){bestV=encodeSmoothBlock(nz,haveClass?wantCls:blockClass(nv));return true;}
    }
   }
   return false;
  };
  int bx=0,by=0;bool isFov=false;blockCoords(g,i,bx,by,isFov);
  int cx=isFov?(bx-g.fx0*4)/2:bx/4,cy=isFov?(by-g.fy0*4)/2:by/4;
  uint32_t fv=0;bool ok=false;
  if(haveClass)ok=pickFrom(cx,cy,isFov,true,4,fv);
  if(!ok)ok=pickFrom(cx,cy,isFov,false,2,fv);
  if(ok){repaired[i]=fv;out.repairedBlocks++;}
  else repaired[i]=haveClass?encodeSmoothBlock(0.f,wantCls):0u;
 }
 out.blocks.swap(repaired);

 // Expand into full-resolution EW x EH depth & class (matching GPU expanddepth).
 out.depth.assign(size_t(g.ew)*g.eh,0.f);
 out.classes.assign(size_t(g.ew)*g.eh,0);
 for(int y=0;y<g.eh;y++){
  int oy=y/4;
  for(int x=0;x<g.ew;x++){
   int ox=x/4;
   float z=0.f;uint8_t cls=0;
   if(ox>=g.fx0&&ox<g.fx1&&oy>=g.fy0&&oy<g.fy1){
    int fx=(x-g.fx0*4)/2,fy=(y-g.fy0*4)/2;
    uint32_t v=out.blocks[size_t(fy)*g.fw+fx];
    if(v&0x8000u){
     uint8_t fgCls=uint8_t((v>>9)&3u);
     float bestZ=0.f,mirZ=0.f;uint8_t bestCls=0;uint32_t mirNbr=0,nonMirSmooth=0;
     for(int dy=-1;dy<=1;dy++)for(int dx=-1;dx<=1;dx++){
      if(dx==0&&dy==0)continue;
      int nfx=fx+dx,nfy=fy+dy;
      if(nfx<0||nfx>=g.fw||nfy<0||nfy>=g.fh)continue;
      uint32_t nv=out.blocks[size_t(nfy)*g.fw+nfx];
      if(nv&0x8000u)continue; // prefer smooth background block
      float nz=depthFromCode13(nv&0x1fffu);uint8_t nc=uint8_t((nv>>13)&3u);
      if(nz>0.f){
       if(nc==2){mirNbr++;if(nz>mirZ)mirZ=nz;}else nonMirSmooth++;
       bool curDiff=(nc!=fgCls),bestDiff=(bestZ>0.f&&bestCls!=fgCls);
       if(bestZ<=0.f||(curDiff&&!bestDiff)||(curDiff==bestDiff&&nz>bestZ)){bestZ=nz;bestCls=nc;}
      }
     }
     // Mirror-grid crack healing (matches GPU expanddepth in src/d2_decode.hlsl byte for byte).
     if((fgCls==0||fgCls==3)&&mirNbr>=2&&nonMirSmooth==0&&mirZ>0.f){
      z=mirZ;cls=2;
     }else{
      uint32_t bit=uint32_t((x&1)|((y&1)<<1));
      uint32_t mask4=(v>>11)&15u;
      if((mask4>>bit)&1u){
       z=depthFromCode9(v&0x1ffu);cls=fgCls;
      }else{
       if(bestZ<=0.f){bestZ=depthFromCode9(v&0x1ffu);bestCls=fgCls;}
       z=bestZ;cls=bestCls;
      }
     }
    }else{
     z=depthFromCode13(v&0x1fffu);cls=uint8_t((v>>13)&3u);
    }
   }else{
    uint32_t v=out.blocks[outerBlockIndex(g,ox,oy)];
    z=depthFromCode13(v&0x1fffu);cls=uint8_t((v>>13)&3u);
   }
   out.depth[size_t(y)*g.ew+x]=z;
   out.classes[size_t(y)*g.ew+x]=cls;
  }
 }
 return out;
}

// Reference D4N1 encoder (matches Unity CarrierD4N1.shader byte for byte).
// `depth` and `classes` are full-res EW x EH arrays (classes values 0..3; nullptr = all world 0).
inline Image encodeNative(const Image& picture,int eye,const Words& eyePacket,const std::vector<float>& depth,bool depthTexture=true,const std::vector<uint8_t>* classes=nullptr,const Native::Extension* ext=nullptr){
 Header h=header(picture.w,picture.h,eye,depthTexture);Geometry g;geometry(picture.w,picture.h,g);
 Image out=picture;size_t capacity=g.capacity;
 for(int y=0;y<out.h;y++)for(int x=0;x<out.w;x++)out.rgba[(size_t(y)*out.w+x)*4+3]=fillAlpha(x,y);
 auto symbol=[&](size_t n,uint32_t value){out.rgba[bandSymbolIndex(out.w,out.h,n)]=uint8_t(8+16*value);};
 for(int copy=0;copy<3;copy++)for(uint32_t n=0;n<kNBoot;n++)symbol(anchor(capacity,copy)+n,(h[n/8]>>((n%8)*4))&15);
 std::vector<uint8_t> bytes(kNWords*239,0);memcpy(bytes.data(),h.data(),64);memcpy(bytes.data()+64,eyePacket.data(),256);
 if(ext){
  uint32_t extW[8]{};extW[0]=kNExtMagic;
  memcpy(&extW[1],&ext->avatarScale,4);memcpy(&extW[2],&ext->nearClip,4);memcpy(&extW[3],&ext->farClip,4);
  extW[4]=ext->stencilRef;
  uint32_t eh=2166136261u;for(int k=0;k<7;k++)eh=(eh^extW[k])*16777619u;
  extW[7]=eh;memcpy(bytes.data()+kNBytes,extW,32);
 }
 for(size_t word=0;word<kNWords;word++){
  uint32_t data[239]{};for(size_t k=0;k<239;k++)data[k]=bytes[word*239+k];
  auto code=d2rs::encode(data);
  for(size_t k=0;k<255;k++){size_t n=(k*kNWords+word)*2;symbol(dataSymbol(capacity,n),code[k]&15);symbol(dataSymbol(capacity,n+1),code[k]>>4);}
 }
 auto pxZ=[&](int x,int y){if(!depthTexture)return 0.f;x=std::clamp(x,0,g.ew-1);y=std::clamp(y,0,g.eh-1);float v=depth[size_t(y)*g.ew+x];return (v>0.f&&std::isfinite(v))?v:0.f;};
 auto pxC=[&](int x,int y)->uint8_t{if(!classes||classes->empty())return 0;x=std::clamp(x,0,g.ew-1);y=std::clamp(y,0,g.eh-1);return (*classes)[size_t(y)*g.ew+x]&3u;};
 for(size_t i=0;i<g.S;i++){
  int bx=0,by=0;bool isFov=false;blockCoords(g,i,bx,by,isFov);
  uint16_t v=0;
  if(isFov){
   float zs[4]={pxZ(bx,by),pxZ(bx+1,by),pxZ(bx,by+1),pxZ(bx+1,by+1)};
   uint8_t cs[4]={pxC(bx,by),pxC(bx+1,by),pxC(bx,by+1),pxC(bx+1,by+1)};
   v=packFovea2x2(zs,cs);
  }else{
   int px=std::min(bx,g.ew-2)&~1,py=std::min(by,g.eh-1);
   v=encodeSmoothBlock(pxZ(px,py),pxC(px,py));
  }
  for(int j=0;j<4;j++)symbol(dataSymbol(capacity,kNDepth+i*4+j),(v>>(j*4))&15);
  symbol(dataSymbol(capacity,kNDepth+g.S*4+i),copyNibbleD4(blockClass(v),blockMode(v)));
 }
 return out;
}

inline uint32_t beaconNibble(int x,uint32_t reason,uint32_t eye,float sx,float sy){
 uint32_t k=uint32_t(x)%32,bx,by;memcpy(&bx,&sx,4);memcpy(&by,&sy,4);
 uint32_t sum=0xB+0xE+0xA+0xC+(reason&15)+(eye&15);for(int j=0;j<8;j++)sum+=((bx>>(4*j))&15)+((by>>(4*j))&15);
 if(k<4)return (0xCAEBu>>(4*k))&15;
 if(k==4)return reason&15;if(k==5)return eye&15;if(k<14)return (bx>>(4*(k-6)))&15;if(k<22)return (by>>(4*(k-14)))&15;if(k<26)return (sum>>(4*(k-22)))&15;return (k&1)?15:0;
}
inline Image encodeBeacon(const Image& picture,uint32_t reason,uint32_t eye,float sx,float sy){
 Image out=picture;for(int y=0;y<out.h;y++)for(int x=0;x<out.w;x++)out.rgba[(size_t(y)*out.w+x)*4+3]=uint8_t(8+16*beaconNibble(x,reason,eye,sx,sy));return out;
}
inline bool readBeacon(const Image& im,int y,uint32_t& reason,uint32_t& eye,float& sx,float& sy){
 if(im.w<32||y<0||y>=im.h)return false;uint32_t v[32];
 for(int x=0;x<32;x++){uint8_t a=im.rgba[(size_t(y)*im.w+x)*4+3];if(a%16!=8)return false;v[x]=a>>4;}
 if(v[0]!=0xB||v[1]!=0xE||v[2]!=0xA||v[3]!=0xC)return false;
 uint32_t bx=0,by=0,sum=0,got=0;for(int j=0;j<8;j++){bx|=v[6+j]<<(4*j);by|=v[14+j]<<(4*j);}for(int j=0;j<22;j++)sum+=v[j];for(int j=0;j<4;j++)got|=v[22+j]<<(4*j);
 if((sum&0xffff)!=got)return false;reason=v[4];eye=v[5];memcpy(&sx,&bx,4);memcpy(&sy,&by,4);return true;
}
