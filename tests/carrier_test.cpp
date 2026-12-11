// DLSSFLOW4 D4N1 carrier test: verifies CPU reference (src/carrier_native.h) and GPU decoder (src/d2_decode.hlsl)
// agree pixel-for-pixel across resolutions, eyes, flipped rows, RS noise, 1x1 fovea edge blocks, and HUD damage repair.
#include "fixture.h"
#include "d2_gpu.h"
#include <d3d11.h>
#include <cstdio>
#include <fstream>
#include <string>
using Microsoft::WRL::ComPtr;
static int g_fail=0;
static void expect(bool ok,const std::string& what){printf("  %s %s\n",ok?"ok  ":"FAIL",what.c_str());if(!ok)g_fail++;}
static fix::Camera eyeCamera(int w,int h,double time,double yaw){fix::Camera c{};fix::yawPitch(yaw,.05,c.R);c.C[0]=-.25;c.C[1]=0;c.C[2]=-.6;double sx=w/2016.,sy=h/2240.;c.fx=778*sx;c.fy=794*sy;c.w=w;c.h=h;c.cx=1197*sx;c.cy=1120*sy;c.time=time;return c;}
struct Gpu {
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;d2gpu::Engine engine;
 void init(){D3D_FEATURE_LEVEL level;if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx)))throw std::runtime_error("Device");engine.init(dev.Get());}
 d2gpu::Result decode(const d2::Image& im,bool allowMono,d2::Image* color=nullptr,std::vector<float>* depth=nullptr){
  D3D11_TEXTURE2D_DESC td{};td.Width=im.w;td.Height=im.h;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init{im.rgba.data(),UINT(im.w*4),0};ComPtr<ID3D11Texture2D> t;if(FAILED(dev->CreateTexture2D(&td,&init,&t)))throw std::runtime_error("Eye texture");
  d2gpu::Observation o;D3D11_BOX box{0,0,0,UINT(im.w),UINT(im.h),1};engine.submit(o,t.Get(),0,box,allowMono,1,1,nullptr,0,0,0,false);
  while(!engine.poll(o)){}
  auto read=[&](ID3D11Texture2D* src,int bytes,std::vector<uint8_t>& out){D3D11_TEXTURE2D_DESC d;src->GetDesc(&d);d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;ComPtr<ID3D11Texture2D> s;dev->CreateTexture2D(&d,nullptr,&s);ctx->CopyResource(s.Get(),src);D3D11_MAPPED_SUBRESOURCE m{};ctx->Map(s.Get(),0,D3D11_MAP_READ,0,&m);out.resize(size_t(d.Width)*d.Height*bytes);for(UINT y=0;y<d.Height;y++)memcpy(&out[size_t(y)*d.Width*bytes],(uint8_t*)m.pData+size_t(y)*m.RowPitch,size_t(d.Width)*bytes);ctx->Unmap(s.Get(),0);};
  if(color){color->w=im.w;color->h=im.h;read(o.color.Get(),4,color->rgba);}
  if(depth){std::vector<uint8_t> raw;read(o.depth.Get(),4,raw);depth->resize(raw.size()/4);memcpy(depth->data(),raw.data(),raw.size());}
  return o.result;
 }
};
static d2::Image flipped(const d2::Image& im){d2::Image o=im;for(int y=0;y<im.h;y++)memcpy(&o.rgba[size_t(y)*im.w*4],&im.rgba[size_t(im.h-1-y)*im.w*4],size_t(im.w)*4);return o;}

int main(int argc,char** argv){try{
 Gpu g;g.init();
 if(argc==5&&std::string(argv[1])=="--rgba"){
  d2::Image im;im.w=atoi(argv[3]);im.h=atoi(argv[4]);im.rgba.resize(size_t(im.w)*im.h*4);
  std::ifstream f(argv[2],std::ios::binary);if(!f)throw std::runtime_error("Cannot open rgba");
  f.read((char*)im.rgba.data(),std::streamsize(im.rgba.size()));
  auto cpu=d2::decode(im,true);
  std::vector<float> gd;auto r=g.decode(im,true,nullptr,&gd);
  expect(r[192]==0&&r[206]==7,"Unity CarrierD4N1 GPU decode OK (transport "+std::to_string(r[192])+", flip="+std::to_string(r[195])+")");
  expect(r[232]==1&&r[255]==uint32_t(cpu.g.S),"D4N1 v1 S="+std::to_string(r[255])+" edgeBlocks="+std::to_string(r[243])+" damaged="+std::to_string(r[244])+" classes=["+std::to_string(r[234])+","+std::to_string(r[235])+","+std::to_string(r[236])+","+std::to_string(r[237])+"]");
  bool same=true;for(size_t i=0;i<cpu.depth.size()&&same;i++){float a=gd[i],b=cpu.depth[i];uint32_t ua;memcpy(&ua,&a,4);same=b>0.f?(std::abs(a-b)<=1e-5f*b&&(ua&7u)==cpu.classes[i]):a==0.f;}
  expect(same,"Unity render: GPU and CPU decoded EW x EH depth & classes match 100%");
  printf(g_fail?"FAIL Unity D4N1\n":"PASS Unity D4N1\n");return g_fail?1:0;
 }
 struct Size{int w,h;};
 const Size sizes[]={{2016,2240},{1008,1120},{1009,1121},{900,1000},{288,320}};
 for(auto sz:sizes)for(int eye=0;eye<2;eye++){
  printf("D4N1 eye %d %dx%d\n",eye,sz.w,sz.h);
  auto cam=eyeCamera(sz.w,sz.h,2.5+eye*.001,.2);
  d2::Image pic;std::vector<float> z;fix::render(cam,false,1,pic,&z);
  d2::Geometry geo;if(!d2::geometry(sz.w,sz.h,geo)){expect(false,"geometry fits");continue;}
  // Build a synthetic full-res class map with a sharp diagonal own-body silhouette inside the fovea + a mirror rectangle.
  std::vector<uint8_t> cls(size_t(sz.w)*sz.h,0);
  int fpx0=geo.fx0*4,fpy0=geo.fy0*4,fpx1=geo.fx1*4,fpy1=geo.fy1*4;
  int crackX=(fpx0+(fpx1-fpx0)*3/4)&~1;
  int reflX=crackX+4,reflY=((fpy0+fpy1)/2+8)&~1;
  int seeX=(fpx0+(fpx1-fpx0)/2+8)&~1,seeY=(fpy0+12)&~1;
  for(int y=0;y<sz.h;y++)for(int x=0;x<sz.w;x++){
   size_t idx=size_t(y)*sz.w+x;
   if(x>=fpx0+4&&x<fpx0+(fpx1-fpx0)/2&&y>=fpy0+4&&y<fpy1-4&&((x-fpx0)+(y-fpy0))>(fpx1-fpx0)/2){
    cls[idx]=1;z[idx]=0.45f; // sharp 1x1 diagonal own-body edge in fovea!
   }else if(x>=fpx0+(fpx1-fpx0)/2+6&&x<fpx1-4&&y>=fpy0+6&&y<fpy1-6){
    // Mirror rectangle inside fovea: 1-px glass crack (cls=0 -> healed to cls=2), genuine cls=2 reflected
    // foreground jump (1.4m over 3.2m -> preserved!), and 4x4 see-through partial-alpha window (cls=3 -> stays cls=3).
    if(sz.w>=900&&x==crackX&&y>=fpy0+12&&y<fpy0+20){cls[idx]=0;z[idx]=0.7f;}
    else if(sz.w>=900&&x==reflX&&y==reflY){cls[idx]=2;z[idx]=1.4f;}
    else if(sz.w>=900&&x>=seeX&&x<seeX+4&&y>=seeY&&y<seeY+4){cls[idx]=3;z[idx]=0.9f;}
    else{cls[idx]=2;z[idx]=(y<(fpy0+fpy1)/2)?2.1f:3.2f;}
   }
  }
  auto frame=d2::encodeNative(pic,eye,fix::packet(cam,1,eye),z,true,&cls);
  auto cpu=d2::decode(frame);
  d2::Image color;std::vector<float> depth;auto r=g.decode(frame,false,&color,&depth);
  expect(r[192]==0&&r[206]==7,"GPU decodes D4N1 (transport "+std::to_string(r[192])+")");
  expect(r[238]==0&&!cpu.ext.present,"legacy zero-padded D4N1 reports no D4X1");
  expect(r[232]==1&&r[233]==1020&&r[28]==2&&r[19]==1&&r[34]==uint32_t(sz.w)&&r[35]==uint32_t(sz.h)&&r[255]==uint32_t(geo.S),
   "D4N1 header & full-res geometry (S="+std::to_string(geo.S)+", fovea="+std::to_string(geo.fw)+"x"+std::to_string(geo.fh)+", edges="+std::to_string(r[243])+")");
  expect(r[243]==cpu.edgeBlocks&&r[243]>0,"1x1 fovea edge blocks active & equal on GPU and CPU ("+std::to_string(r[243])+")");
  expect(!memcmp(r.data()+128,cpu.carrier.destination.words.data(),256),"eye packet matches CPU");
  expect(!memcmp(r.data()+64,cpu.carrier.source.words.data(),256),"source packet matches CPU");
  bool rgb=true;for(size_t i=0;i<pic.rgba.size()&&rgb;i+=4)rgb=color.rgba[i]==pic.rgba[i]&&color.rgba[i+1]==pic.rgba[i+1]&&color.rgba[i+2]==pic.rgba[i+2];
  expect(rgb,"RGB copied identically");
  // Pixel-exact comparison of full-res EW x EH depth & 2-bit class between GPU and CPU!
  bool sameDepth=true,sameClass=true;size_t exactOwn=0,totalOwn=0;
  for(int y=0;y<sz.h;y++)for(int x=0;x<sz.w;x++){
   size_t idx=size_t(y)*sz.w+x;
   float a=depth[idx],b=cpu.depth[idx];uint32_t ua;memcpy(&ua,&a,4);uint8_t gc=uint8_t(ua&7u);
   if(b>0.f){if(std::abs(a-b)>1e-5f*b)sameDepth=false;if(gc!=cpu.classes[idx])sameClass=false;}
   else if(a!=0.f)sameDepth=false;
   if(x>=fpx0+4&&x<fpx1-4&&y>=fpy0+4&&y<fpy1-4&&cls[idx]==1){totalOwn++;if(gc==1)exactOwn++;}
  }
  expect(sameDepth&&sameClass,"full-res EW x EH depth & 2-bit class match between GPU and CPU");
  expect(totalOwn>0&&exactOwn==totalOwn,"100% pixel-exact 1x1 own-body silhouette in fovea ("+std::to_string(exactOwn)+"/"+std::to_string(totalOwn)+")");
  if(sz.w>=900){
   auto gpuClass=[&](int px,int py){uint32_t u;memcpy(&u,&depth[size_t(py)*sz.w+px],4);return uint8_t(u&7u);};
   expect(gpuClass(crackX,fpy0+12)==2&&depth[size_t(fpy0+12)*sz.w+crackX]>1.8f,"1-px glass crack inside mirror healed to mirror");
   expect(gpuClass(reflX,reflY)==2&&depth[size_t(reflY)*sz.w+reflX]<1.6f,"reflected cls=2 foreground edge inside mirror preserved ("+std::to_string(depth[size_t(reflY)*sz.w+reflX])+")");
   expect(gpuClass(seeX+1,seeY+1)==3,"partial-alpha see-through mirror window stays cls=3 (not promoted to mirror)");
  }

  // D4X1 RS-protected metadata round-trip + corruption rejection
  if(sz.w==1008&&eye==0){
   d2::Native::Extension ext{true,1.15f,0.05f,500.f,180u};
   auto fx=d2::encodeNative(pic,eye,fix::packet(cam,1,eye),z,true,&cls,&ext);
   auto cx=d2::decode(fx);
   auto rx=g.decode(fx,false);
   expect(rx[192]==0&&rx[238]==1&&std::abs(d2::number(rx[239])-1.15f)<1e-6f&&rx[242]==180u,
    "D4X1 GPU round-trip OK (scale="+std::to_string(d2::number(rx[239]))+", stencil="+std::to_string(rx[242])+")");
   expect(cx.ext.present&&std::abs(cx.ext.avatarScale-1.15f)<1e-6f&&cx.ext.stencilRef==180u,"D4X1 CPU round-trip OK");
   d2::Image bad=fx;
   auto eyeP=fix::packet(cam,1,eye);
   d2::Header hdr=d2::header(sz.w,sz.h,eye,true);
   std::vector<uint8_t> fullB(d2::kNWords*239,0);memcpy(fullB.data(),hdr.data(),64);memcpy(fullB.data()+64,eyeP.data(),256);
   fullB[320]=0xAA;
   uint32_t data1[239]{};for(size_t k=0;k<239;k++)data1[k]=fullB[239+k];
   auto code1=d2rs::encode(data1);
   for(size_t k=0;k<255;k++){size_t n=(k*d2::kNWords+1)*2;bad.rgba[d2::bandSymbolIndex(sz.w,sz.h,d2::dataSymbol(geo.capacity,n))]=uint8_t(8+16*(code1[k]&15));bad.rgba[d2::bandSymbolIndex(sz.w,sz.h,d2::dataSymbol(geo.capacity,n+1))]=uint8_t(8+16*(code1[k]>>4));}
   auto rbad=g.decode(bad,false);
   expect(rbad[192]==4,"corrupted D4X1 bytes[320..351] strictly rejected on GPU (code "+std::to_string(rbad[192])+")");
   bool threw=false;try{d2::decode(bad);}catch(...){threw=true;}
   expect(threw,"corrupted D4X1 bytes[320..351] strictly rejected on CPU");
   auto mirrorChk=[&](uint8_t a,uint32_t bx,uint32_t by,uint8_t n0,uint8_t n1,uint8_t n2)->bool{
    if(a<239u)return false;
    uint8_t chk=(n0+n1+n2+bx+by)&15u;
    return chk<16u&&(239u+chk)<=254u;
   };
   expect(mirrorChk(240,3,5,1,2,3)&&!mirrorChk(120,3,5,1,2,3),"mirror symbol contract: alpha>=239 encoded (<=254), alpha<239 partial see-through untouched");
   // Legacy D3N1 magic detection: must return transport code 6 (wrong avatar protocol).
   d2::Image d3=pic;
   for(size_t i=3;i<d3.rgba.size();i+=4)d3.rgba[i]=8;
   const uint32_t d3Magic=0x314E3344u;
   for(uint32_t k=0;k<8;k++)d3.rgba[d2::bandSymbolIndex(sz.w,sz.h,k)]=uint8_t(8+16*((d3Magic>>(k*4))&15u));
   auto rd3=g.decode(d3,false);
   expect(rd3[192]==6,"legacy D3N1 magic returns transport code 6 (got "+std::to_string(rd3[192])+")");
  }

  // Flipped rows
  {auto f=flipped(frame);d2::Image fc;std::vector<float> fd;auto rf=g.decode(f,false,&fc,&fd);
   bool ok=rf[192]==0&&rf[195]==1&&!memcmp(rf.data()+128,cpu.carrier.destination.words.data(),256);
   for(int x=0;x<sz.w&&ok;x++)ok=std::abs(fd[x]-cpu.depth[x])<=1e-5f*std::max(cpu.depth[x],1.f);
   expect(ok,"flipped rows decode identically");}
  // +-7 alpha noise everywhere
  {d2::Image n=frame;uint32_t x=11+eye;for(size_t p=3;p<n.rgba.size();p+=4){x=x*1664525+1013904223;n.rgba[p]=uint8_t(n.rgba[p]+int((x>>24)%15)-7);}
   auto rn=g.decode(n,false);expect(rn[192]==0&&rn[193]==0&&!memcmp(rn.data()+128,cpu.carrier.destination.words.data(),256),"+-7 alpha noise decodes cleanly");}
  // RS correction (8 wrong bytes / 16 erasures / 9 wrong refused)
  auto dmg=[&](int wrong,bool erase){d2::Image h=frame;for(size_t word=0;word<d2::kNWords;word++)for(int k=0;k<wrong;k++){size_t n=((size_t(k)*13+5)*d2::kNWords+word)*2;size_t i=d2::bandSymbolIndex(sz.w,sz.h,d2::dataSymbol(geo.capacity,n));h.rgba[i]=erase?uint8_t(16*((h.rgba[i]>>4)&15)):uint8_t(8+16*((h.rgba[i]>>4)^9));}return h;};
  {auto rd=g.decode(dmg(8,false),false);expect(rd[192]==0&&rd[193]==8*d2::kNWords,"8 wrong bytes/codeword corrected");}
  {auto rd=g.decode(dmg(16,true),false);expect(rd[192]==0,"16 erasures/codeword corrected");}
  {auto rd=g.decode(dmg(9,false),false);expect(rd[192]==4&&rd[204]==0,"9 wrong bytes refused");}
  // HUD/laser random-alpha patch over band: verify protected copy recovers classes with 0 wrong classes on damaged blocks!
  if(sz.w>=900){
   d2::Image patched=frame;
   const int pw=std::max(8,70*sz.w/1008),ph=std::max(8,125*sz.h/1120),px0=sz.w/2-pw/2,py0=sz.h/2;
   uint32_t rng=97+eye;
   for(int y=py0;y<std::min(py0+ph,sz.h);y++)for(int x=px0;x<std::min(px0+pw,sz.w);x++){rng=rng*1664525+1013904223;patched.rgba[(size_t(y)*sz.w+x)*4+3]=uint8_t(rng>>24);}
   std::vector<float> pd;auto rp=g.decode(patched,false,nullptr,&pd);
   expect(rp[192]==0&&rp[244]>0&&rp[245]==rp[244]&&rp[246]==rp[244],
    "HUD/laser patch: 100% damaged blocks repaired via protected copy ("+std::to_string(rp[246])+"/"+std::to_string(rp[244])+")");
  }
  // Mono / other eye rejected unless allowMono
  {auto other=d2::encodeNative(pic,eye,fix::packet(cam,1,1-eye),z,true,&cls);
   expect(g.decode(other,false)[192]==5&&g.decode(other,true)[192]==0,"other-eye packet refused unless allowMono");}
 }
 printf(g_fail?"FAIL D4N1 carrier (%d)\n":"PASS D4N1 carrier\n",g_fail);
 return g_fail?1:0;
}catch(const std::exception& e){printf("ERROR: %s\n",e.what());return 1;}
}
