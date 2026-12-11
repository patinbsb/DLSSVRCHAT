// Contrast-adaptive sharpening on a cross. The negative lobe is limited before scaling by strength.
float3 Rcas(float3 center,float3 north,float3 west,float3 east,float3 south,float strength)
{
    const float3 lo = min(min(north,west),min(east,south));
    const float3 hi = max(max(north,west),max(east,south));
    const float3 hitMin = lo / (4.0 * hi + 1e-5);
    const float3 hitMax = (1.0 - hi) / (4.0 * lo - 4.0 - 1e-5);
    const float3 lobe3 = max(-hitMin, hitMax);
    // Grain coring: suppress sharpening on tiny postprocessing noise (< 0.012 luma span) while keeping full strength on real edges.
    const float span = dot(max(hi, center) - min(lo, center), float3(0.2126, 0.7152, 0.0722));
    const float core = smoothstep(0.012, 0.045, span);
    const float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * strength * core;
    return saturate((lobe * (north + west + east + south) + center) / (4.0 * lobe + 1.0));
}
