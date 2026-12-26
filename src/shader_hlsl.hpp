#pragma once

namespace lgp {

static constexpr const char* kLiquidGlassHlsl = R"HLSL(
Texture2D texSharp   : register(t0);
Texture2D texBlurred : register(t1);
SamplerState sampLin : register(s0);

struct CardGPU {
    float4 rect;   // left, top, right, bottom (monitor-local px)
    float4 params; // cornerRadiusPx, opacity, kind, unused
};

cbuffer GlassCB : register(b0) {
    float2 uResolution;      // Full monitor capture resolution (px)
    float2 uInvResolution;   // 1 / uResolution
    float2 uViewportOrigin;  // Top-left px of current render target in monitor space
    float2 uViewportSize;    // Size px of current render target
    float  uDpiScale;
    float  uBlurPx;
    float  uBezelPx;
    float  uRefractionPx;
    float  uDispersion;
    float  uSaturation;
    float  uBaseTintAlpha;
    float  uMaxTintAlpha;
    float  uSpecularStrength;
    float  uShadowAlpha;
    float  uShadowRadiusPx;
    uint   uCardCount;
    float2 uBlurDir;
    float  uUseInlineBlur;
    float  uTbCapTop;
    float4 uDiffRect;
    float  uInvTbCapH;
    float3 uPad2;
    CardGPU uCards[8];
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 2) ? 3.0 : -1.0, (id == 1) ? 3.0 : -1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

float4 PSBlur(VSOut i) : SV_TARGET {
    if (uBlurPx < 0.1) {
        return float4(texSharp.Sample(sampLin, i.uv).rgb, 1.0);
    }
    // Clean full-resolution 9-tap separable Gaussian blur for crystal-clear iOS 26 glass
    static const float weights[5] = {
        0.22702703, 0.19459459, 0.12162162, 0.05405405, 0.01621622
    };
    float2 stepUv = uBlurDir * uInvResolution * max(0.0, uBlurPx * 0.55);
    float2 minUv = uInvResolution * 0.5;
    float2 maxUv = 1.0 - minUv;
    float3 acc = texSharp.Sample(sampLin, clamp(i.uv, minUv, maxUv)).rgb * weights[0];
    [unroll]
    for (int k = 1; k < 5; ++k) {
        float2 off = stepUv * (float)k;
        acc += texSharp.Sample(sampLin, clamp(i.uv + off, minUv, maxUv)).rgb * weights[k];
        acc += texSharp.Sample(sampLin, clamp(i.uv - off, minUv, maxUv)).rgb * weights[k];
    }
    return float4(acc, 1.0);
}

// Signed distance to rounded box centered at 0, half-extent b, corner radius r
float sdRoundedBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

// Analytical outward unit normal of rounded box SDF
float2 sdRoundedBoxNormal(float2 p, float2 b, float r) {
    float2 s = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    float2 q = abs(p) - b + r;
    float2 m = max(q, 0.0);
    float ml = length(m);
    if (ml > 1e-4) {
        return s * (m / ml);
    }
    if (q.x > q.y) {
        return float2(s.x, 0.0);
    }
    return float2(0.0, s.y);
}

float3 applySaturation(float3 c, float sat) {
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    return saturate(lerp(float3(lum, lum, lum), c, sat));
}

float3 sampleGlass(float2 uv, float frostMix) {
    float2 minUv = uInvResolution * 0.5;
    float2 maxUv = 1.0 - minUv;
    float2 cuv = clamp(uv, minUv, maxUv);
    float3 sharp = texSharp.Sample(sampLin, cuv).rgb;
    if (frostMix < 0.005 || uBlurPx < 0.1) {
        return sharp;
    }
    float3 blur;
    if (uUseInlineBlur > 0.5) {
        float2 d = uInvResolution * (uBlurPx * 0.85);
        float3 b0 = texSharp.Sample(sampLin, clamp(cuv + float2( d.x,  d.y), minUv, maxUv)).rgb;
        float3 b1 = texSharp.Sample(sampLin, clamp(cuv + float2(-d.x,  d.y), minUv, maxUv)).rgb;
        float3 b2 = texSharp.Sample(sampLin, clamp(cuv + float2( d.x, -d.y), minUv, maxUv)).rgb;
        float3 b3 = texSharp.Sample(sampLin, clamp(cuv + float2(-d.x, -d.y), minUv, maxUv)).rgb;
        blur = sharp * 0.20 + (b0 + b1 + b2 + b3) * 0.20;
    } else {
        blur = texBlurred.Sample(sampLin, cuv).rgb;
    }
    return lerp(sharp, blur, frostMix);
}

float2 snellDisp(float3 surfN, float ior, float effThick) {
    float3 R = refract(float3(0.0, 0.0, -1.0), surfN, 1.0 / ior);
    return (R.xy / max(0.25, -R.z)) * effThick;
}

float4 evaluateCard(float2 px, CardGPU card) {
    float2 mn = card.rect.xy;
    float2 mx = card.rect.zw;
    float2 halfSize = (mx - mn) * 0.5;
    float2 center = (mn + mx) * 0.5;
    float minHalf = min(halfSize.x, halfSize.y);
    float r = clamp(card.params.x, 0.0, minHalf - 0.5);
    float opacity = saturate(card.params.y);
    uint kind = (uint)(card.params.z + 0.5);
    bool isPill = (kind == 9u || kind == 10u);

    float pad = max(uShadowRadiusPx * (isPill ? 1.2 : 2.0), 6.0);
    float2 p = px - center;
    if (abs(p.x) > halfSize.x + pad || abs(p.y) > halfSize.y + pad) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float d = sdRoundedBox(p, halfSize, r);

    // Subtle floating outer shadow
    float shadowShift = isPill ? 2.5 * uDpiScale : 5.0 * uDpiScale;
    float shRad = isPill ? min(uShadowRadiusPx * 0.65, 12.0 * uDpiScale) : uShadowRadiusPx;
    float sdSh = sdRoundedBox(p - float2(0.0, shadowShift), halfSize, r);
    float shadowA = 0.0;
    if (shRad > 0.5 && sdSh > -2.0) {
        float tSh = max(sdSh, 0.0) / shRad;
        float shBase = isPill ? uShadowAlpha * 0.68 : uShadowAlpha;
        shadowA = shBase * exp(-tSh * tSh * 2.4) * opacity;
    }

    if (d > 1.25) {
        return float4(0.0, 0.0, 0.0, shadowA);
    }

    // Smooth antialiased edge coverage
    float edgeMask = smoothstep(0.95, -0.95, d) * opacity;

    // Continuous corner optical normal & true 3D Snell's Law fold-free convex bevel refraction
    float bezelPx = clamp(isPill ? min(uBezelPx * 0.85, minHalf * 0.90) : uBezelPx, 4.0, minHalf * 0.90);
    float rField = clamp(max(r, bezelPx), 0.0, minHalf);
    float2 N_rim = sdRoundedBoxNormal(p, halfSize, r);
    float2 N_refr = sdRoundedBoxNormal(p, halfSize, rField);

    float t = saturate(-d / bezelPx); // 0 at outer rim, 1 in flat interior
    float u = 1.0 - t;

    float slope = 1.35 * u * u;
    float3 surfN = normalize(float3(N_refr * slope, 1.0));
    float refrPx = isPill ? uRefractionPx * 0.80 : uRefractionPx;
    float effThick = min(refrPx, bezelPx * 0.88);
    float2 baseUv = px * uInvResolution;

    // Pure crystal 0% blur on outer curved bevel, whisper-soft crystal interior (zero fog)
    float frostMix = lerp(0.0, isPill ? 0.16 : 0.28, smoothstep(0.10, 0.65, t));

    // Physical per-channel IOR chromatic dispersion along curved lens edge
    float3 refr;
    if (uDispersion > 0.001 && u > 0.01) {
        float iorG = 1.49;
        float iorR = max(1.08, iorG - uDispersion * 1.15);
        float iorB = iorG + uDispersion * 1.15;
        float2 minUv = uInvResolution * 0.5;
        float2 maxUv = 1.0 - minUv;
        float2 uvR = clamp(baseUv + snellDisp(surfN, iorR, effThick) * uInvResolution, minUv, maxUv);
        float2 uvG = clamp(baseUv + snellDisp(surfN, iorG, effThick) * uInvResolution, minUv, maxUv);
        float2 uvB = clamp(baseUv + snellDisp(surfN, iorB, effThick) * uInvResolution, minUv, maxUv);
        float3 sharp = float3(
            texSharp.Sample(sampLin, uvR).r,
            texSharp.Sample(sampLin, uvG).g,
            texSharp.Sample(sampLin, uvB).b
        );
        if (frostMix >= 0.005 && uBlurPx >= 0.1) {
            float3 blur;
            if (uUseInlineBlur > 0.5) {
                float2 dBlur = uInvResolution * (uBlurPx * 0.85);
                float3 b0 = texSharp.Sample(sampLin, clamp(uvG + float2( dBlur.x,  dBlur.y), minUv, maxUv)).rgb;
                float3 b1 = texSharp.Sample(sampLin, clamp(uvG + float2(-dBlur.x,  dBlur.y), minUv, maxUv)).rgb;
                float3 b2 = texSharp.Sample(sampLin, clamp(uvG + float2( dBlur.x, -dBlur.y), minUv, maxUv)).rgb;
                float3 b3 = texSharp.Sample(sampLin, clamp(uvG + float2(-dBlur.x, -dBlur.y), minUv, maxUv)).rgb;
                blur = sharp * 0.20 + (b0 + b1 + b2 + b3) * 0.20;
            } else {
                blur = texBlurred.Sample(sampLin, uvG).rgb;
            }
            refr = lerp(sharp, blur, frostMix);
        } else {
            refr = sharp;
        }
    } else {
        refr = sampleGlass(baseUv + snellDisp(surfN, 1.49, effThick) * uInvResolution, frostMix);
    }

    // Vibrant crystal saturation boost
    refr = applySaturation(refr, uSaturation);

    // Adaptive smoked-crystal tint for crisp text legibility (zero fog/haze)
    float lum = dot(refr, float3(0.2126, 0.7152, 0.0722));
    float tintAlpha = lerp(uBaseTintAlpha, uMaxTintAlpha, smoothstep(0.32, 0.85, lum));
    tintAlpha *= (isPill ? 0.78 : 1.0) * lerp(0.20, 1.0, smoothstep(0.0, 0.45, t));
    float3 glassTint = float3(0.03, 0.035, 0.05);
    float3 col = lerp(refr, glassTint, tintAlpha);

    // Refined iOS 26 specular rim (concentrated at diagonal corners, no rigid vertical neon bar)
    float2 lightDir1 = normalize(float2(-0.55, -0.835));
    float2 lightDir2 = normalize(float2(0.55, 0.835));
    float ndl1 = saturate(dot(N_rim, lightDir1));
    float ndl2 = saturate(dot(N_rim, lightDir2));

    float rimOuter = exp(-abs(d + 0.45 * uDpiScale) / max(0.65, 0.65 * uDpiScale));
    float innerCaustic = exp(-max(-d, 0.0) / max(2.5, 4.0 * uDpiScale)) * (1.0 - smoothstep(0.0, 0.25, t));

    float spec = rimOuter * (0.09 + 0.88 * pow(ndl1, 3.8) + 0.42 * pow(ndl2, 4.4));
    spec += innerCaustic * (0.03 + 0.14 * pow(ndl1, 2.8));
    col += float3(0.98, 0.99, 1.0) * (spec * uSpecularStrength);

    // Subtle dark hairline perimeter for crisp definition over bright windows
    float hairline = exp(-abs(d + 0.15 * uDpiScale) / max(0.50, 0.50 * uDpiScale)) * 0.14;
    col = lerp(col, float3(0.02, 0.02, 0.03), hairline * (1.0 - saturate(spec)));

    float3 glassPremul = saturate(col) * edgeMask;
    float outA = edgeMask + shadowA * (1.0 - edgeMask);
    return float4(glassPremul, outA);
}

float4 PSComposite(VSOut i) : SV_TARGET {
    // Map viewport-local UV into monitor-local physical pixels
    float2 px = uViewportOrigin + i.uv * uViewportSize;
    float3 accumPremul = float3(0.0, 0.0, 0.0);
    float accumA = 0.0;

    uint count = min(uCardCount, 8u);
    for (uint idx = 0; idx < count; ++idx) {
        float4 c = evaluateCard(px, uCards[idx]);
        accumPremul = c.rgb + accumPremul * (1.0 - c.a);
        accumA = c.a + accumA * (1.0 - c.a);
    }
    return float4(accumPremul, accumA);
}

float4 PSDiff(VSOut i) : SV_TARGET {
    float2 px = uViewportOrigin + i.uv * uViewportSize;
    if (px.x < uDiffRect.x || px.x > uDiffRect.z || px.y < uDiffRect.y || px.y > uDiffRect.w) {
        discard;
    }
    float2 minUv = uInvResolution * 0.5;
    float2 maxUv = 1.0 - minUv;
    float minSnapV = uInvTbCapH * 0.5;
    float maxSnapV = 1.0 - minSnapV;
    static const float2 offs[4] = {
        float2(-1.0, -1.0),
        float2( 1.0, -1.0),
        float2(-1.0,  1.0),
        float2( 1.0,  1.0)
    };
    float maxDiff = 0.0;
    [unroll]
    for (int k = 0; k < 4; ++k) {
        float2 p = px + offs[k];
        float2 uvA = clamp(p * uInvResolution, minUv, maxUv);
        float2 uvB = float2(uvA.x, clamp((p.y - uTbCapTop) * uInvTbCapH, minSnapV, maxSnapV));
        float3 d = abs(texSharp.SampleLevel(sampLin, uvA, 0.0).rgb -
                       texBlurred.SampleLevel(sampLin, uvB, 0.0).rgb);
        maxDiff = max(maxDiff, max(d.r, max(d.g, d.b)));
    }
    if (maxDiff < 0.006) {
        discard;
    }
    return float4(1.0, 0.0, 0.0, 1.0);
}
)HLSL";

} // namespace lgp
