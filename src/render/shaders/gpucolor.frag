#version 440
// (Loops whose length is known only as they run are marked [[dont_unroll]]: Direct3D's compiler otherwise tries to unroll
// some of them, cannot, and refuses the whole shader, which left Windows without the GPU compositor.)
#extension GL_EXT_control_flow_attributes : require
// One colour step on a layer at its source size, as render/Processing does it on the CPU (straight colour, pixels
// without alpha left alone, premultiplied again after):
//   0  a decoded frame (16-bit RGBA, two RG16 texels a pixel) premultiplied, through the input transform's LUT if any
//   1  a LUT effect (.cube, 3D or 1D), clamped first when baked into another space, mixed by its strength
//   2  Color Correct, 3  Curves, 4  Hue Curves, 5  ASC CDL, 6  Invert, 7  Black & White, 8  Hue/Saturation, 9  Levels
//   10 a grade node's picture (table) mixed with what came into it (srcTex) through the node's mask and mix
// and a grade graph's steps between its nodes, as render/GradeGraph does them (keys are in red, 1 where there is none):
//   11 a node's key: its mask (on srcTex, the picture coming in) joined with the key it is given (table), by its mix
//   12 a node's picture (table) mixed with what came in (srcTex) through its key (maskTex)
//   13 a node's key shown: grey, under the picture's alpha
//   14 keys added (table and maskTex, or a constant), clamped to 1 or not
//   15 a parallel mixer's sums: what it has (table) and a branch (srcTex) by its key (maskTex)
//   16 a parallel mixer's picture: the weighted sum (srcTex) by the weights (maskTex), else the plain one (table)
//   17 a layer mixer's branch (table) blended onto what is under it (srcTex) where its key is (maskTex)
// and the keyers, which change the alpha as well: 18 Chroma Key, 19 Luma Key, 20 Screen Key (its matte shrunk, grown
// or softened beforehand in red of `table` where p[3].z or p[3].w says so), with the Screen Key's matte steps:
//   21 its matte, 22 a running minimum or maximum along a row or column, 23 a box blur along a row or column.
// and a decoded frame's Y′CbCr planes, as media/Image's ycbcrToRgba converts them: 24 the planes (Y in srcTex, Cb and
// Cr in table and maskTex, or both in table) to straight RGB, 25 that resampled along a row or column, 26 straight RGB
// (srcTex) as mode 0 takes a decoded frame (24 does that itself when p[8].z says so), 27 a decoded frame's straight
// colour (srcTex, or with p[1].x the 16-bit RGBA of mode 0 in src16) through its source stage, as render/FilmScan's
// invertNegative (p[1].y) then restoreFade (p[1].z) do it, in the frame's own curve p[1].w (sourceStageUniforms).
// 28 the picture kept only within its mask (times the mask: a compositing graph's mask node, render/CompositeRender).
// Through the effect's mask where it has one (p[13..15]): its shape drawn on the CPU (maskTex), an HSL qualifier on
// the colour as it comes in, inverted and faded, and the picture mixed with what the effect made by it (all four
// channels, premultiplied, as the CPU mixes them).
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform Params { vec4 p[16]; };
layout(binding = 1) uniform sampler2D srcTex;  // RGBA32F, premultiplied
layout(binding = 2) uniform sampler2D src16;   // RG16 (a Screen Key's clean plate, RGBA32F, where it has one)
layout(binding = 3) uniform sampler3D lut3;    // RGBA32F, red along x
layout(binding = 4) uniform sampler2D table;   // RGBA32F: a 1D LUT, or curve tables (one a channel)
layout(binding = 5) uniform sampler2D maskTex; // R32F: the mask's shape, the layer's size

float clamp01(float v) { return v > 0.0 ? min(v, 1.0) : 0.0; }  // (NaN to 0, as the CPU does)
float luma(vec3 c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b; }
float smoothstepCpu(float e0, float e1, float x) {
    if (e1 == e0) return x < e0 ? 0.0 : 1.0;
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0 - 2.0 * t);
}

// p[0]: y LUT size, z 1D, w clamp first; p[1].xyz domain min, p[2].xyz domain max.
vec3 applyLut(vec3 c) {
    if (p[0].w > 0.5) c = vec3(clamp01(c.r), clamp01(c.g), clamp01(c.b));
    const int n = int(p[0].y);
    vec3 u;
    for (int i = 0; i < 3; ++i) {
        const float span = p[2][i] - p[1][i];
        u[i] = clamp01(span > 0.0 ? (c[i] - p[1][i]) / span : c[i]) * float(n - 1);
    }
    if (p[0].z > 0.5) {
        vec3 o;
        for (int k = 0; k < 3; ++k) {
            const int i0 = min(n - 2, int(u[k]));
            const float f = u[k] - float(i0);
            o[k] = texelFetch(table, ivec2(i0, 0), 0)[k] * (1.0 - f) + texelFetch(table, ivec2(i0 + 1, 0), 0)[k] * f;
        }
        return o;
    }
    const int x0 = min(n - 2, int(u.x)), y0 = min(n - 2, int(u.y)), z0 = min(n - 2, int(u.z));
    const float fx = u.x - float(x0), fy = u.y - float(y0), fz = u.z - float(z0);
    // Tetrahedral (as the CPU's Lut3D::apply): a grey from greys only.
    const ivec3 o = ivec3(x0, y0, z0);
    ivec3 da, db;
    vec4 w;
    if (fx > fy) {
        if (fy > fz) { da = ivec3(1, 0, 0); db = ivec3(1, 1, 0); w = vec4(1.0 - fx, fx - fy, fy - fz, fz); }
        else if (fx > fz) { da = ivec3(1, 0, 0); db = ivec3(1, 0, 1); w = vec4(1.0 - fx, fx - fz, fz - fy, fy); }
        else { da = ivec3(0, 0, 1); db = ivec3(1, 0, 1); w = vec4(1.0 - fz, fz - fx, fx - fy, fy); }
    } else {
        if (fz > fy) { da = ivec3(0, 0, 1); db = ivec3(0, 1, 1); w = vec4(1.0 - fz, fz - fy, fy - fx, fx); }
        else if (fz > fx) { da = ivec3(0, 1, 0); db = ivec3(0, 1, 1); w = vec4(1.0 - fy, fy - fz, fz - fx, fx); }
        else { da = ivec3(0, 1, 0); db = ivec3(1, 1, 0); w = vec4(1.0 - fy, fy - fx, fx - fz, fz); }
    }
    return w.x * texelFetch(lut3, o, 0).rgb + w.y * texelFetch(lut3, o + da, 0).rgb + w.z * texelFetch(lut3, o + db, 0).rgb +
           w.w * texelFetch(lut3, o + ivec3(1, 1, 1), 0).rgb;
}

// Color Correct. p[1] exposure, contrast, pivot, saturation; p[2] offset, vibrance, tone on; p[3..6] lift, gamma
// (as 2 to the power), gain, white balance; the tone table (1025 over 0..2, rising) in the table's red.
float toneAt(float l) {
    if (l <= 0.0) return l + texelFetch(table, ivec2(0, 0), 0).r;
    if (l >= 2.0) return l - 2.0 + texelFetch(table, ivec2(1024, 0), 0).r;
    const float x = l * 1024.0 / 2.0;
    const int i = min(1023, int(x));
    const float a = texelFetch(table, ivec2(i, 0), 0).r, b = texelFetch(table, ivec2(i + 1, 0), 0).r;
    return a + (b - a) * (x - float(i));
}
vec3 colorCorrect(vec3 rgb) {
    vec3 c;
    for (int i = 0; i < 3; ++i) {
        float v = rgb[i] * p[1].x * p[6][i];
        v = v * p[5][i] + p[2].x;
        v = v + p[3][i] * (1.0 - v);
        v = v > 0.0 ? pow(v, 1.0 / p[4][i]) : v;
        v = (v - p[1].z) * p[1].y + p[1].z;
        c[i] = v;
    }
    float l = luma(c);
    if (p[2].z > 0.5) {
        const float to = toneAt(l);
        const float m = smoothstepCpu(0.02, 0.08, l), k = l > 1e-4 ? min(8.0, to / l) : 1.0;
        c = (c * k) * m + (c + to - l) * (1.0 - m);
        l = to;
    }
    float s = p[1].w;
    if (p[2].y != 0.0) {
        const float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
        const float cur = mx > 1e-4 ? clamp01((mx - mn) / mx) : 0.0;
        s *= max(0.0, 1.0 + p[2].y * (1.0 - cur) * (1.0 - cur));
    }
    return vec3(l) + (c - vec3(l)) * s;
}

// Curves (1024 segments): the master, then each channel's. p[1].x mix.
float curveAt(int ch, int row, float v, int n) {
    const float x = clamp01(v) * float(n);
    const int i = min(n - 1, int(x));
    const float f = x - float(i);
    return texelFetch(table, ivec2(i, row), 0)[ch] * (1.0 - f) + texelFetch(table, ivec2(i + 1, row), 0)[ch] * f;
}
// The same, carried on past either end at the end's slope (a floating-point picture's highlights).
float curveOn(int ch, float v) {
    const int n = 1024;
    if (v > 1.0) {
        const float e = texelFetch(table, ivec2(n, 0), 0)[ch];
        return e + (v - 1.0) * (e - texelFetch(table, ivec2(n - 1, 0), 0)[ch]) * float(n);
    }
    if (v < 0.0) {
        const float e = texelFetch(table, ivec2(0, 0), 0)[ch];
        return e + v * (texelFetch(table, ivec2(1, 0), 0)[ch] - e) * float(n);
    }
    return curveAt(ch, 0, v, n);
}
vec3 curves(vec3 c) {
    const vec3 n = vec3(curveOn(1, curveOn(0, c.r)), curveOn(2, curveOn(0, c.g)), curveOn(3, curveOn(0, c.b)));
    return c + (n - c) * p[1].x;
}

// Hue Curves (360 segments): hue against hue, saturation and luma in the first row's channels, luma against
// saturation in its alpha, saturation against saturation in the second row's red. p[1].x mix.
vec3 hueCurves(vec3 c) {
    const float v = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b)), ch = v - mn;
    if (v <= 0.0) return c;
    const float s = ch / v;
    float h = 0.0;
    if (ch > 1e-6) {
        if (v == c.r) h = mod((c.g - c.b) / ch + 6.0, 6.0);
        else if (v == c.g) h = (c.b - c.r) / ch + 2.0;
        else h = (c.r - c.g) / ch + 4.0;
        h /= 6.0;
    }
    const float l = luma(c);
    float nh = h + (curveAt(0, 0, h, 360) - 0.5);
    nh -= floor(nh);
    const float ns = clamp(s * 2.0 * curveAt(1, 0, h, 360) * 2.0 * curveAt(3, 0, l, 360) * 2.0 * curveAt(0, 1, s, 360), 0.0, 1.0);
    const float nv = v * max(0.0, 1.0 + (curveAt(2, 0, h, 360) - 0.5) * 2.0 * s);
    const float cc = nv * ns, hp = nh * 6.0, xx = cc * (1.0 - abs(mod(hp, 2.0) - 1.0)), m = nv - cc;
    vec3 o;
    const int sector = int(hp) % 6;
    if (sector == 0) o = vec3(cc, xx, 0.0);
    else if (sector == 1) o = vec3(xx, cc, 0.0);
    else if (sector == 2) o = vec3(0.0, cc, xx);
    else if (sector == 3) o = vec3(0.0, xx, cc);
    else if (sector == 4) o = vec3(xx, 0.0, cc);
    else o = vec3(cc, 0.0, xx);
    return c + (o + vec3(m) - c) * p[1].x;
}

// ASC CDL: p[1..3] slope, offset, power (rgb), p[1].w saturation.
vec3 cdl(vec3 c) {
    vec3 v;
    for (int i = 0; i < 3; ++i) {
        const float x = clamp01(c[i] * p[1][i] + p[2][i]);
        v[i] = p[3][i] == 1.0 ? x : pow(x, p[3][i]);
    }
    if (p[1].w != 1.0) {
        const float l = luma(v);
        v = vec3(clamp01(l + p[1].w * (v.r - l)), clamp01(l + p[1].w * (v.g - l)), clamp01(l + p[1].w * (v.b - l)));
    }
    return v;
}

// Hue/Saturation: p[1] cos and sin of the hue turn, saturation, lightness; p[2].x vibrance.
vec3 hueSat(vec3 c) {
    float y = 0.299 * c.r + 0.587 * c.g + 0.114 * c.b;
    const float i = 0.596 * c.r - 0.274 * c.g - 0.322 * c.b, q = 0.211 * c.r - 0.523 * c.g + 0.312 * c.b;
    float i2 = i * p[1].x - q * p[1].y, q2 = i * p[1].y + q * p[1].x;
    float s = p[1].z;
    if (p[2].x != 0.0) s *= 1.0 + p[2].x * (1.0 - clamp01(sqrt(i2 * i2 + q2 * q2) * 1.6));
    i2 *= s;
    q2 *= s;
    y += p[1].w * (p[1].w > 0.0 ? (1.0 - y) : y);
    return vec3(y + 0.956 * i2 + 0.621 * q2, y - 0.272 * i2 - 0.647 * q2, y - 1.106 * i2 + 1.703 * q2);
}

// Levels: p[1] input black, span, 1 / gamma; p[2] output black and white.
vec3 levels(vec3 c) {
    vec3 o;
    for (int k = 0; k < 3; ++k) {
        const float u = pow(clamp((c[k] - p[1].x) / p[1].y, 0.0, 1.0), p[1].z);
        o[k] = p[2].x + u * (p[2].y - p[2].x);
    }
    return o;
}

// The mask at this pixel (p[12].x: the effect has one): p[13] x shape drawn, y qualifier, z inverted, w opacity; p[14] hue centre and half width
// (degrees), softness, saturation low; p[15] saturation high, luma low and high.
float band(float v, float lo, float hi, float ramp) {
    if (v >= lo && v <= hi) return 1.0;
    const float o = v < lo ? lo - v : v - hi;
    return ramp <= 0.0 ? 0.0 : max(0.0, 1.0 - o / ramp);
}
float maskAt(ivec2 xy, vec3 c, float a) {
    float m = p[13].x > 0.5 ? texelFetch(maskTex, xy, 0).r : 1.0;
    if (p[13].y > 0.5) {
        if (a <= 1e-6) {
            m = 0.0;
        } else {
            const float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b)), ch = mx - mn;
            const float sat = mx > 1e-6 ? ch / mx : 0.0, l = luma(c);
            float hue = 0.0;
            if (ch > 1e-6) {
                if (mx == c.r) hue = 60.0 * mod((c.g - c.b) / ch + 6.0, 6.0);
                else if (mx == c.g) hue = 60.0 * ((c.b - c.r) / ch + 2.0);
                else hue = 60.0 * ((c.r - c.g) / ch + 4.0);
            }
            float dh = abs(hue - p[14].x);
            dh = min(dh, 360.0 - dh);
            const float soft = p[14].z;
            const float mh = p[14].y >= 180.0 ? 1.0 : band(dh, 0.0, p[14].y, 60.0 * soft + 1e-9);
            m *= mh * band(sat, p[14].w, p[15].x, 0.25 * soft) * band(l, p[15].y, p[15].z, 0.25 * soft);
        }
    }
    return (p[13].z > 0.5 ? 1.0 - m : m) * p[13].w;
}

// Blend modes as render/Processing's blendChannel (as gpucomposite.frag's).
float blendChannel(int mode, float cb, float cs) {
    if (mode == 1) return cb + cs;
    if (mode == 2) return cb * cs;
    if (mode == 3) return cb + cs - cb * cs;
    if (mode == 4) return cb <= 0.5 ? 2.0 * cb * cs : 1.0 - 2.0 * (1.0 - cb) * (1.0 - cs);
    if (mode == 5) return min(cb, cs);
    if (mode == 6) return max(cb, cs);
    if (mode == 7) return abs(cb - cs);
    if (mode == 8) {
        if (cs <= 0.5) return cb - (1.0 - 2.0 * cs) * cb * (1.0 - cb);
        const float dcb = cb <= 0.25 ? ((16.0 * cb - 12.0) * cb + 4.0) * cb : sqrt(max(cb, 0.0));
        return cb + (2.0 * cs - 1.0) * (dcb - cb);
    }
    if (mode == 9) return cs <= 0.5 ? 2.0 * cb * cs : 1.0 - 2.0 * (1.0 - cb) * (1.0 - cs);
    if (mode == 10) return cs >= 1.0 ? 1.0 : min(1.0, cb / (1.0 - cs));
    if (mode == 11) return cs <= 0.0 ? 0.0 : 1.0 - min(1.0, (1.0 - cb) / cs);
    if (mode == 12) return max(0.0, cb - cs);
    return cs;
}

// A grade graph's step (modes 11 to 17).
vec4 graphStep(ivec2 xy, int mode) {
    if (mode == 11) {
        // p[1]: y its own mask, z a key given, w inverted; p[2]: x gain, y how they join, z mix, w the key is a picture.
        const vec4 px = texelFetch(srcTex, xy, 0);
        const float a = px.a;
        const vec3 c = a > 0.0 ? px.rgb * (1.0 / a) : vec3(0.0);
        const float own = p[1].y > 0.5 ? maskAt(xy, c, a) : 1.0;
        float m = own;
        if (p[1].z > 0.5) {
            float kin = p[2].w > 0.5 ? texelFetch(table, xy, 0).r : 1.0;
            if (p[1].w > 0.5) kin = 1.0 - kin;
            kin *= p[2].x;
            const int join = int(p[2].y);
            m = join == 1 ? min(1.0, own + kin) : join == 2 ? max(0.0, own - kin) : join == 3 ? kin : own * kin;
        }
        if (p[2].z < 1.0) m *= p[2].z;
        return vec4(m);
    }
    if (mode == 12) {
        const vec4 o = texelFetch(srcTex, xy, 0);
        return o + (texelFetch(table, xy, 0) - o) * texelFetch(maskTex, xy, 0).r;
    }
    if (mode == 13) {
        // p[1].x: a key (else 1)
        const float a = texelFetch(srcTex, xy, 0).a;
        const float m = p[1].x > 0.5 ? texelFetch(maskTex, xy, 0).r : 1.0;
        return vec4(vec3(m * a), a);
    }
    if (mode == 14) {
        // p[1]: x a sum so far (else 0), y a key to add (else w), z clamped to 1
        const float acc = p[1].x > 0.5 ? texelFetch(table, xy, 0).r : 0.0;
        const float k = p[1].y > 0.5 ? texelFetch(maskTex, xy, 0).r : p[1].w;
        const float v = acc + k;
        return vec4(p[1].z > 0.5 ? min(1.0, v) : v);
    }
    if (mode == 15) {
        // p[1]: x a sum so far, y a key (else 1)
        const vec4 acc = p[1].x > 0.5 ? texelFetch(table, xy, 0) : vec4(0.0);
        const float w = p[1].y > 0.5 ? texelFetch(maskTex, xy, 0).r : 1.0;
        return acc + texelFetch(srcTex, xy, 0) * w;
    }
    if (mode == 16) {
        // p[1].x: how many branches
        const float w = texelFetch(maskTex, xy, 0).r;
        return w > 1e-6 ? texelFetch(srcTex, xy, 0) / w : texelFetch(table, xy, 0) / p[1].x;
    }
    // 17. p[1]: x blend mode, y a key (else 1)
    const vec4 d = texelFetch(srcTex, xy, 0), b = texelFetch(table, xy, 0);
    const float w = p[1].y > 0.5 ? texelFetch(maskTex, xy, 0).r : 1.0;
    if (w <= 0.0) return d;
    const float a = d.a, ab = b.a;
    const float ia = a > 0.0 ? 1.0 / a : 0.0, ib = ab > 0.0 ? 1.0 / ab : 0.0;
    vec3 o;
    for (int ch = 0; ch < 3; ++ch) {
        const float cb = d[ch] * ia, cs = b[ch] * ib;
        o[ch] = (cb + (blendChannel(int(p[1].x), cb, cs) - cb) * w) * a;
    }
    return vec4(o, a);
}

// A Screen Key's matte (p as mode 20's): 1 where the subject is, 0 on the screen.
// A Screen Key's clean plate's colour at xy (src16 where p[4].x says it has one: render/CleanPlate's keyerPlate).
vec3 plateColour(ivec2 xy) {
    const vec4 q = texelFetch(src16, xy, 0);
    return q.rgb / (q.a > 0.0 ? q.a : 1.0);
}
float screenMatte(vec3 c, float a, ivec2 xy) {
    if (a <= 0.0) return 0.0;
    const int dom = int(p[1].x), o1 = (dom + 1) % 3, o2 = (dom + 2) % 3;
    const float others = p[1].y * max(c[o1], c[o2]) + (1.0 - p[1].y) * min(c[o1], c[o2]);
    float here = p[1].w;
    if (p[4].x > 0.5) {  // (the plate's screen colour, where it is screen: p[4].y the least that counts)
        const vec3 q = plateColour(xy);
        const float lead = q[dom] - (p[1].y * max(q[o1], q[o2]) + (1.0 - p[1].y) * min(q[o1], q[o2]));
        if (lead >= p[4].y) here = lead;
    }
    const float m = clamp(1.0 - (c[dom] - others) / here * p[1].z, 0.0, 1.0);
    return clamp((m - p[2].x) / (p[2].y - p[2].x), 0.0, 1.0);
}

// Y′CbCr planes (mode 24). p[4] the luma and chroma planes' sizes; p[5] chroma subsampling and where its first sample
// sits (luma pixels); p[6] the texels' code scale (255 or 65535), the samples' shift (as a power of two), Cb and Cr in
// one plane; p[7] luma and chroma offsets and ranges; p[8] the matrix's red and blue weights.
float planeSample(sampler2D t, ivec2 at, int c) {
    return floor(floor(texelFetch(t, at, 0)[c] * p[6].x + 0.5) / p[6].y);
}
vec2 chromaAt(ivec2 at) {
    if (p[6].z > 0.5) return vec2(planeSample(table, at, 0), planeSample(table, at, 1));
    return vec2(planeSample(table, at, 0), planeSample(maskTex, at, 0));
}
// Keys' cubic (a = -0.5) at the four samples about a point f (0..1) past the second, as media/Image's.
vec4 cubicWeights(float f) {
    return vec4(((-0.5 * f + 1.0) * f - 0.5) * f, (1.5 * f - 2.5) * f * f + 1.0, ((-1.5 * f + 2.0) * f + 0.5) * f, (0.5 * f - 0.5) * f * f);
}
vec4 ycbcr(ivec2 xy) {
    const ivec2 cs = ivec2(p[4].zw);
    const float cx = (float(xy.x) - p[5].z) / p[5].x, cy = (float(xy.y) - p[5].w) / p[5].y;
    const int cx0 = int(floor(cx)), cy0 = int(floor(cy));
    const vec4 wx = cubicWeights(cx - float(cx0)), wy = cubicWeights(cy - float(cy0));
    // (down each of the four columns, then along them: the CPU's order)
    vec2 c = vec2(0.0);
    for (int i = 0; i < 4; ++i) {
        const int xi = clamp(cx0 - 1 + i, 0, cs.x - 1);
        vec2 v = vec2(0.0);
        for (int j = 0; j < 4; ++j) v += wy[j] * chromaAt(ivec2(xi, clamp(cy0 - 1 + j, 0, cs.y - 1)));
        c += wx[i] * v;
    }
    c = (c - vec2(p[7].z)) / p[7].w;  // (Cb, Cr)
    const float y = (planeSample(srcTex, xy, 0) - p[7].x) / p[7].y;
    const float kr = p[8].x, kb = p[8].y;
    const float r = y + 2.0 * (1.0 - kr) * c.y, bl = y + 2.0 * (1.0 - kb) * c.x;
    const float g = (y - kr * r - kb * bl) / (1.0 - kr - kb);
    return vec4(clamp01(r), clamp01(g), clamp01(bl), 1.0);
}
// Mode 25: srcTex resampled from p[4].x pixels to p[4].y along a row (p[4].z) or a column, as media/Image's
// resampleRgba: a tent of radius one source pixel, or the scale when shrinking, edges repeated.
vec4 resampled(ivec2 xy) {
    const int n = int(p[4].x), m = int(p[4].y);
    const bool row = p[4].z > 0.5;
    const float scale = float(n) / float(m), radius = max(1.0, scale);
    const float c = (float(row ? xy.x : xy.y) + 0.5) * scale - 0.5;
    const int j0 = int(ceil(c - radius)), j1 = int(floor(c + radius));
    vec4 acc = vec4(0.0);
    float sum = 0.0;
    [[dont_unroll]] for (int j = j0; j <= j1; ++j) {
        const float t = max(0.0, 1.0 - abs(float(j) - c) / radius);
        const int k = clamp(j, 0, n - 1);
        acc += texelFetch(srcTex, row ? ivec2(k, xy.y) : ivec2(xy.x, k), 0) * t;
        sum += t;
    }
    return acc / sum;
}
// A decoded frame's straight colour premultiplied, through the input transform's LUT if any (modes 0, 24 and 26).
vec4 decoded(vec3 s, float a) {
    if (p[3].y > 0.5 && a > 0.0) return vec4(applyLut(s) * a, a);
    return vec4(s * a, a);
}

// The Screen Key's matte steps (modes 21 to 23), as render/Processing's minMaxFilter and boxBlurPlane: the window
// held inside the picture. 22 and 23 have p[1]: the radius, a maximum (else a minimum), along a column (else a row).
vec4 matteStep(ivec2 xy, int mode) {
    if (mode == 21) {
        const vec4 px = texelFetch(srcTex, xy, 0);
        const float m = screenMatte(px.a > 0.0 ? px.rgb * (1.0 / px.a) : vec3(0.0), px.a, xy);
        return vec4(m, m, m, 1.0);
    }
    const int r = int(p[1].x);
    const bool column = p[1].z > 0.5;
    const ivec2 size = textureSize(srcTex, 0);
    const int at = column ? xy.y : xy.x, last = (column ? size.y : size.x) - 1;
    const int k0 = max(0, at - r), k1 = min(last, at + r);
    float v = texelFetch(srcTex, xy, 0).r;
    if (mode == 22) {
        const bool maximum = p[1].y > 0.5;
        [[dont_unroll]] for (int k = k0; k <= k1; ++k) {
            const float o = texelFetch(srcTex, column ? ivec2(xy.x, k) : ivec2(k, xy.y), 0).r;
            v = maximum ? max(v, o) : min(v, o);
        }
    } else {
        float acc = 0.0;
        [[dont_unroll]] for (int k = k0; k <= k1; ++k) acc += texelFetch(srcTex, column ? ivec2(xy.x, k) : ivec2(k, xy.y), 0).r;
        v = acc / float(k1 - k0 + 1);
    }
    return vec4(v, v, v, 1.0);
}

// Channel i of `v`, and the unit vector along it (a channel chosen at run time is changed through these: Direct3D's
// HLSL cannot write a vector's component by an index it does not know).
float channelOf(vec3 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
vec3 unitAlong(int i) { return vec3(i == 0 ? 1.0 : 0.0, i == 1 ? 1.0 : 0.0, i == 2 ? 1.0 : 0.0); }

// The keyers (modes 18 to 20), on the pixel's straight colour `c` and alpha `a`: what they make, premultiplied.
vec4 keyer(int mode, vec3 c, float a, ivec2 xy) {
    if (mode == 18) {
        // Chroma Key. p[1]: the key's Cb and Cr, the distance's scale, tolerance; p[2]: softness, spill, the key's
        // strongest channel, the matte shown.
        const float y = luma(c);
        const vec2 d2 = vec2((c.b - y) / 1.8556, (c.r - y) / 1.5748) - p[1].xy;
        const float nd = sqrt(dot(d2, d2)) / p[1].z;
        const float matte = smoothstepCpu(p[1].w, p[1].w + p[2].x, nd);
        vec3 o = c;
        if (p[2].y > 0.0) {
            const int dom = int(p[2].z);
            const float others = 0.5 * (channelOf(o, (dom + 1) % 3) + channelOf(o, (dom + 2) % 3)), own = channelOf(o, dom);
            if (own > others) o -= unitAlong(dom) * ((own - others) * p[2].y);
        }
        const float na = a * matte;
        return p[2].w > 0.5 ? vec4(vec3(na), 1.0) : vec4(o * na, na);
    }
    if (mode == 19) {
        // Luma Key. p[1]: threshold, softness, inverted.
        float m = smoothstepCpu(p[1].x - p[1].y, p[1].x + p[1].y, luma(c));
        if (p[1].z > 0.5) m = 1.0 - m;
        return vec4(c * (a * m), a * m);
    }
    // Screen Key. p[1]: the screen's channel, balance, gain, the screen's strength; p[2]: clip black and white,
    // despill, restore; p[3]: edge desaturation, the view (0 the result, 1 the matte, 2 status, with a plate 3 the plate
    // and 4 the screen evened out), and the matte's shrink (negative: grow) and blur radii (either set: the matte made
    // beforehand, in `table`); p[4] a clean plate in src16 and the least screen it counts; p[5] the key colour.
    const int dom = int(p[1].x), o1 = (dom + 1) % 3, o2 = (dom + 2) % 3;
    const int view = int(p[3].y);
    if (p[4].x > 0.5 && view >= 3) {
        // The plate (3), or the screen evened out by it (4: each channel by the key's over the plate's, at most four times).
        const vec3 q = plateColour(xy);
        if (view == 3) return vec4(q, 1.0);
        return vec4(c * a * (p[5].xyz / max(q, 0.25 * p[5].xyz + 1e-4)), a);
    }
    const float m = p[3].z != 0.0 || p[3].w != 0.0 ? texelFetch(table, xy, 0).r : screenMatte(c, a, xy);
    const float na = a * m;
    if (view == 1) return vec4(vec3(na), 1.0);
    if (view == 2) return vec4(vec3(na < 0.02 ? 0.0 : na > 0.98 ? 1.0 : 0.5), 1.0);
    vec3 o = c;
    const float before = luma(o);
    const float limit = p[1].y * max(channelOf(o, o1), channelOf(o, o2)) + (1.0 - p[1].y) * min(channelOf(o, o1), channelOf(o, o2));
    if (channelOf(o, dom) > limit) o -= unitAlong(dom) * ((channelOf(o, dom) - limit) * p[2].z);
    o += vec3((before - luma(o)) * p[2].w);
    if (p[3].x > 0.0) {
        const float edge = 4.0 * m * (1.0 - m) * p[3].x, l = luma(o);
        o += (vec3(l) - o) * edge;
    }
    return vec4(o * na, na);
}

// ---- The source stage (27) ----
// The display curves' functions, as gpufilter.frag's toLinearTf and fromLinearTf (render/ColorSpace's toLinear and
// fromLinear: below black as black): 0 BT.1886, 1 sRGB, 2 linear, 3 PQ (203 nits 1), 4 HLG (scene light), 22 a power of
// 563/256.
const float kM1 = 2610.0 / 16384.0, kM2 = 2523.0 / 4096.0 * 128.0, kC1 = 3424.0 / 4096.0, kC2 = 2413.0 / 4096.0 * 32.0,
            kC3 = 2392.0 / 4096.0 * 32.0;
const float kHa = 0.17883277, kHb = 1.0 - 4.0 * 0.17883277, kHc = 0.55991073;
float powPos(float x, float y) { return x > 0.0 ? pow(x, y) : 0.0; }
float toLinearTf(int tf, float v) {
    if (tf == 0) return powPos(v, 2.4);
    if (tf == 1) {
        v = max(v, 0.0);
        return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    }
    if (tf == 3) {
        const float q = powPos(clamp(v, 0.0, 1.0), 1.0 / kM2);
        return 10000.0 * powPos(max(q - kC1, 0.0) / (kC2 - kC3 * q), 1.0 / kM1) / 203.0;
    }
    if (tf == 4) {
        v = clamp(v, 0.0, 1.0);
        return v <= 0.5 ? v * v / 3.0 : (exp((v - kHc) / kHa) + kHb) / 12.0;
    }
    if (tf == 22) return powPos(v, 563.0 / 256.0);
    return v;
}
float fromLinearTf(int tf, float l) {
    if (tf == 0) return powPos(l, 1.0 / 2.4);
    if (tf == 1) {
        l = max(l, 0.0);
        return l <= 0.0031308 ? 12.92 * l : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
    }
    if (tf == 3) {
        const float y = powPos(clamp(l * 203.0 / 10000.0, 0.0, 1.0), kM1);
        return pow((kC1 + kC2 * y) / (1.0 + kC3 * y), kM2);
    }
    if (tf == 4) {
        const float e = max(l, 0.0);
        return e <= 1.0 / 12.0 ? sqrt(3.0 * e) : kHa * log(12.0 * e - kHb) + kHc;
    }
    if (tf == 22) return powPos(l, 256.0 / 563.0);
    return l;
}
// ln(1 + x) and e^x - 1, exact near 0.
float log1pOf(float x) { return abs(x) < 1e-2 ? x * (1.0 - x * (0.5 - x * (1.0 / 3.0 - x * 0.25))) : log(1.0 + x); }
float expm1Of(float x) { return abs(x) < 1e-2 ? x * (1.0 + x * (0.5 + x * (1.0 / 6.0 + x / 24.0))) : exp(x) - 1.0; }
// Film Negative (p[2].xyz the base's light and p[7].xyz its code values, p[2].w the scan's encoding: 0 linear, 1
// printing density, else the curve; p[3].x its gamma, y the black it lifts, z the print's gain), then Faded Colour Restore (p[4].xyz each channel's low
// level, p[5].xyz its span, p[6].xyz its gamma; p[4].w and p[5].w the reference channel's low level and range; p[3].w
// the strength), each channel by itself.
vec3 sourceStage(vec3 c) {
    const int tf = int(p[1].w);
    const float kMostDensity = 2.046, kLn10 = 2.30258509299;
    for (int i = 0; i < 3; ++i) {
        float v = c[i];
        if (p[1].y > 0.5) {
            // The density over the base (as the log of their lights' ratio), and the light from it, near the base's
            // own colour from the code values' difference where the curve allows, not as a difference of near equals:
            // light there is near black, where a display curve is steep.
            const float b = p[7][i];
            float L;
            if (p[2].w < 0.5) L = v > 1e-9 && b > 1e-9 ? log1pOf((b - v) / v) : log(p[2][i] / max(1e-9, v));
            else if (p[2].w < 1.5) L = (v - b) * kMostDensity * kLn10;
            else if ((tf == 0 || tf == 2 || tf == 22) && v > 1e-6 && b > 1e-6) L = (tf == 0 ? 2.4 : tf == 22 ? 563.0 / 256.0 : 1.0) * log1pOf((b - v) / v);
            else if (tf == 1 && v > 0.04045 && b > 0.04045) L = 2.4 * log1pOf((b - v) / (v + 0.055));
            else L = log(p[2][i] / max(1e-9, toLinearTf(tf, v)));
            const float d = clamp(L / kLn10, 0.0, kMostDensity);
            const float light = p[3].y * expm1Of(d / p[3].x * kLn10) / (1.0 - p[3].y) * p[3].z;
            v = fromLinearTf(tf, light);
        }
        if (p[1].z > 0.5) {
            const float n = (v - p[4][i]) / p[5][i];
            const float m = n <= 0.0 ? n : n >= 1.0 ? 1.0 + (n - 1.0) * p[6][i] : pow(n, p[6][i]);
            v += p[3].w * (p[4].w + p[5].w * m - v);
        }
        c[i] = v;
    }
    return c;
}

void main() {
    const ivec2 xy = ivec2(gl_FragCoord.xy);
    const int mode = int(p[0].x);
    if (mode >= 24) {
        if (mode == 25) {
            fragColor = resampled(xy);
            return;
        }
        if (mode == 28) {
            const vec4 px = texelFetch(srcTex, xy, 0);
            const vec3 c = px.a > 0.0 ? px.rgb * (1.0 / px.a) : vec3(0.0);
            fragColor = px * maskAt(xy, c, px.a);
            return;
        }
        if (mode == 27) {
            vec4 c = texelFetch(srcTex, xy, 0);
            if (p[1].x > 0.5) {
                const vec4 lo = texelFetch(src16, ivec2(xy.x * 2, xy.y), 0), hi = texelFetch(src16, ivec2(xy.x * 2 + 1, xy.y), 0);
                c = vec4(lo.r, lo.g, hi.r, hi.g);
            }
            if (c.a > 0.0) c.rgb = sourceStage(c.rgb);
            fragColor = c;
            return;
        }
        const vec4 c = mode == 24 ? ycbcr(xy) : texelFetch(srcTex, xy, 0);
        fragColor = mode == 26 || p[8].z > 0.5 ? decoded(c.rgb, c.a) : c;
        return;
    }
    if (mode >= 21) {
        fragColor = matteStep(xy, mode);
        return;
    }
    if (mode >= 18) {
        const vec4 px = texelFetch(srcTex, xy, 0);
        const float a = px.a;
        if (a <= 0.0 && (mode != 20 || int(p[3].y) == 0)) {  // (a Screen Key's matte or status view shows it)
            fragColor = px;
            return;
        }
        const vec3 c = a > 0.0 ? px.rgb * (1.0 / a) : vec3(0.0);
        const vec4 made = keyer(mode, c, a, xy);
        fragColor = p[12].x > 0.5 ? px + (made - px) * maskAt(xy, c, a) : made;
        return;
    }
    if (mode >= 11) {
        fragColor = graphStep(xy, mode);
        return;
    }
    if (mode == 0) {
        const vec4 lo = texelFetch(src16, ivec2(xy.x * 2, xy.y), 0), hi = texelFetch(src16, ivec2(xy.x * 2 + 1, xy.y), 0);
        const vec3 s = vec3(lo.r, lo.g, hi.r);
        fragColor = decoded(s, hi.g);
        return;
    }
    const vec4 px = texelFetch(srcTex, xy, 0);
    const float a = px.a;
    if (mode == 10) {
        const vec3 c = a > 0.0 ? px.rgb * (1.0 / a) : vec3(0.0);
        fragColor = px + (texelFetch(table, xy, 0) - px) * maskAt(xy, c, a);
        return;
    }
    if (a <= 0.0) {
        fragColor = px;
        return;
    }
    const vec3 c = px.rgb * (1.0 / a);
    vec3 o;
    if (mode == 1) o = c + (applyLut(c) - c) * p[3].x;
    else if (mode == 2) o = colorCorrect(c);
    else if (mode == 3) o = curves(c);
    else if (mode == 4) o = hueCurves(c);
    else if (mode == 5) o = cdl(c);
    else if (mode == 6) o = c + (vec3(1.0) - 2.0 * c) * p[1].x;
    else if (mode == 7) o = c + (luma(c) * p[2].xyz - c) * p[1].x;
    else if (mode == 8) o = hueSat(c);
    else o = levels(c);
    const vec4 made = vec4(o * a, a);
    fragColor = p[12].x > 0.5 ? px + (made - px) * maskAt(xy, c, a) : made;
}
