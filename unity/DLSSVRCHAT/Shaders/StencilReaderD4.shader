Shader "DLSSVRCHAT/Stencil Reader" {
 // Reads 6-bit own-body stencil magic (180 = 0xB4 on bits 2..7, read mask 252) and writes alpha 2/255
 // (D4N1 class 1 = own body) in eye renders only. Preserves stencil bits 0..1 for anime eye-through-hair effects.
 Properties {
  _Code("Alpha code", Float) = 2
  [IntRange] _Bit("Stencil code", Range(0, 255)) = 180
  [IntRange] _ReadMask("Stencil read mask", Range(0, 255)) = 252
 }
 SubShader {
  Tags { "Queue"="Geometry+500" "IgnoreProjector"="True" "DisableBatching"="True" }
  Pass {
   Tags { "LightMode"="ForwardBase" }
   Cull Off ZWrite Off ZTest Always Blend Off ColorMask A
   Stencil { Ref [_Bit] ReadMask [_ReadMask] Comp Equal Pass Keep Fail Keep ZFail Keep }
   CGPROGRAM
   #pragma vertex vert
   #pragma fragment frag
   #pragma target 4.5
   #pragma multi_compile_instancing
   #include "UnityCG.cginc"
   float _Code, _VRChatMirrorMode, _VRChatCameraMode;
   struct V { float4 vertex : POSITION; UNITY_VERTEX_INPUT_INSTANCE_ID };
   struct F { float4 pos : SV_POSITION; UNITY_VERTEX_OUTPUT_STEREO };
   F vert(V v) {
    F o; UNITY_SETUP_INSTANCE_ID(v); UNITY_INITIALIZE_OUTPUT(F, o); UNITY_INITIALIZE_VERTEX_OUTPUT_STEREO(o);
    o.pos = (_VRChatMirrorMode != 0 || _VRChatCameraMode != 0) ? float4(-2, -2, 0, 1) : float4(v.vertex.xy * 2, .5, 1);
    return o;
   }
   float4 frag(F i) : SV_Target {
    UNITY_SETUP_STEREO_EYE_INDEX_POST_VERTEX(i);
    return float4(0, 0, 0, _Code / 255.0);
   }
   ENDCG
  }
 }
}
