Shader "DLSSVRCHAT/World Stamp" {
 // Stamps world alpha 4/255 after opaque geometry & skybox (queue 2501), preserving own-body alpha (2)
 // and valid 2x2 mirror depth symbols (239..254). Eye renders only.
 SubShader {
  Tags { "Queue"="Transparent-499" "DisableBatching"="True" "IgnoreProjector"="True" }
  GrabPass { "_D4StampGrab" }
  Pass {
   Cull Off ZWrite Off ZTest Always Blend Off ColorMask A
   CGPROGRAM
   #pragma target 4.5
   #pragma vertex vert
   #pragma fragment frag
   #pragma multi_compile_instancing
   #include "UnityCG.cginc"
   float _VRChatCameraMode, _VRChatMirrorMode;
   #if defined(UNITY_STEREO_INSTANCING_ENABLED) || defined(UNITY_STEREO_MULTIVIEW_ENABLED)
   Texture2DArray<float4> _D4StampGrab;
   #define GRAB(p,e) _D4StampGrab.Load(int4(p,e,0))
   #define STAMP_ARRAY 1
   #else
   Texture2D<float4> _D4StampGrab;
   #define GRAB(p,e) _D4StampGrab.Load(int3(p,0))
   #define STAMP_ARRAY 0
   #endif
   #define MIRROR_SYMBOL0 239u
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
   struct V { float4 vertex : POSITION; UNITY_VERTEX_INPUT_INSTANCE_ID };
   struct F { float4 pos : SV_POSITION; UNITY_VERTEX_OUTPUT_STEREO };
   F vert(V v) {
    F o; UNITY_SETUP_INSTANCE_ID(v); UNITY_INITIALIZE_OUTPUT(F, o); UNITY_INITIALIZE_VERTEX_OUTPUT_STEREO(o);
    o.pos = (_VRChatMirrorMode != 0 || _VRChatCameraMode != 0) ? float4(-2, -2, 0, 1) : float4(v.vertex.xy, 0, 1);
    return o;
   }
   float4 frag(F i) : SV_Target {
    UNITY_SETUP_STEREO_EYE_INDEX_POST_VERTEX(i);
    uint eye = 0;
    #if defined(USING_STEREO_MATRICES)
    eye = (uint)unity_StereoEyeIndex;
    #endif
    uint2 p = (uint2)floor(i.pos.xy);
    uint a = (uint)round(GRAB(p, eye).a * 255);
    if (a == 2u) return float4(0, 0, 0, a / 255.0);
    [branch] if (MirrorSymbol(a)) {
     uint2 screen = (uint2)round(_ScreenParams.xy);
     uint ox = (STAMP_ARRAY == 0 && p.x >= screen.x) ? screen.x : 0u;
     uint2 t = uint2(p.x - ox, p.y);
     if (MirrorCode(t, ox, eye, screen, 0u) != 0u || MirrorCode(t, ox, eye, screen, 1u) != 0u) return float4(0, 0, 0, a / 255.0);
    }
    return float4(0, 0, 0, 4 / 255.0);
   }
   ENDCG
  }
 }
}
