// native-eye-3 alpha statistics: per region (z = 0 the picture rectangle, 1 the whole texture) a strided grid of the eye
// texture's alpha is classified. Output (RWByteAddressBuffer, 12 uints per region): samples, carrier symbols
// (alpha % 16 == 8, the avatar's 4-bit symbols 8 + 16 v), alpha == 255, alpha == 0, then a 256-bit presence mask of the levels seen.
cbuffer Region:register(b0){uint4 rect[2];uint4 misc;} // rect: x, y, w, h; misc: array slice, grid step
Texture2DArray<float4> Source:register(t0);
RWByteAddressBuffer Stats:register(u0);
groupshared uint counts[4];
groupshared uint mask[8];
[numthreads(8,8,1)] void alphaStats(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint index:SV_GroupIndex){
 if(index<4)counts[index]=0;
 if(index<8)mask[index]=0;
 GroupMemoryBarrierWithGroupSync();
 const uint4 area=rect[group.z];
 const uint x=id.x*misc.y,y=id.y*misc.y;
 if(x<area.z&&y<area.w){
  const uint a=uint(round(saturate(Source.Load(int4(int(area.x+x),int(area.y+y),int(misc.x),0)).a)*255.0));
  uint old;
  InterlockedAdd(counts[0],1,old);
  if((a&15)==8)InterlockedAdd(counts[1],1,old);
  if(a==255)InterlockedAdd(counts[2],1,old);
  if(a==0)InterlockedAdd(counts[3],1,old);
  InterlockedOr(mask[a>>5],1u<<(a&31),old);
 }
 GroupMemoryBarrierWithGroupSync();
 const uint base=group.z*48;
 uint old2;
 if(index<4){if(counts[index])Stats.InterlockedAdd(base+index*4,counts[index],old2);}
 else if(index<12){if(mask[index-4])Stats.InterlockedOr(base+index*4,mask[index-4],old2);}
}
