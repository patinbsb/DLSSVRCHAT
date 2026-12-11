Shader "DLSSVRCHAT/Depth Caster" {
 // Invisible shadow caster on layer 10 that keeps the DLSSVRCHAT depth light active so Unity
 // renders _CameraDepthTexture. Draws only in orthographic shadow maps; collapses in perspective views.
 SubShader {
  Tags { "RenderType"="Opaque" "Queue"="Geometry" "DisableBatching"="True" }
  Pass {
   Tags { "LightMode"="ShadowCaster" }
   ZWrite On ColorMask 0
   CGPROGRAM
   #pragma target 4.5
   #pragma vertex vert
   #pragma fragment frag
   #pragma multi_compile_shadowcaster
   #pragma multi_compile_instancing
   #include "UnityCG.cginc"
   struct V { float4 vertex : POSITION; float3 normal : NORMAL; UNITY_VERTEX_INPUT_INSTANCE_ID };
   struct F { V2F_SHADOW_CASTER; UNITY_VERTEX_OUTPUT_STEREO };
   F vert(V v) {
    F o; UNITY_SETUP_INSTANCE_ID(v); UNITY_INITIALIZE_OUTPUT(F, o); UNITY_INITIALIZE_VERTEX_OUTPUT_STEREO(o);
    if (UNITY_MATRIX_P[3][3] < .5) { o.pos = float4(2, 2, 2, 1); return o; }
    TRANSFER_SHADOW_CASTER_NORMALOFFSET(o)
    return o;
   }
   float4 frag(F i) : SV_Target { SHADOW_CASTER_FRAGMENT(i) }
   ENDCG
  }
 }
}
