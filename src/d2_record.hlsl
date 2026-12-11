// Record button: shrink a picture to the video size. Box filter over the source footprint of each output pixel (up to
// 4x4 bilinear taps), written in BGRA byte order into an RGBA8 texture so the launcher can hand rows straight to the
// encoder. shrinkArray: the bridge's record texture (slice 0); shrink2D: SteamVR's mirror texture in the launcher.
cbuffer Shrink : register(b0) {
 uint4 OutSize;   // x, y: output size
 float4 SrcRect;  // source rectangle in source pixels (x, y, w, h)
 uint4 Flags;     // x: flip rows; y: the source view decodes sRGB (encode back); z, w unused
};
Texture2DArray<float4> InArray : register(t0);
Texture2D<float4> In2D : register(t1);
RWTexture2D<float4> Output : register(u0);
SamplerState ClampLinear : register(s0);
float3 Encode(float3 c){c=saturate(c);return c<=.0031308?c*12.92:1.055*pow(c,1/2.4)-.055;}
float2 SourceSize(bool array){uint w,h,n;if(array){InArray.GetDimensions(w,h,n);}else{In2D.GetDimensions(w,h);}return float2(w,h);}
void Shrink(uint3 id,bool array){
 if(any(id.xy>=OutSize.xy))return;
 float2 size=SourceSize(array),scale=SrcRect.zw/float2(OutSize.xy);
 uint2 taps=clamp(uint2(ceil(scale)),1,4);
 uint2 o=id.xy;if(Flags.x!=0)o.y=OutSize.y-1-o.y;
 float3 sum=0;
 [loop]for(uint y=0;y<taps.y;y++)[loop]for(uint x=0;x<taps.x;x++){
  float2 p=SrcRect.xy+(float2(o)+(float2(x,y)+.5)/float2(taps))*scale;
  float2 uv=p/size;
  sum+=array?InArray.SampleLevel(ClampLinear,float3(uv,0),0).rgb:In2D.SampleLevel(ClampLinear,uv,0).rgb;
 }
 float3 c=sum/float(taps.x*taps.y);
 if(Flags.y!=0)c=Encode(c);
 Output[id.xy]=float4(saturate(c.bgr),1);
}
[numthreads(8,8,1)]
void shrinkArray(uint3 id:SV_DispatchThreadID){Shrink(id,true);}
[numthreads(8,8,1)]
void shrink2D(uint3 id:SV_DispatchThreadID){Shrink(id,false);}
