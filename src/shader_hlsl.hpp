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
    float2 uInvBlurRes;
    float  uPad2;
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

float3 srgbToLinear(float3 c) {
    c = saturate(c);
    return c * (c * (c * 0.305306011 + 0.682171111) + 0.012522878);
}

float3 linearToSrgb(float3 c) {
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return saturate(lerp(lo, hi, step(0.0031308, c)));
}

float4 PSBlur(VSOut i) : SV_TARGET {
    bool isHPass = (uBlurDir.x > 0.5);
    if (uBlurPx < 0.1) {
        float3 c = texSharp.Sample(sampLin, i.uv).rgb;
        return float4(isHPass ? srgbToLinear(c) : c, 1.0);
    }
    // Continuous 1D Gaussian at full-res in FP16 linear light using hardware bilinear-paired taps (9 fetches = 17-tap equivalent)
    float sigma = max(0.45, uBlurPx * 0.45);
    float inv2Sigma2 = 0.5 / (sigma * sigma);
    float stepScale = max(1.0, (sigma * 2.6) / 8.0);
    float2 minUv = uInvBlurRes * 0.5;
    float2 maxUv = 1.0 - minUv;
    float2 dirUv = uBlurDir * uInvBlurRes;

    float3 center = texSharp.Sample(sampLin, clamp(i.uv, minUv, maxUv)).rgb;
    float3 acc = isHPass ? srgbToLinear(center) : center;
    float wSum = 1.0;

    [unroll]
    for (int m = 1; m <= 4; ++m) {
        float d1 = (float)(2 * m - 1) * stepScale;
        float d2 = (float)(2 * m) * stepScale;
        float w1 = exp(-(d1 * d1) * inv2Sigma2);
        float w2 = exp(-(d2 * d2) * inv2Sigma2);
        float wPair = w1 + w2;
        float offPx = (d1 * w1 + d2 * w2) / max(wPair, 1e-6);
        float2 off = dirUv * offPx;
        float3 sPos = texSharp.Sample(sampLin, clamp(i.uv + off, minUv, maxUv)).rgb;
        float3 sNeg = texSharp.Sample(sampLin, clamp(i.uv - off, minUv, maxUv)).rgb;
        if (isHPass) {
            sPos = srgbToLinear(sPos);
            sNeg = srgbToLinear(sNeg);
        }
        acc += (sPos + sNeg) * wPair;
        wSum += 2.0 * wPair;
    }
    return float4(acc / wSum, 1.0);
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

float3 sampleGlassLin(float2 uv, float frostMix) {
    float2 minUv = uInvResolution * 0.5;
    float2 maxUv = 1.0 - minUv;
    float2 cuv = clamp(uv, minUv, maxUv);
    if (frostMix < 0.005 || uBlurPx < 0.1 || uUseInlineBlur > 0.5) {
        return srgbToLinear(texSharp.Sample(sampLin, cuv).rgb);
    }
    float3 blurLin = texBlurred.Sample(sampLin, cuv).rgb;
    if (frostMix >= 0.995) {
        return blurLin;
    }
    float3 sharpLin = srgbToLinear(texSharp.Sample(sampLin, cuv).rgb);
    return lerp(sharpLin, blurLin, frostMix);
}

float3 sampleSpectralGlassLin(float2 baseUv, float2 dispUv, float spread, bool useBlur) {
    static const float kSpecOff[5] = { -1.0, -0.5, 0.0, 0.5, 1.0 };
    static const float3 kSpecW[5] = {
        float3(0.45, 0.05, 0.00),
        float3(0.40, 0.30, 0.00),
        float3(0.15, 0.40, 0.15),
        float3(0.00, 0.25, 0.40),
        float3(0.00, 0.00, 0.45)
    };
    float2 minUv = uInvResolution * 0.5;
    float2 maxUv = 1.0 - minUv;
    float3 acc = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int k = 0; k < 5; ++k) {
        float2 uv = clamp(baseUv + dispUv * (1.0 + kSpecOff[k] * spread), minUv, maxUv);
        float3 s = useBlur ? texBlurred.Sample(sampLin, uv).rgb : srgbToLinear(texSharp.Sample(sampLin, uv).rgb);
        acc += s * kSpecW[k];
    }
    return acc;
}

float3 shadeGlassInterior(float3 refrLin, float2 px, float2 mn, float2 mx, bool isPill, bool isFlyout, float tintFactor) {
    float3 refr = linearToSrgb(refrLin);
    refr = applySaturation(refr, uSaturation);

    // Adaptive light crystal absorption tint (airy transparency while preserving icon/text legibility)
    float lum = dot(refr, float3(0.2126, 0.7152, 0.0722));
    float tintWeight = isPill ? 0.52 : (isFlyout ? 0.38 : 0.92);
    float tintAlpha = saturate(lerp(uBaseTintAlpha, uMaxTintAlpha, smoothstep(0.30, 0.85, lum)) * tintWeight * tintFactor);
    float3 col = lerp(refr, float3(0.04, 0.05, 0.075), tintAlpha);

    // Subtle luminosity lift over very dark regions so dark backdrops still read as translucent glass
    float darkLift = (1.0 - smoothstep(0.05, 0.35, lum)) * (isPill ? 0.016 : 0.010) * tintFactor;
    col += float3(0.90, 0.94, 1.0) * darkLift;

    // Subtle overhead crystal surface sheen for optical depth (damped on bright scenes)
    float brightDamp = lerp(1.0, 0.25, smoothstep(0.45, 0.88, lum));
    float vNorm = saturate((px.y - mn.y) / max(1.0, mx.y - mn.y));
    float topSheen = exp(-vNorm * 3.4) * (isPill ? 0.026 : 0.032) * (0.45 + 0.55 * uSpecularStrength) * brightDamp;
    col += float3(0.94, 0.97, 1.0) * topSheen;

    // Static screen-space Interleaved Gradient Noise (IGN) micro-grain (eliminates banding without haze)
    float ign = frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715)))) - 0.5;
    float grainAmp = (uBlurPx >= 0.5 && uUseInlineBlur < 0.5) ? 0.0045 : 0.002;
    col += ign * grainAmp;
    return saturate(col);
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
    bool isFlyout = (kind == 12u);

    float pad = max(uShadowRadiusPx * (isPill ? 1.2 : 2.0), 6.0);
    float2 p = px - center;
    if (abs(p.x) > halfSize.x + pad || abs(p.y) > halfSize.y + pad) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float d = sdRoundedBox(p, halfSize, r);

    // Subtle floating outer shadow (seamless from d=0 with no detached white gap; soft-faded at popup viewport bottom)
    float shadowShift = isPill ? 2.0 * uDpiScale : 3.0 * uDpiScale;
    float shRad = isPill ? min(uShadowRadiusPx * 0.65, 12.0 * uDpiScale) : uShadowRadiusPx;
    float sdSh = sdRoundedBox(p - float2(0.0, shadowShift), halfSize, r);
    float shadowA = 0.0;
    if (shRad > 0.5 && d > -1.5) {
        float tSh = max(sdSh + shadowShift * 0.5, 0.0) / shRad;
        float shBase = isPill ? uShadowAlpha * 0.68 : (isFlyout ? min(0.75, uShadowAlpha * 1.30) : uShadowAlpha);
        shadowA = shBase * exp(-tSh * tSh * 3.8) * opacity;
        if (!isPill) {
            float vpBotDist = (uViewportOrigin.y + uViewportSize.y) - px.y;
            shadowA *= smoothstep(0.0, 5.0 * uDpiScale, vpBotDist);
        }
    }

    if (d > 1.25) {
        return float4(0.0, 0.0, 0.0, shadowA);
    }

    // True Apple convex squircle h(t)=(1-(1-t)^n)^(1/n) with wider inward 3D Snell refraction (zero out-of-panel leakage)
    float maxBezel = isPill ? (minHalf * 0.96) : (minHalf * 0.88);
    float rawBezel = isPill ? (uBezelPx * 0.98)
                            : (isFlyout ? min(uBezelPx * 1.08, minHalf * 0.58)
                                        : min(uBezelPx * 1.38, minHalf * 0.72));
    float bezelPx = clamp(rawBezel, min(6.0 * uDpiScale, maxBezel), maxBezel);
    if (d <= -max(bezelPx, 12.0 * uDpiScale)) {
        float3 refrLin = sampleGlassLin(px * uInvResolution, 1.0);
        float3 col = shadeGlassInterior(refrLin, px, mn, mx, isPill, isFlyout, 1.0);
        return float4(col * opacity, opacity);
    }
    float rField = clamp(max(r, bezelPx * 1.15), 0.0, minHalf);
    float2 N_rim = sdRoundedBoxNormal(p, halfSize, r);
    float2 N_box = sdRoundedBoxNormal(p, halfSize, rField);
    float2 pNorm = p / max(halfSize, float2(1.0, 1.0));
    float2 N_rad = (length(pNorm) > 1e-4) ? normalize(pNorm) : N_box;
    float2 qField = abs(p) - halfSize + rField;
    float cornerBlend = smoothstep(0.0, 1.0, length(max(qField, 0.0)) / max(rField, 1.0));
    float2 N_flow = normalize(lerp(N_box, N_rad, (isPill ? 0.28 : 0.18) * (1.0 - cornerBlend * 0.5)));

    float t = saturate(-d / bezelPx); // 0 at outer rim, 1 at inner edge of meniscus
    float u = 1.0 - t;
    float uc = min(u, 0.994);
    float uSafe = max(uc, 1e-5);
    float uPow165 = pow(uSafe, 1.65);
    float uPow265 = uPow165 * uSafe;
    float slope = (uc > 1e-4) ? (1.05 * uPow165 / pow(max(1e-4, 1.0 - uPow265), 0.62)) : 0.0;
    float3 surfN = normalize(float3(N_flow * slope, 1.0));

    float effThick = isPill ? min(uRefractionPx * 0.94, minHalf * 1.05)
                            : (isFlyout ? min(uRefractionPx * 1.05, minHalf * 0.92)
                                        : min(uRefractionPx * 1.28, minHalf * 0.94));
    float2 dispPxVec = snellDisp(surfN, 1.52, effThick); // Strictly inward (-N_flow)
    float dispMag = length(dispPxVec);
    float2 baseUv = px * uInvResolution;
    float2 dispUv = dispPxVec * uInvResolution;

    bool useBlur = (uBlurPx >= 0.1 && uUseInlineBlur < 0.5);
    float3 refrLin;
    if (uDispersion > 0.001 && dispMag > 0.35) {
        float meniscusNorm = saturate(dispMag / max(effThick, 1.0));
        float spread = clamp(uDispersion * 7.2, 0.0, 0.36) * meniscusNorm;
        refrLin = sampleSpectralGlassLin(baseUv, dispUv, spread, useBlur);
    } else {
        refrLin = sampleGlassLin(baseUv + dispUv, useBlur ? 1.0 : 0.0);
    }

    float tintFactor = lerp(0.84, 1.0, smoothstep(0.0, 0.28, t));
    float3 baseCol = shadeGlassInterior(refrLin, px, mn, mx, isPill, isFlyout, tintFactor);

    // Crisp diagonal jewel specular highlight with luminance-adaptive damping (no chalky white border on bright scenes)
    float bgLum = dot(linearToSrgb(refrLin), float3(0.2126, 0.7152, 0.0722));
    float lumSpecScale = lerp(1.0, 0.34, smoothstep(0.42, 0.88, bgLum));

    float2 lightDir1 = normalize(float2(-0.55, -0.835));
    float2 lightDir2 = normalize(float2(0.55, 0.835));
    float ndl1 = saturate(dot(N_rim, lightDir1));
    float ndl2 = saturate(dot(N_rim, lightDir2));

    float innerRim = exp(-max(-d, 0.0) / max(1.8, 2.2 * uDpiScale)) * (1.0 - smoothstep(0.0, 0.18, t));
    float dirLight = 0.08 + 0.86 * pow(ndl1, 3.6) + 0.42 * pow(ndl2, 4.0);
    float specScale = dirLight * lumSpecScale * uSpecularStrength * (isFlyout ? 1.22 : 1.0);
    float edgeDarkAmt = lerp(0.05, 0.12, smoothstep(0.45, 0.85, bgLum));

    // Band-limited smooth Gaussian rim & perimeter definition (eliminates sub-Nyquist V-cusp beading on rounded corners)
    float rimCenter  = max(0.85, 0.75 * uDpiScale);
    float rimSigma   = max(0.85, 0.65 * uDpiScale);
    float edgeCenter = max(0.35, 0.30 * uDpiScale);
    float edgeSigma  = max(0.75, 0.55 * uDpiScale);
    float aaBand     = rimCenter + rimSigma * 3.2 + 1.0;

    if (d > -aaBand) {
        // 4x Rotated Grid Super-Sampling (RGSS) on the outer perimeter ribbon (pure ALU, zero extra texture fetches)
        static const float2 kRgss[4] = {
            float2(-0.375, -0.125),
            float2( 0.125, -0.375),
            float2( 0.375,  0.125),
            float2(-0.125,  0.375)
        };
        float3 accPremul = float3(0.0, 0.0, 0.0);
        float accOutA = 0.0;
        [unroll]
        for (int s = 0; s < 4; ++s) {
            float dk = sdRoundedBox(p + kRgss[s], halfSize, r);
            float em = smoothstep(0.55, -0.55, dk) * opacity;
            float zr = (dk + rimCenter) / rimSigma;
            float rimK = exp(-0.5 * zr * zr);
            float specK = (rimK * 0.62 + innerRim * 0.14) * specScale;
            float3 colK = baseCol + float3(0.98, 0.99, 1.0) * specK;

            float ze = (dk + edgeCenter) / edgeSigma;
            float oeK = exp(-0.5 * ze * ze) * edgeDarkAmt;
            colK = lerp(colK, float3(0.04, 0.05, 0.07), oeK * (1.0 - saturate(specK * 1.4)));

            accPremul += saturate(colK) * em;
            accOutA += em + shadowA * (1.0 - em);
        }
        return float4(accPremul * 0.25, accOutA * 0.25);
    }

    float spec = (innerRim * 0.14) * specScale;
    float3 col = baseCol + float3(0.98, 0.99, 1.0) * spec;
    return float4(saturate(col) * opacity, opacity);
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
