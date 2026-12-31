// Replacement pixel shaders for P4U2's palette sprites.
//
// The game stores sprites as 8-bit palette indices (in the alpha channel) and
// looks colours up in a 256x1 palette, so it has to point-sample: filtering the
// indices would blend unrelated colours. These shaders reproduce each original
// shader's maths, but take four neighbouring indices, look each one up, and
// blend the resulting colours instead.
//
// Compiled with one of KIND_A..KIND_E defined, plus PS3 for ps_3_0 targets.
// RF_TexSize = (width, height, 1/width, 1/height) of the index texture.
// RF_Params.x = 1 for "sharp" (pixel edges antialiased over ~1 screen pixel),
//               0 for plain bilinear.

#ifdef PS3
#define RF_TS c220
#define RF_PR c221
#define SAMPLE(s, uv) tex2Dlod(s, float4(uv, 0, 0))
#else
#define RF_TS c31
#define RF_PR c30
#define SAMPLE(s, uv) tex2D(s, uv)
#endif

sampler2D SampTex : register(s0);
sampler2D PalSamp : register(s1);
float4 RF_TexSize : register(RF_TS);
float4 RF_Params  : register(RF_PR);

// Palette colour for one raw index sample. Index ~0 is transparent in the
// shaders that check for it (checkValid = 1).
float4 pal_lookup(float a, float checkValid)
{
    float4 c = SAMPLE(PalSamp, (a * 0.99995).xx);
    return c * lerp(1, step(0.001, a), checkValid);
}

#if defined(KIND_A) || defined(KIND_B)
#define LOOKUP(a) pal_lookup(a, 1)
#elif defined(KIND_C)
float4 ToneLo1 : register(c27);
float4 ToneHi1 : register(c28);
float4 ToneLo2 : register(c29);
float4 ToneHi2 : register(c30);
static float3 g_comp1, g_comp2;
float4 lookup_tone(float a)
{
    float4 c = pal_lookup(a, 1);
    float in1 = step(ToneLo1.x, a) * step(a, ToneHi1.x);
    float in2 = step(ToneLo2.x, a) * step(a, ToneHi2.x);
    c.rgb *= lerp(lerp(1, g_comp2, in2), g_comp1, in1);
    return c;
}
#define LOOKUP(a) lookup_tone(a)
#else
#define LOOKUP(a) pal_lookup(a, 0)
#endif

// Filtered palette colour at uv (straight alpha).
// tpp = texels per screen pixel (fwidth of the texel position).
float4 filtered_bilinear(float2 uv, float2 tpp)
{
    float2 p = uv * RF_TexSize.xy - 0.5;
    float2 i = floor(p);
    float2 f = p - i;
    float2 fs = saturate((f - 0.5) / clamp(tpp, 1e-4, 1) + 0.5);
    f = lerp(f, fs, RF_Params.x);

    float2 uv0 = (i + 0.5) * RF_TexSize.zw;
    float2 d = RF_TexSize.zw;
    float4 c00 = LOOKUP(SAMPLE(SampTex, uv0).a);
    float4 c10 = LOOKUP(SAMPLE(SampTex, uv0 + float2(d.x, 0)).a);
    float4 c01 = LOOKUP(SAMPLE(SampTex, uv0 + float2(0, d.y)).a);
    float4 c11 = LOOKUP(SAMPLE(SampTex, uv0 + d).a);

    // Blend premultiplied so transparent neighbours don't darken edges.
    c00.rgb *= c00.a; c10.rgb *= c10.a; c01.rgb *= c01.a; c11.rgb *= c11.a;
    float4 c = lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
    c.rgb /= max(c.a, 1e-4);
    return c;
}

#ifdef PS3
// ---------------------------------------------------------------------------
// Edge-directed pixel-art upscaling, adapted from Hyllian's xBR-lv2 shader (MIT,
// Copyright (C) 2011-2016 Hyllian; see THIRD_PARTY_NOTICES.txt) to palette
// colours. Flat areas keep crisp texel colours; diagonal stair-steps in the
// art are redrawn as clean lines. Evaluated at 2x2 points per screen pixel so
// texel widths stay even at non-integer scales and edges are antialiased.

// Premultiplied palette colour of the texel at uv.
float4 ptap(float2 uv)
{
    float4 c = LOOKUP(SAMPLE(SampTex, uv).a);
    return float4(c.rgb * c.a, c.a);
}

// Luma used for edge detection; transparent texels get a far-away value so
// sprite silhouettes count as edges.
float Y(float4 c)
{
    return c.a > 0.004 ? dot(c.rgb / c.a, float3(0.299, 0.587, 0.114)) * 48.0 : -100.0;
}

float neq(float a, float b) { return step(0.5, abs(a - b)); }
float cdf(float4 a, float4 b) { float4 t = abs(a - b); return t.r + t.g + t.b + t.a; }

// One xBR corner, in the orientation where the corner is at +x/+y of E:
// c0 = uv of E, s = signed texel step (mirrors the neighbourhood for the
// other three corners; the corner rule is symmetric under that mirror),
// fp = position inside E in that orientation. Returns premultiplied colour.
float4 xbr_corner(float2 c0, float2 s, float2 fp, float delta)
{
#define T(x, y) ptap(c0 + float2(x, y) * s)
#define L(x, y) Y(T(x, y))
    float4 E = T(0, 0), F = T(1, 0), H = T(0, 1);
    float e = Y(E), f = Y(F), h = Y(H);
    float b = L(0, -1), d = L(-1, 0), c = L(1, -1), g = L(-1, 1), i = L(1, 1);
    float i4 = L(2, 1), i5 = L(1, 2), h5 = L(0, 2), f4 = L(2, 0);
#undef L
#undef T
    float ir1  = neq(e, f) * neq(e, h);
    float ir2l = neq(e, g) * neq(d, g);
    float ir2u = neq(e, c) * neq(b, c);

    float fx45i = saturate((fp.y + fp.x       + delta - 1.75) / (2 * delta));
    float fx45  = saturate((fp.y + fp.x       + delta - 1.5 ) / (2 * delta));
    float fx30  = saturate((fp.y + 0.5 * fp.x + delta - 1.0 ) / (2 * delta));
    float fx60  = saturate((fp.y + 2.0 * fp.x + delta - 2.0 ) / (2 * delta));

    float wd1 = abs(e - c) + abs(e - g) + abs(i - h5) + abs(i - f4) + 4 * abs(h - f);
    float wd2 = abs(h - d) + abs(h - i5) + abs(f - i4) + abs(f - b) + 4 * abs(e - i);

    float edri = step(wd1, wd2) * ir1;
    float edr  = (1 - step(wd2, wd1)) * ir1;
    float edrl = step(2 * abs(f - g), abs(h - c)) * ir2l * edr;
    float edru = step(2 * abs(h - c), abs(f - g)) * ir2u * edr;

    float m = max(max(edrl * fx30, edru * fx60), max(edr * fx45, edri * fx45i));
    float px = step(abs(e - f), abs(e - h));
    return lerp(E, lerp(H, F, px), m);
}

// xBR colour (premultiplied) at continuous texel position p; delta = edge
// softness in texels. Of the four corner results, keep the one that changes
// E the most, as xBR does.
float4 xbr_at(float2 p, float delta)
{
    float2 ip = floor(p), fp = p - ip;
    float2 c0 = (ip + 0.5) * RF_TexSize.zw;
    float4 E = ptap(c0), res = E;
    float best = 0;
    [loop] for (int k = 0; k < 4; k++) {
        float2 sgn = float2(fmod(k, 2) * 2 - 1, step(2, k) * 2 - 1);
        float4 r = xbr_corner(c0, sgn * RF_TexSize.zw, 0.5 + sgn * (fp - 0.5), delta);
        float dd = cdf(E, r);
        if (dd > best) { best = dd; res = r; }
    }
    return res;
}

float4 filtered_xbr(float2 uv, float2 tpp)
{
    float2 p = uv * RF_TexSize.xy;
    tpp = clamp(tpp, 1e-4, 4);
    float delta = clamp(0.25 * max(tpp.x, tpp.y), 0.02, 0.5);
    float2 o = 0.25 * tpp;
    float4 c = 0;
    [loop] for (int k = 0; k < 4; k++) {
        float2 sgn = float2(fmod(k, 2) * 2 - 1, step(2, k) * 2 - 1);
        c += 0.25 * xbr_at(p + sgn * o, delta);
    }
    c.rgb /= max(c.a, 1e-4);
    return c;
}

// Pixel-perfect: reproduce the native 720p image scaled by a whole number.
// s = virtual pixel size in screen pixels. Each screen pixel takes the
// texture coordinate at the centre of its s x s block (sprites are flat
// quads, so extrapolating with the uv gradients is exact) and does the
// game's own nearest-texel lookup there.
float4 filtered_pp(float2 uv, float2 vpos, float2 duvx, float2 duvy)
{
    float s = RF_Params.z;
    float2 off = floor((vpos + 0.5) / s) * s + (s - 1) * 0.5 - vpos;
    float2 u = uv + duvx * off.x + duvy * off.y;
    float2 t = (floor(u * RF_TexSize.xy) + 0.5) * RF_TexSize.zw;
    return LOOKUP(SAMPLE(SampTex, t).a);
}

// RF_Params: x = sharp texel edges, y = xBR, z = pixel-perfect block size (0 = off)
float4 filtered(float2 uv, float2 vpos)
{
    float2 tpp = fwidth(uv * RF_TexSize.xy);
    float2 duvx = ddx(uv), duvy = ddy(uv);
    [branch] if (RF_Params.z >= 1) return filtered_pp(uv, vpos, duvx, duvy);
    [branch] if (RF_Params.y > 0.5) return filtered_xbr(uv, tpp);
    return filtered_bilinear(uv, tpp);
}
#else
float4 filtered(float2 uv) { return filtered_bilinear(uv, fwidth(uv * RF_TexSize.xy)); }
#endif

#if defined(KIND_A)
// ps_2_0: index lookup, kill transparent, out = v0 * pal + c0
float4 AddA : register(c0);
float4 main(float4 col : COLOR0, float2 uv : TEXCOORD0) : COLOR
{
    float4 c = filtered(uv);
    clip(c.a - 0.001);
    return col * c + AddA;
}

#elif defined(KIND_B)
// ps_3_0 character sprite: out = v1 * pal + AddColor
float4 AddColor : register(c7);
float4 main(float2 uv : TEXCOORD0, float4 col : COLOR0, float2 vpos : VPOS) : COLOR
{
    return col * filtered(uv, vpos) + AddColor;
}

#elif defined(KIND_C)
// ps_3_0 character sprite with tone overlays on two index ranges
sampler2D CompSamp  : register(s2);
sampler2D CompSamp2 : register(s3);
float4 CompColor  : register(c67);
float4 CompColor2 : register(c68);
float4 AddColorC  : register(c69);
float4 main(float4 col : COLOR0, float2 uv : TEXCOORD0, float2 uv1 : TEXCOORD1, float2 vpos : VPOS) : COLOR
{
    float4 t1 = SAMPLE(CompSamp, uv1) * CompColor;
    float4 t2 = SAMPLE(CompSamp2, uv1) * CompColor2;
    g_comp1 = t1.rgb * t1.a;
    g_comp2 = t2.rgb * t2.a;
    return filtered(uv, vpos) * col + AddColorC;
}

#elif defined(KIND_D)
// ps_2_0 effect sprite with mask fade (TimeRate c0, AlphaBlack^2 c1,
// CompColor c2, AddColor c3, HabaRate c4)
sampler2D MaskSamp : register(s2);
float4 TimeRate : register(c0);
float4 AlphaBlack2 : register(c1);
float4 CompColorD : register(c2);
float4 AddColorD : register(c3);
float4 HabaRate : register(c4);
float4 main(float4 col : COLOR0, float2 uv : TEXCOORD0, float2 uv1 : TEXCOORD1) : COLOR
{
    float4 c = filtered(uv);
    float4 m = tex2D(MaskSamp, uv1);
    float k = m.w * CompColorD.w * HabaRate.x * 100 + 1 - TimeRate.x;
    c.w = saturate(c.w * k);
    c.rgb = (-AlphaBlack2.x >= 0) ? c.rgb : c.rgb * c.w;
    return c * col + AddColorD;
}

#elif defined(KIND_E)
// ps_1_4 sprite: rgb/a = pal * v0, alpha forced to 0 where t1.x <= 0
float4 main(float2 uv : TEXCOORD0, float3 t1 : TEXCOORD1, float4 col : COLOR0) : COLOR
{
    float4 c = filtered(uv) * col;
    c.w = (-t1.x >= 0) ? 0 : c.w;
    return c;
}
#endif
