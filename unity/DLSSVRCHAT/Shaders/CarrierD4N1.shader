Shader "DLSSVRCHAT/Carrier D4N1" {
 // DLSSVRCHAT D4N1 native eye carrier.
 // Single pass, ColorMask A, queue 5000. Encodes camera matrices, foveated depth, 2-bit surface
 // classes (world / own body / mirror / transparent-UI), and RS(255,239) protected metadata in alpha.
 Properties {
  [HideInInspector] _RsMultiply("GF multiplication", 2D) = "black" {}
  [HideInInspector] _RsParity("RS parity coefficients", 2D) = "black" {}
  [HideInInspector] _TestEye("Editor mono test eye", Float) = -1
 }
 SubShader {
  Tags { "Queue"="Overlay+1000" "DisableBatching"="True" "IgnoreProjector"="True" }
  GrabPass { "_D3MirrorGrab" }
  Pass {
   Cull Off ZWrite Off ZTest Always Blend Off ColorMask A
   CGPROGRAM
   #pragma target 4.5
   #pragma vertex vert
   #pragma fragment frag
   #pragma multi_compile_instancing
   #include "UnityCG.cginc"
   #include "CameraPacket.cginc"

   sampler2D _RsMultiply, _RsParity;
   float _TestEye;

   #if defined(UNITY_STEREO_INSTANCING_ENABLED) || defined(UNITY_STEREO_MULTIVIEW_ENABLED)
   Texture2DArray<float> _CameraDepthTexture;
   #define NATIVE_DEPTH_ARRAY 1
   #else
   Texture2D<float> _CameraDepthTexture;
   #define NATIVE_DEPTH_ARRAY 0
   #endif

   #if NATIVE_DEPTH_ARRAY
   Texture2DArray<float4> _D3MirrorGrab;
   #define GRAB(p,e) _D3MirrorGrab.Load(int4(p,e,0))
   #else
   Texture2D<float4> _D3MirrorGrab;
   #define GRAB(p,e) _D3MirrorGrab.Load(int3(p,0))
   #endif

   #define N_MAGIC 0x314E3444u
   #define N_EXT_MAGIC 0x31583444u
   #define N_BOOT  128u
   #define N_WORDS 2u
   #define N_BYTES 320u
   #define N_EXT_BYTES 352u
   #define N_DEPTH 1020u

   struct V { float4 vertex : POSITION; UNITY_VERTEX_INPUT_INSTANCE_ID };
   struct F {
    float4 pos : SV_POSITION;
    float2 uv : TEXCOORD0;
    nointerpolation uint4 geo : TEXCOORD1;
    nointerpolation uint4 fov : TEXCOORD2;
    nointerpolation uint4 lay : TEXCOORD3;
    nointerpolation uint4 boot : TEXCOORD4;
    nointerpolation uint4 starts[4] : TEXCOORD5;
    UNITY_VERTEX_OUTPUT_STEREO
   };

   uint BandWidth(uint w, uint b) {
    uint k = min(b, 15u - b);
    uint units = k == 0 ? 400u : (k == 1 ? 540u : (k == 2 ? 620u : (k == 3 ? 700u : (k == 4 ? 770u : (k == 5 ? 830u : 850u)))));
    return (w * units / 1000u) & ~1u;
   }
   uint BandY(uint h, uint b) { uint margin = h / 20u; return margin + (b * (h - 2u * margin) + 15u) / 16u; }
   uint BandCapacity(uint w, uint h) {
    uint count = 0;
    [unroll] for (uint b = 0; b < 16; b++) count += BandWidth(w, b) * (BandY(h, b + 1) - BandY(h, b));
    return count;
   }

   uint Geometry(uint2 screen, uint capacity, out uint4 geo, out uint4 fov) {
    geo = 0; fov = 0;
    if (screen.x < 256u || screen.y < 64u) return 1u;
    if (capacity < 3u * N_BOOT + N_DEPTH + 5u) return 2u;
    uint maxBlocks = (capacity - 3u * N_BOOT - N_DEPTH) / 5u;
    uint ow = (screen.x + 3u) / 4u, oh = (screen.y + 3u) / 4u;
    static const uint margins[5] = { 225u, 250u, 300u, 350u, 500u };
    [unroll] for (uint mi = 0; mi < 5; mi++) {
     uint m = margins[mi];
     uint fx0 = (ow * m) / 1000u, fx1 = ow - fx0; if (fx1 <= fx0) { fx0 = 0u; fx1 = 0u; }
     uint fy0 = (oh * m) / 1000u, fy1 = oh - fy0; if (fy1 <= fy0) { fy0 = 0u; fy1 = 0u; }
     uint nf = 4u * (fx1 - fx0) * (fy1 - fy0);
     uint no = ow * oh - (fx1 - fx0) * (fy1 - fy0);
     if (nf + no <= maxBlocks) {
      geo = uint4(ow, oh, nf, 0u);
      fov = uint4(fx0, fy0, fx1, fy1);
      return 0u;
     }
    }
    return 3u;
   }

   bool Eye(out uint eye) {
    #if defined(USING_STEREO_MATRICES)
    eye = (uint)unity_StereoEyeIndex;
    return _VRChatMirrorMode == 0 && _VRChatCameraMode == 0;
    #else
    eye = (uint)max(_TestEye, 0);
    return _TestEye > -.5 && _VRChatMirrorMode == 0 && _VRChatCameraMode == 0;
    #endif
   }
   uint2 Screen() { return (uint2)round(_ScreenParams.xy); }

   F vert(V v) {
    F o; UNITY_SETUP_INSTANCE_ID(v); UNITY_INITIALIZE_OUTPUT(F, o); UNITY_INITIALIZE_VERTEX_OUTPUT_STEREO(o);
    o.pos = float4(v.vertex.xy, 0, 1); o.uv = v.vertex.xy * .5 + .5;
    bool mirror = _VRChatMirrorMode != 0 && _VRChatCameraMode == 0;
    uint eye; if (!Eye(eye) && !mirror) { o.pos = float4(-2, -2, 0, 1); return o; }
    if (mirror) { o.geo = uint4(0, 0, 0, 99u); o.lay = uint4(Screen(), 0, 0); return o; }
    uint2 screen = Screen(); uint capacity = BandCapacity(screen.x, screen.y);
    uint4 geo, fov; uint reason = Geometry(screen, capacity, geo, fov); geo.w = reason;
    uint margin = screen.y / 20u; o.geo = geo; o.fov = fov; o.lay = uint4(screen, margin, screen.y - 2u * margin);
    o.boot = uint4(capacity, ((capacity * 0u / 3u) / 2u) * 2u, ((capacity * 1u / 3u) / 2u) * 2u, ((capacity * 2u / 3u) / 2u) * 2u);
    uint n = 0;
    [unroll] for (uint b = 0; b < 16; b++) { o.starts[b / 4u][b % 4u] = n; n += BandWidth(screen.x, b) * (BandY(screen.y, b + 1) - BandY(screen.y, b)); }
    return o;
   }

   bool DoubleWide(float ew) { return NATIVE_DEPTH_ARRAY == 0 && _CameraDepthTexture_TexelSize.z >= 1.5 * ew; }
   bool DepthExists(float ew) { return abs(_CameraDepthTexture_TexelSize.z - ew) < .5 || DoubleWide(ew); }
   float RawDepth(uint2 texel, uint eye, uint ew) {
    #if NATIVE_DEPTH_ARRAY
    return _CameraDepthTexture.Load(int4(texel, eye, 0));
    #else
    if (DoubleWide((float)ew)) texel.x += eye * ew;
    return _CameraDepthTexture.Load(int3(texel, 0));
    #endif
   }

   uint TotalBlocks(uint4 geo, uint4 fov) {
    uint no = geo.x * geo.y - (fov.z - fov.x) * (fov.w - fov.y);
    return geo.z + no;
   }
   uint Header(uint n, uint eye, uint2 screen, uint4 geo, uint4 fov, uint capacity) {
    if (n == 0) return N_MAGIC;
    if (n == 1) return 1u;
    if (n == 2) return eye;
    if (n == 3) return screen.x;
    if (n == 4) return screen.y;
    if (n == 5) return capacity;
    if (n == 6) return geo.x;
    if (n == 7) return geo.y;
    if (n == 8) return (fov.x & 0xffffu) | ((fov.y & 0xffffu) << 16);
    if (n == 9) return DepthExists((float)screen.x) ? 1u : 0u;
    if (n == 10) return (fov.z & 0xffffu) | ((fov.w & 0xffffu) << 16);
    if (n == 11) return TotalBlocks(geo, fov);
    return 0u;
   }
   uint ExtWord(uint idx) {
    if (idx == 0u) return N_EXT_MAGIC;
    if (idx == 1u) { float s = length(float3(unity_ObjectToWorld._m01, unity_ObjectToWorld._m11, unity_ObjectToWorld._m21)); return asuint(s > 0.0 ? s : 1.0); }
    if (idx == 2u) return asuint(_ProjectionParams.y);
    if (idx == 3u) return asuint(_ProjectionParams.z);
    if (idx == 4u) return 180u;
    return 0u;
   }
   uint ExtHash() { uint h = 2166136261u; [loop] for (uint k = 0u; k < 7u; k++) h = (h ^ ExtWord(k)) * 16777619u; return h; }
   uint MetadataByte(uint n, uint eye, uint2 screen, uint4 geo, uint4 fov, uint capacity) {
    uint shift = (n % 4u) * 8u, w = 0;
    if (n < 64u) {
     uint word = n / 4u;
     if (word == 15u) { w = 2166136261u; [loop] for (uint k = 0; k < 15; k++) w = (w ^ Header(k, eye, screen, geo, fov, capacity)) * 16777619u; }
     else w = Header(word, eye, screen, geo, fov, capacity);
    } else if (n < 320u) {
     uint word = (n - 64u) / 4u; w = word == 63u ? KdcHash() : KdcWord(word);
    } else if (n < N_EXT_BYTES) {
     uint word = (n - 320u) / 4u; w = word == 7u ? ExtHash() : ExtWord(word);
    }
    return (w >> shift) & 255u;
   }

   #define MIRROR_SYMBOL0 239u
   float MirrorLinearDepth(uint2 q, uint eye, float2 size) {
    float raw = RawDepth(q, eye, (uint)size.x); float4x4 P = UNITY_MATRIX_P;
    float2 ndc = float2((q.x + .5) / size.x * 2 - 1, 1 - (q.y + .5) / size.y * 2);
    float2 r = float2(ndc.x + P[0][2], ndc.y + P[1][2]); float det = P[0][0] * P[1][1] - P[0][1] * P[1][0];
    float a = (r.x * P[1][1] - P[0][1] * r.y) / det, b = (P[0][0] * r.y - P[1][0] * r.x) / det;
    return P[2][3] / (raw - P[2][0] * a - P[2][1] * b + P[2][2]);
   }
   float MirrorAlpha(F i) {
    uint e = 0;
    #if defined(USING_STEREO_MATRICES)
    e = (uint)unity_StereoEyeIndex;
    #endif
    float own = GRAB((uint2)floor(i.pos.xy), e).a;
    if (own * 255 < MIRROR_SYMBOL0 - .5) return own;
    float2 size = _ScreenParams.xy; uint2 c = min((uint2)floor(i.pos.xy / size * 128), 127u); uint2 b = c / 2u;
    uint2 q = min((uint2)floor((float2)(b * 2u + 1u) / 128.0 * size), (uint2)size - 1u);
    float z = DepthExists(size.x) ? MirrorLinearDepth(q, e, size) : 0;
    uint code = (z > 0 && isfinite(z)) ? (uint)clamp(round(log2(z / .05) / log2(20000.0) * 4094) + 1, 1, 4095) : 0u;
    uint n0 = code & 15u, n1 = (code >> 4) & 15u, n2 = (code >> 8) & 15u, chk = (n0 + n1 + n2 + b.x + b.y) & 15u;
    uint k = (c.y % 2u) * 2u + (c.x % 2u);
    return (MIRROR_SYMBOL0 + (k == 0u ? n0 : (k == 1u ? n1 : (k == 2u ? n2 : chk)))) / 255.0;
   }

   bool MirrorSymbol(uint a) { return a >= MIRROR_SYMBOL0 && a <= MIRROR_SYMBOL0 + 15u; }
   uint GrabNibble(uint2 p, uint eye) { uint a = (uint)round(GRAB(p, eye).a * 255); return MirrorSymbol(a) ? a - MIRROR_SYMBOL0 : 16u; }
   uint MirrorCode(uint2 t, uint ox, uint eye, uint2 screen, uint flip) {
    uint2 c = min(t * 128u / screen, 127u); if (flip != 0u) c.y = 127u - c.y; uint2 b = c / 2u; uint n[4];
    [unroll] for (uint k = 0; k < 4; k++) {
     uint2 cc = b * 2u + uint2(k % 2u, k / 2u); uint yy = flip != 0u ? 127u - cc.y : cc.y;
     uint2 p = uint2(min((uint)((cc.x + .5) / 128.0 * screen.x), screen.x - 1u) + ox, min((uint)((yy + .5) / 128.0 * screen.y), screen.y - 1u));
     n[k] = GrabNibble(p, eye);
    }
    if (n[0] > 15u || n[1] > 15u || n[2] > 15u || n[3] > 15u || ((n[0] + n[1] + n[2] + b.x + b.y) & 15u) != n[3]) return 0u;
    return n[0] | (n[1] << 4) | (n[2] << 8);
   }

   void PixelSample(uint2 target, bool flipped, uint ox, uint eye, uint2 screen, bool hasDepth, out float z, out uint cls) {
    uint2 t = min(target, screen - 1u);
    uint2 texel = uint2(t.x, flipped ? screen.y - 1u - t.y : t.y);
    float glass = hasDepth ? max(LinearEyeDepth(RawDepth(texel, eye, screen.x)), 0) : 0;
    uint a = (uint)round(GRAB(uint2(texel.x + ox, texel.y), eye).a * 255);
    cls = a == 4u ? 0u : (a == 2u ? 1u : 3u); z = glass;
    if (MirrorSymbol(a)) {
     uint m = MirrorCode(texel, ox, eye, screen, 0u); if (m == 0u) m = MirrorCode(texel, ox, eye, screen, 1u);
     if (m != 0u) { cls = 2u; z = .05 * exp2((float)(m - 1u) / 4094.0 * log2(20000.0)); } else cls = 3u;
    }
   }

   uint DepthCode13(float z) { return (z > 0 && isfinite(z)) ? (uint)clamp(round(log2(clamp(z, .05, 1000.) / .05) / log2(20000.0) * 8190) + 1, 1, 8191) : 0u; }
   uint DepthCode9(float z) { return (z > 0 && isfinite(z)) ? (uint)clamp(round(log2(clamp(z, .05, 1000.) / .05) / log2(20000.0) * 510) + 1, 1, 511) : 0u; }
   uint BlockClass(uint v) { return (v & 0x8000u) != 0u ? ((v >> 9) & 3u) : ((v >> 13) & 3u); }
   uint BlockMode(uint v) { return (v >> 15) & 1u; }

   uint PackFovea2x2(uint2 base, bool flipped, uint ox, uint eye, uint2 screen, bool hasDepth) {
    float zs[4]; uint cs[4];
    PixelSample(base + uint2(0, 0), flipped, ox, eye, screen, hasDepth, zs[0], cs[0]);
    PixelSample(base + uint2(1, 0), flipped, ox, eye, screen, hasDepth, zs[1], cs[1]);
    PixelSample(base + uint2(0, 1), flipped, ox, eye, screen, hasDepth, zs[2], cs[2]);
    PixelSample(base + uint2(1, 1), flipped, ox, eye, screen, hasDepth, zs[3], cs[3]);
    bool diffClass = false, anyValid = false, anyInvalid = false, hasOwn = false, hasMir = false;
    float zMin = 1e30, zMax = 0;
    [unroll] for (uint k = 0; k < 4; k++) {
     if (cs[k] != cs[0]) diffClass = true;
     if (cs[k] == 1u) hasOwn = true;
     if (cs[k] == 2u) hasMir = true;
     if (zs[k] > 0 && isfinite(zs[k])) { anyValid = true; zMin = min(zMin, zs[k]); zMax = max(zMax, zs[k]); } else anyInvalid = true;
    }
    bool isEdge = diffClass || (anyValid && anyInvalid) || (anyValid && zMax > zMin * 1.15);
    if (isEdge) {
     uint mask = 0;
     if (hasOwn && diffClass) {
      [unroll] for (uint k = 0; k < 4; k++) if (cs[k] == 1u) mask |= (1u << k);
     } else if (hasMir && diffClass) {
      float zMir = 1e30, zOth = 1e30;
      [unroll] for (uint k = 0; k < 4; k++) if (zs[k] > 0 && isfinite(zs[k])) { if (cs[k] == 2u) zMir = min(zMir, zs[k]); else zOth = min(zOth, zs[k]); }
      bool mirFg = zMir <= zOth;
      [unroll] for (uint k = 0; k < 4; k++) if ((cs[k] == 2u) == mirFg) mask |= (1u << k);
     } else if (anyValid) {
      float zMid = anyInvalid ? 1e20 : sqrt(zMin * zMax);
      [unroll] for (uint k = 0; k < 4; k++) if (zs[k] > 0 && isfinite(zs[k]) && zs[k] <= zMid) mask |= (1u << k);
     }
     if (mask != 0u && mask != 15u) {
      float zFg = 1e30; uint clsFg = 0;
      [unroll] for (uint k = 0; k < 4; k++) if ((mask & (1u << k)) != 0u) {
       float zk = (zs[k] > 0 && isfinite(zs[k])) ? zs[k] : 0;
       if (zk > 0 && zk < zFg) { zFg = zk; clsFg = cs[k] & 3u; } else if (zFg >= 1e29) clsFg = cs[k] & 3u;
      }
      return (DepthCode9(zFg < 1e29 ? zFg : 0) & 0x1ffu) | ((clsFg & 3u) << 9) | ((mask & 15u) << 11) | 0x8000u;
     }
    }
    return (DepthCode13(zs[0]) & 0x1fffu) | ((cs[0] & 3u) << 13);
   }

   float FillAlpha(uint2 p) { return (8 + 16 * ((p.x * 3u + p.y * 5u) & 15u)) / 255.0; }
   float BeaconAlpha(uint2 p, uint reason, uint eye) {
    uint k = p.x % 32u, sx = asuint(_ScreenParams.x), sy = asuint(_ScreenParams.y);
    uint sum = 0xB + 0xE + 0xA + 0xC + (reason & 15u) + (eye & 15u);
    [unroll] for (uint j = 0; j < 8; j++) sum += ((sx >> (4u * j)) & 15u) + ((sy >> (4u * j)) & 15u);
    uint v = k == 0 ? 0xBu : (k == 1 ? 0xEu : (k == 2 ? 0xAu : (k == 3 ? 0xCu : (k == 4 ? (reason & 15u) : (k == 5 ? (eye & 15u) :
     (k < 14 ? (sx >> (4u * (k - 6u))) & 15u : (k < 22 ? (sy >> (4u * (k - 14u))) & 15u : (k < 26 ? (sum >> (4u * (k - 22u))) & 15u : ((k & 1u) ? 15u : 0u)))))))));
    return (8 + 16 * v) / 255.0;
   }

   float4 frag(F i) : SV_Target {
    UNITY_SETUP_STEREO_EYE_INDEX_POST_VERTEX(i);
    if (i.geo.w == 99u) return float4(0, 0, 0, MirrorAlpha(i));
    uint eye; if (!Eye(eye)) discard;
    uint2 screen = i.lay.xy; uint4 geo = i.geo, fov = i.fov; uint capacity = i.boot.x;
    uint2 pixel = min((uint2)floor(i.uv * (float2)screen), screen - 1u);
    [branch] if (geo.w != 0u) return float4(0, 0, 0, BeaconAlpha(pixel, geo.w, eye));
    uint margin = i.lay.z, extent = i.lay.w;
    if (pixel.y < margin || pixel.y >= screen.y - margin) return float4(0, 0, 0, FillAlpha(pixel));
    uint band = (pixel.y - margin) * 16u / extent, width = BandWidth(screen.x, band), left = (screen.x - width) / 2u;
    if (pixel.x < left || pixel.x >= left + width) return float4(0, 0, 0, FillAlpha(pixel));
    uint n = i.starts[band / 4u][band % 4u] + (pixel.y - BandY(screen.y, band)) * width + pixel.x - left;
    uint headerIndex = 0, logical = n; bool bootstrap = false;
    [unroll] for (uint copy = 0; copy < 3; copy++) {
     uint anc = i.boot[copy + 1u];
     if (n >= anc && n < anc + N_BOOT) { bootstrap = true; headerIndex = (n - anc) / 2u; }
     if (n >= anc + N_BOOT) logical -= N_BOOT;
    }
    uint shift = (n % 2u) * 4u, bits = 0;
    [branch] if (bootstrap) bits = MetadataByte(headerIndex, eye, screen, geo, fov, capacity);
    else [branch] if (logical < N_DEPTH) {
     uint index = logical / 2u, word = index % N_WORDS, column = index / N_WORDS; shift = (logical % 2u) * 4u;
     [branch] if (column < 239) bits = MetadataByte(word * 239u + column, eye, screen, geo, fov, capacity);
     else {
      uint parity = column - 239u;
      [loop] for (uint k = 0; k < 239; k++) {
       uint byteIndex = word * 239u + k; if (byteIndex >= N_EXT_BYTES) break;
       uint coeff = (uint)round(tex2Dlod(_RsParity, float4((float2(k, parity) + .5) / float2(239, 16), 0, 0)).r * 255);
       uint a = MetadataByte(byteIndex, eye, screen, geo, fov, capacity);
       bits ^= (uint)round(tex2Dlod(_RsMultiply, float4((float2(a, coeff) + .5) / 256.0, 0, 0)).r * 255);
      }
     }
    } else {
     uint S = TotalBlocks(geo, fov), rel = logical - N_DEPTH; bool isCopy = rel >= 4u * S;
     uint bi = isCopy ? rel - 4u * S : rel / 4u, nibble = rel % 4u;
     if (bi >= S) return float4(0, 0, 0, FillAlpha(pixel));
     bool flipped = abs(floor(i.pos.y) - (float)pixel.y) > .5;
     uint ox = (uint)max(floor(i.pos.x) - (float)pixel.x, 0.);
     bool hasDepth = DepthExists((float)screen.x);
     uint ow = geo.x, oh = geo.y, nFovea = geo.z, fx0 = fov.x, fy0 = fov.y, fx1 = fov.z, fy1 = fov.w;
     if (bi < nFovea) {
      uint fw = 2u * (fx1 - fx0);
      uint2 base = uint2(fx0 * 4u + (bi % fw) * 2u, fy0 * 4u + (bi / fw) * 2u);
      bits = PackFovea2x2(base, flipped, ox, eye, screen, hasDepth);
     } else {
      uint k = bi - nFovea, nTop = fy0 * ow, nLeft = (fy1 - fy0) * fx0, nRight = (fy1 - fy0) * (ow - fx1);
      uint oxb = 0, oyb = 0;
      if (k < nTop) { oxb = k % ow; oyb = k / ow; }
      else if (k < nTop + nLeft) { uint t = k - nTop; oxb = t % fx0; oyb = fy0 + t / fx0; }
      else if (k < nTop + nLeft + nRight) { uint t = k - nTop - nLeft; oxb = fx1 + t % (ow - fx1); oyb = fy0 + t / (ow - fx1); }
      else { uint t = k - nTop - nLeft - nRight; oxb = t % ow; oyb = fy1 + t / ow; }
      uint2 target = uint2(min(oxb * 4u, screen.x - 2u) & ~1u, min(oyb * 4u, screen.y - 1u));
      float z; uint cls; PixelSample(target, flipped, ox, eye, screen, hasDepth, z, cls);
      bits = (DepthCode13(z) & 0x1fffu) | ((cls & 3u) << 13);
     }
     shift = nibble * 4u;
     if (isCopy) { uint c3 = BlockClass(bits) | (BlockMode(bits) << 2); bits = c3 | (((1u ^ c3 ^ (c3 >> 1) ^ (c3 >> 2)) & 1u) << 3); shift = 0; }
    }
    return float4(0, 0, 0, (8 + 16 * ((bits >> shift) & 15u)) / 255.0);
   }
   ENDCG
  }
 }
}
