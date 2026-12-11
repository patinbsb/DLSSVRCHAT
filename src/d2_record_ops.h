#pragma once
// Record button: the bridge's operations (state and the reasoning in d2_record.h). Included by d2_entry.cpp after
// dispatch; everything runs on the compositor's thread under the bridge's mutex.
namespace d2rec {
struct ShrinkCb{UINT out[4];float src[4];UINT flags[4];};
inline double angleOf(const d2::M3& m){
 double a[3][3];for(int r=0;r<3;r++)for(int c=0;c<3;c++)a[r][c]=m.at(r,c);
 double v[3];d2j::rotationVector(d2j::fromMatrix(a),v);return std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
}
// A frame of the left eye was accepted (a new picture): find the jitter it was rendered with.
inline void accepted(Host& h,const d2::Packet& eye,double now){
 auto& r=h.rec;
 // (2026-12-01: every new frame's arrival, for the video's fps and frame-time graph)
 if(r.on&&r.shared){r.shared->vrFrameQpc[r.shared->vrFrames%kD2RFrameRing]=now;MemoryBarrier();r.shared->vrFrames=r.shared->vrFrames+1;}if(!r.on){r.haveJitter=false;r.past.clear();return;}
 int64_t slot=0;double px=0,py=0;D2JAngles angles{};
 const int pattern=link.pattern();
 if(pattern<0||!link.jitter(0,px,py,angles,slot)){r.haveJitter=false;r.past.clear();return;} // no jitter driven now
 const double t=std::isfinite(eye.time)&&eye.time>0?double(eye.time):now;
 if(!r.past.empty()&&(t<=r.past.back().time||t-r.past.back().time>.25))r.past.clear();
 constexpr int kCandidates=5;d2::M3 rotation[kCandidates];double cx[kCandidates],cy[kCandidates];
 for(int k=0;k<kCandidates;k++){d2j::patternOffset(pattern,slot-k,cx[k],cy[k]);rotation[k]=d2::rotation(d2u::withoutJitter(eye,h.cant.eye[0],cx[k],cy[k],angles.x,angles.y));}
 int best=std::clamp(r.lastOffset,0,kCandidates-1);
 if(r.past.size()>=2){
  const auto& p0=r.past[r.past.size()-2];const auto& p1=r.past.back();const double dt1=p1.time-p0.time,dt2=t-p1.time;
  if(dt1>1e-4){
   d2::M3 delta=d2::multiply(p1.rotation,d2u::transpose(p0.rotation));double a[3][3];for(int i=0;i<3;i++)for(int j=0;j<3;j++)a[i][j]=delta.at(i,j);
   double v[3];d2j::rotationVector(d2j::fromMatrix(a),v);const double s=dt2/dt1;
   d2::M3 predicted=d2::multiply(d2u::matrix(d2j::fromRotationVector(v[0]*s,v[1]*s,v[2]*s)),p1.rotation);
   double least=1e9;for(int k=0;k<kCandidates;k++){double e=angleOf(d2::multiply(rotation[k],d2u::transpose(predicted)));if(e<least){least=e;best=k;}}
  }
 }
 r.lastOffset=best;r.px=cx[best];r.py=cy[best];r.angles=angles;r.haveJitter=true;
 r.past.push_back({rotation[best],t});while(r.past.size()>3)r.past.pop_front();
}
inline void sizes(Host& h,::d2rec::State& r,UINT proxyW,UINT proxyH){
 UINT height=UINT(std::clamp(r.height,240,int(kD2RMaxH)))&~1u;
 UINT width=UINT(std::lround(double(proxyW)*height/std::max(proxyH,1u)))&~3u;
 if(width>kD2RMaxW){width=kD2RMaxW;height=UINT(std::lround(double(proxyH)*width/std::max(proxyW,1u)))&~1u;}
 const UINT factor=proxyH>=2*height&&proxyW>=2*width?2:1;
 if(r.w==width&&r.h==height&&r.bigW==width*factor&&r.bigH==height*factor&&r.proxyW==proxyW&&r.proxyH==proxyH&&r.big)return;
 r.w=width;r.h=height;r.bigW=width*factor;r.bigH=height*factor;r.proxyW=proxyW;r.proxyH=proxyH;
 texture(h,int(r.bigW),int(r.bigH),DXGI_FORMAT_R8G8B8A8_UNORM,r.big,r.bigView,&r.bigUav);
 D3D11_TEXTURE2D_DESC d{};d.Width=r.w;d.Height=r.h;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
 ck(h.dev->CreateTexture2D(&d,nullptr,r.video.ReleaseAndGetAddressOf()),"Record video texture");
 D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=d.Format;u.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;ck(h.dev->CreateUnorderedAccessView(r.video.Get(),&u,r.videoUav.ReleaseAndGetAddressOf()),"Record video view");
 for(auto& s:r.stage){
  D3D11_TEXTURE2D_DESC sd=d;sd.BindFlags=0;sd.Usage=D3D11_USAGE_STAGING;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
  ck(h.dev->CreateTexture2D(&sd,nullptr,s.texture.ReleaseAndGetAddressOf()),"Record staging texture");
  D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};ck(h.dev->CreateQuery(&q,s.done.ReleaseAndGetAddressOf()),"Record query");s.pending=false;s.w=r.w;s.h=r.h;
 }
 if(!r.shrink)ck(h.dev->CreateComputeShader(g_d2r_shrinkArray,sizeof(g_d2r_shrinkArray),nullptr,&r.shrink),"Record shrink shader");
 if(!r.constants){D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(ShrinkCb);b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ck(h.dev->CreateBuffer(&b,nullptr,&r.constants),"Record constants");}
}
// Finished read-backs go to the shared ring (never waits for the GPU).
inline void poll(Host& h,int selected){
 auto& r=h.rec;
 for(auto& s:r.stage){
  if(!s.pending)continue;
  if(h.context->GetData(s.done.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)continue;
  D3D11_MAPPED_SUBRESOURCE m{};if(FAILED(h.context->Map(s.texture.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m)))continue;
  s.pending=false;
  if(r.shared&&s.w<=kD2RMaxW&&s.h<=kD2RMaxH){
   auto& slot=r.shared->slot[r.shared->written%kD2RSlots];
   InterlockedIncrement(&slot.seq);MemoryBarrier();
   slot.width=s.w;slot.height=s.h;slot.mode=uint32_t(selected);slot.qpc=s.qpc;slot.frame=r.frames;
   for(UINT y=0;y<s.h;y++)memcpy(slot.pixels+size_t(y)*s.w*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,size_t(s.w)*4);
   MemoryBarrier();InterlockedIncrement(&slot.seq);
   // (2026-12-01, offline D2_RECORD_DUMP=<dir>: the first 64 pictures as BGRA files, rec-<n>-<w>x<h>.bgra, to check them by eye)
   {static wchar_t dir[512]{};static const bool dump=GetEnvironmentVariableW(L"D2_RECORD_DUMP",dir,512)!=0;
    if(dump&&r.frames<64){wchar_t name[700];swprintf(name,700,L"%ls\\rec-%03llu-%ux%u.bgra",dir,(unsigned long long)r.frames,s.w,s.h);if(FILE* f=_wfopen(name,L"wb")){fwrite(slot.pixels,1,size_t(s.w)*s.h*4,f);fclose(f);}}}
   r.shared->written=r.shared->written+1;r.shared->heartbeatQpc=d2jQpcSeconds();r.frames++;
  }
  h.context->Unmap(s.texture.Get(),0);
 }
}
// At each draw of the left eye's stream: read back what the record warps of the previous ticks made, once per
// compositor tick and only after a new frame (twice, so a frame first drawn a tick late is not missed).
inline void tick(Host& h,Slot& s,int selected){
 auto& r=h.rec;
 if(!r.on){r.drawn=false;return;}
 if(!r.shared){double now=d2jQpcSeconds();if(now-r.openTried>1){r.openTried=now;r.shared=d2rOpen(r.map);}}
 poll(h,selected);
 if(s.eye!=0||link.ticks==r.lastTick)return;
 r.lastTick=link.ticks;
 if(r.seq!=r.copiedSeq){r.copiedSeq=r.seq;r.copiesLeft=2;}
 const double now=d2jQpcSeconds();
 if(!r.drawn||!r.video||(r.copiesLeft<=0&&now-r.copiedAt<.1))return;
 ::d2rec::State::Stage* free=nullptr;for(auto& one:r.stage)if(!one.pending){free=&one;break;}
 if(!free){r.drops++;return;}
 if(r.copiesLeft>0)r.copiesLeft--;r.copiedAt=now;
 {SavedState state(h.context.Get());auto c=h.context.Get();
  ShrinkCb cb{{r.w,r.h,0,0},{0,0,float(r.bigW),float(r.bigH)},{r.flip?1u:0u,0,0,0}};
  c->UpdateSubresource(r.constants.Get(),0,nullptr,&cb,0,0);auto constants=r.constants.Get();auto sampler=h.sampler.Get();auto view=r.bigView.Get();auto uav=r.videoUav.Get();
  ID3D11ShaderResourceView* none=nullptr;c->CSSetShaderResources(0,1,&none);
  c->CSSetShader(r.shrink.Get(),nullptr,0);c->CSSetConstantBuffers(0,1,&constants);c->CSSetSamplers(0,1,&sampler);c->CSSetShaderResources(0,1,&view);c->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
  c->Dispatch((r.w+7)/8,(r.h+7)/8,1);
  c->CSSetShaderResources(0,1,&none);
  ID3D11UnorderedAccessView* noUav=nullptr;c->CSSetUnorderedAccessViews(0,1,&noUav,nullptr);}
 h.context->CopyResource(free->texture.Get(),r.video.Get());h.context->End(free->done.Get());free->pending=true;free->qpc=now;free->w=r.w;free->h=r.h;
}
// After the compositor's warp of the left eye: the same warp into the record texture with the render frame's jitter
// removed (U_r instead of U_d), scaled to the record size by the pre-transform.
inline void warp(Host& h,Slot& s,const VbDlssDesc& d,ID3D11ShaderResourceView* input,const Cb& cb,Slot* post){
 auto& r=h.rec;
 if(!r.on||s.eye!=0||!h.haveEye[0]||!d.outW||!d.outH)return;
 if(r.drawn&&s.acceptedSequence==r.copiedSeq&&r.copiesLeft<=0&&d2jQpcSeconds()-r.copiedAt<.09)return;
 const auto saved=h.uj;
 try{
  sizes(h,r,d.outW,d.outH);
  d2::M3 u=d2u::identity();
  if(r.haveJitter){u=d2u::homography(h.eyePacket[0],int(d.outW),int(d.outH),h.cant.eye[0],r.px,r.py,r.angles.x,r.angles.y);if(s.physFlip)u=d2u::flipRows(u,int(d.outH));}
  const d2::M3 scale{{double(d.outW)/r.bigW,0,0,0,double(d.outH)/r.bigH,0,0,0,1}};
  const d2::M3 m=d2::multiply(u,scale);
  h.uj.active=true;for(int i=0;i<3;i++)for(int k=0;k<3;k++)h.uj.m[i][k]=float(m.at(i,k));h.uj.m[2][3]=1;
  Cb record=cb;record.out[0]=record.out[1]=0;record.sizes[3]=0;record.debug[1]|=2u;record.debug[2]=d.outW;record.debug[3]=d.outH; /* (2026-12-01, d2_warp.hlsl OutSz: P addresses the proxy, d.outW x d.outH, not the record texture) */
  {static const bool keep=GetEnvironmentVariableW(L"D2_RECORD_NO_BLACK",nullptr,0)!=0;if(!keep)record.debug[1]|=4u;} /* (bit 2: the hidden area black; offline D2_RECORD_NO_BLACK leaves it) */ /* (2026-12-01: the hidden area black, d2_warp.hlsl; P is in the proxy's pixels, d.outW x d.outH, not the record texture's) */
  dispatch(h,input,r.bigUav.Get(),record,post,r.bigW,r.bigH);
  h.uj=saved;
  r.drawn=true;r.flip=s.physFlip;r.seq=s.acceptedSequence;
 }catch(...){h.uj=saved;r.drawn=false;}
}
}
