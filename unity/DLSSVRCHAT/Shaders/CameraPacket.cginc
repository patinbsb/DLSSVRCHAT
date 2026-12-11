// DLSSVRCHAT KDC1 camera packet (64 uint32 words, row-major matrices, little-endian).
// Word 63: FNV-1a hash over words 0..62.
#ifndef DLSSVRCHAT_CAMERA_PACKET
#define DLSSVRCHAT_CAMERA_PACKET
float _VRChatCameraMode, _VRChatMirrorMode;
float4 _CameraDepthTexture_TexelSize, _CameraMotionVectorsTexture_TexelSize;

uint KdcFloat(float v) { return v == 0.0 ? 0u : asuint(v); }

uint KdcWord(uint n)
{
    if (n == 0) return 0x3143444bu; // "KDC1"
    if (n == 1) return 1u;
    if (n == 2) return 256u;
    if (n == 3) {
        #if defined(USING_STEREO_MATRICES)
        return (uint)unity_StereoEyeIndex;
        #else
        return 2u; // mono/unknown: never pretend this is a verified stereo eye
        #endif
    }
    if (n == 4) {
        #if defined(USING_STEREO_MATRICES)
        return 1u;
        #else
        return 0u;
        #endif
    }
    if (n == 5) return 0u;
    if (n == 6) return 64u;
    if (n == 7) return 32u;
    if (n < 24) { int k = (int)n - 8; float4x4 v = UNITY_MATRIX_V; return KdcFloat(v[k / 4][k % 4]); }
    if (n < 40) { int k = (int)n - 24; float4x4 p = UNITY_MATRIX_P; return KdcFloat(p[k / 4][k % 4]); }
    if (n < 44) { float4 p = float4(_WorldSpaceCameraPos, 1.0); return KdcFloat(p[(int)n - 40]); }
    if (n < 48) return KdcFloat(_ProjectionParams[(int)n - 44]);
    if (n < 52) return KdcFloat(_ScreenParams[(int)n - 48]);
    if (n < 56) return KdcFloat(_Time[(int)n - 52]);
    if (n == 56) return KdcFloat(_VRChatCameraMode);
    if (n == 57) return KdcFloat(_VRChatMirrorMode);
    if (n == 58) {
        #if defined(UNITY_REVERSED_Z)
        return 1u;
        #else
        return 0u;
        #endif
    }
    if (n == 59) return KdcFloat(_CameraDepthTexture_TexelSize.z);
    if (n == 60) return KdcFloat(_CameraMotionVectorsTexture_TexelSize.z);
    return 0u;
}

uint KdcHash()
{
    uint h = 2166136261u;
    [loop] for (uint n = 0u; n < 63u; n++) h = (h ^ KdcWord(n)) * 16777619u;
    return h;
}
#endif
