// v11 UI passthrough, DLSS side: VRChat draws its menus (and anything else after the carrier) into
// the eye over the carrier's source image. Those pixels are not source pixels: decoded as source
// they reach DLSS at the wrong place and size (the "duplicated UI"). Under the overlay mask the
// DLSS input keeps the last clean source instead, reprojected for head rotation, so the scene
// behind a menu stays where it was; presentation then shows the menu itself from the eye texture.
cbuffer Clean:register(b0){
 float4 G[3];   // current source pixel -> previous source pixel (homogeneous, rotation only)
 uint4 Rect;    // carrier image origin in the eye snapshot (x, y), flipped, eye height
 uint4 Size;    // source width, height, previous clean frame present, 0
};
Texture2DArray<float4> Current:register(t0);   // decoded source (this accepted frame)
Texture2DArray<float> Mask:register(t1);       // overlay mask, eye snapshot coordinates
Texture2DArray<float4> Previous:register(t2);  // last clean source
RWTexture2DArray<unorm float4> Out:register(u0);
SamplerState ClampLinear:register(s0);
[numthreads(8,8,1)]
void clean(uint3 id:SV_DispatchThreadID){
 if(any(id.xy>=Size.xy))return;
 float4 c=Current.Load(int4(id.xy,0,0));
 uint ey=Rect.y+id.y;if(Rect.z!=0)ey=Rect.w-1-ey;
 float m=Mask.Load(int4(Rect.x+id.x,ey,0,0));
 if(m>0&&Size.z!=0){
  float3 q=mul(float3x3(G[0].xyz,G[1].xyz,G[2].xyz),float3(float2(id.xy)+.5,1));
  if(q.z>1e-6){float4 prior=Previous.SampleLevel(ClampLinear,float3(q.xy/q.z/float2(Size.xy),0),0);c.rgb=lerp(c.rgb,prior.rgb,saturate(m));}
 }
 Out[uint3(id.xy,0)]=float4(c.rgb,1);
}
