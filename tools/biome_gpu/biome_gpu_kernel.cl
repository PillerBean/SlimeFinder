// biome_gpu_kernel.cl - standalone prototype: Java 1.18+ overworld biome sampling
// on the GPU, ported from third_party/cubiomes (MIT).
//
// Scope of this prototype (see docs/research/gpu_biome_weight_feasibility_2026-12-26.md):
//   * 1.18+ multi-noise sampler (temperature/humidity/continentalness/erosion/
//     weirdness/shift double-perlin noises), the 1.18+ continentalness spline,
//     the climate->biome tree, and the 1.18+ 1:1 3D voronoi jitter.
//   * Outputs cubiomes biome ids and (optionally) spawnWeight(biomeId, Java)
//     looked up from a 256-entry double table, exactly like
//     `chunkWeight(cx,cz)` in MainWindowMultiFarm.inc.
//
// The host passes pre-initialized noise octave tables (initialized by cubiomes'
// setBiomeSeed on the CPU; this is one-off setup, not per-sample work), a
// flattened spline tree and the biome tree for the selected version. All
// per-sample arithmetic below is a line-by-line port of cubiomes and relies on
// IEEE double precision + no FP contraction:
//   #pragma OPENCL FP_CONTRACT OFF is required for bit-parity.
//
// Address-space note: compiled as OpenCL C 2.0 so private arrays can be passed
// to helper functions through the generic address space. Recursion is avoided
// (OpenCL forbids it): the spline walks a fixed stack and the biome tree is
// unrolled to its maximum depth (6 levels).

#pragma OPENCL EXTENSION cl_khr_fp64 : enable
#pragma OPENCL FP_CONTRACT OFF

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

static inline int floor_div(int v, int s)
{
    return v >= 0 ? v / s : -((-v + s - 1) / s);
}

static inline double lerp_d(double part, double from, double to)
{
    return from + part * (to - from);
}

static inline float peaks_and_valleys(float weirdness)
{
    // exact cubiomes expression: -(fabsf(fabsf(weirdness) - 0.6666667F) - 0.33333334F) * 3.0F
    // (OpenCL C spells the float overload "fabs").
    return -(fabs(fabs(weirdness) - 0.6666667F) - 0.33333334F) * 3.0F;
}

// ---------------------------------------------------------------------------
// Perlin noise (cubiomes noise.c, y==0 specialization: all six 1.18+ climate
// noises are sampled at y=0, so h2/d2/t2 come straight from the precomputed
// PerlinNoise fields, exactly like samplePerlinInternal's `d2 == 0.0` branch).
// ---------------------------------------------------------------------------

__constant double CEDGE_X[16] = {1.0,-1.0, 1.0,-1.0, 1.0,-1.0, 1.0,-1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0,-1.0, 0.0};
__constant double CEDGE_Y[16] = {1.0, 1.0,-1.0,-1.0, 0.0, 0.0, 0.0, 0.0, 1.0,-1.0, 1.0,-1.0, 1.0,-1.0, 1.0,-1.0};
__constant double CEDGE_Z[16] = {0.0, 0.0, 0.0, 0.0, 1.0, 1.0,-1.0,-1.0, 1.0, 1.0,-1.0,-1.0, 0.0, 1.0, 0.0,-1.0};

static inline double indexed_lerp(int idx, double d1, double d2, double d3)
{
    idx &= 0xf;
    return CEDGE_X[idx] * d1 + CEDGE_Y[idx] * d2 + CEDGE_Z[idx] * d3;
}

// Octave data layout (host-built):
//   octData[k*8 + 0..7] = a, b, c, d2, t2, amplitude, lacunarity, reserved
//   perm[k*260 + 0..256] = PerlinNoise.d[]
//   permH2[k] = PerlinNoise.h2
#define OCT_STRIDE 8
#define PERM_STRIDE 260

static inline double sample_perlin_3d(
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    int k,
    double d1,
    double d2_in,
    double d3)
{
    const __global double *od = octData + k * OCT_STRIDE;
    double pa = od[0], pb = od[1], pc = od[2];
    double d2;
    double t2;
    uchar h2;

    // samplePerlinInternal: when d2 == 0.0 it reuses the precomputed h2/d2/t2;
    // otherwise it folds in noise->b and recomputes them. All ordinary climate
    // samples pass y=0, but the second shift sample is called as
    // sampleDoublePerlin(shift, z, x, 0), i.e. with y = x != 0.
    if (d2_in == 0.0) {
        d2 = od[3];
        t2 = od[4];
        h2 = permH2[k];
    } else {
        d2 = d2_in + pb;
        double i2 = floor(d2);
        d2 -= i2;
        h2 = (uchar)(((uint)(int)i2) & 0xFFu);
        t2 = d2 * d2 * d2 * (d2 * (d2 * 6.0 - 15.0) + 10.0);
    }

    d1 += pa;
    d3 += pc;

    double i1 = floor(d1);
    double i3 = floor(d3);
    d1 -= i1;
    d3 -= i3;

    uchar h1 = (uchar)(((uint)(int)i1) & 0xFFu);
    uchar h3 = (uchar)(((uint)(int)i3) & 0xFFu);

    double t1 = d1 * d1 * d1 * (d1 * (d1 * 6.0 - 15.0) + 10.0);
    double t3 = d3 * d3 * d3 * (d3 * (d3 * 6.0 - 15.0) + 10.0);

    const __global uchar *idx = perm + (size_t)k * PERM_STRIDE;

    // same 8-corner lookup structure as samplePerlinInternal (uint8 arithmetic
    // is modulo 256 on assignment)
    uchar a1 = (uchar)(idx[h1] + h2);
    uchar b1 = (uchar)(idx[h1 + 1] + h2);

    uchar a2 = (uchar)(idx[a1] + h3);
    uchar b2 = (uchar)(idx[b1] + h3);
    uchar a3 = (uchar)(idx[a1 + 1] + h3);
    uchar b3 = (uchar)(idx[b1 + 1] + h3);

    double l1 = indexed_lerp((int)idx[a2],        d1,     d2,     d3);
    double l2 = indexed_lerp((int)idx[b2],        d1 - 1, d2,     d3);
    double l3 = indexed_lerp((int)idx[a3],        d1,     d2 - 1, d3);
    double l4 = indexed_lerp((int)idx[b3],        d1 - 1, d2 - 1, d3);
    double l5 = indexed_lerp((int)idx[a2 + 1],    d1,     d2,     d3 - 1);
    double l6 = indexed_lerp((int)idx[b2 + 1],    d1 - 1, d2,     d3 - 1);
    double l7 = indexed_lerp((int)idx[a3 + 1],    d1,     d2 - 1, d3 - 1);
    double l8 = indexed_lerp((int)idx[b3 + 1],    d1 - 1, d2 - 1, d3 - 1);

    l1 = lerp_d(t1, l1, l2);
    l3 = lerp_d(t1, l3, l4);
    l5 = lerp_d(t1, l5, l6);
    l7 = lerp_d(t1, l7, l8);

    l1 = lerp_d(t2, l1, l3);
    l5 = lerp_d(t2, l5, l7);

    return lerp_d(t3, l1, l5);
}

static inline double sample_octave(
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    int start, int count, double x, double y, double z)
{
    double v = 0.0;
    for (int i = 0; i < count; i++) {
        int k = start + i;
        double lf = octData[k * OCT_STRIDE + 6];
        double ax = x * lf;
        double ay = y * lf;
        double az = z * lf;
        double pv = sample_perlin_3d(octData, perm, permH2, k, ax, ay, az);
        v += octData[k * OCT_STRIDE + 5] * pv;
    }
    return v;
}

// noiseIdx: 0=temperature, 1=humidity, 2=continentalness, 3=erosion,
//           4=shift, 5=weirdness (cubiomes NP_* order).
// octStart[2*noiseIdx + 0/1] = first A/B octave, octCount likewise.
static inline double sample_double_perlin(
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    __global const int *octStart,
    __global const int *octCount,
    __global const double *noiseAmp,
    int noiseIdx,
    double x, double y, double z)
{
    // cubiomes: const double f = 337.0 / 331.0; octA(x) + octB(x*f)
    double f = 337.0 / 331.0;
    double v = 0.0;
    v += sample_octave(octData, perm, permH2,
                       octStart[2 * noiseIdx + 0], octCount[2 * noiseIdx + 0], x, y, z);
    v += sample_octave(octData, perm, permH2,
                       octStart[2 * noiseIdx + 1], octCount[2 * noiseIdx + 1],
                       x * f, y * f, z * f);
    return v * noiseAmp[noiseIdx];
}

// ---------------------------------------------------------------------------
// 1.18+ continentalness spline (cubiomes getSpline), iterative + fixed stack.
// ---------------------------------------------------------------------------

// splMeta: per node, 14 ints = { len, typ, val[0..11] }.
// len==1 is a FixSpline leaf whose value is stored in splLoc[node*12].
typedef struct {
    int node;
    int phase;
    int i;
    float f;
    float v0;
} SplFrame;

static float get_spline(
    int root,
    __global const float *splLoc,
    __global const float *splDer,
    __global const int *splMeta,
    const float vals[4])
{
    SplFrame st[64];
    int sp = 0;
    st[0].node = root;
    st[0].phase = 0;
    st[0].i = 0;
    st[0].f = 0.0f;
    st[0].v0 = 0.0f;
    sp = 1;

    float res = 0.0f;
    while (sp > 0) {
        SplFrame *fr = &st[sp - 1];
        const int node = fr->node;
        const int base = node * 14;
        const int len = splMeta[base];
        const int node12 = node * 12;

        if (fr->phase == 0) {
            if (len == 1) {
                res = splLoc[node12];
                sp--;
                continue;
            }
            float f = vals[splMeta[base + 1]];
            fr->f = f;
            int i = 0;
            for (; i < len; i++) {
                if (splLoc[node12 + i] >= f) break;
            }
            if (i == 0 || i == len) {
                if (i) i--;
                fr->i = i;
                fr->phase = 1;
                st[sp].node = splMeta[base + 2 + i];
                st[sp].phase = 0;
                st[sp].i = 0;
                st[sp].f = 0.0f;
                st[sp].v0 = 0.0f;
                sp++;
            } else {
                fr->i = i;
                fr->phase = 2;
                st[sp].node = splMeta[base + 2 + i - 1];
                st[sp].phase = 0;
                st[sp].i = 0;
                st[sp].f = 0.0f;
                st[sp].v0 = 0.0f;
                sp++;
            }
        } else if (fr->phase == 1) {
            float v = res;
            res = v + splDer[node12 + fr->i] * (fr->f - splLoc[node12 + fr->i]);
            sp--;
        } else if (fr->phase == 2) {
            fr->v0 = res;
            fr->phase = 3;
            st[sp].node = splMeta[base + 2 + fr->i];
            st[sp].phase = 0;
            st[sp].i = 0;
            st[sp].f = 0.0f;
            st[sp].v0 = 0.0f;
            sp++;
        } else {
            // mirrors: float g=loc[i-1], h=loc[i], k=(f-g)/(h-g);
            //          p=l*(h-g)-(o-n); q=-m*(h-g)+(o-n);
            //          float r = lerp(k,n,o) + k*(1.0F-k)*lerp(k,p,q);
            // where lerp() is cubiomes' double lerp (so the expression is
            // evaluated in double and rounded back to float on assignment).
            const int i = fr->i;
            const float f = fr->f;
            const float g = splLoc[node12 + i - 1];
            const float h = splLoc[node12 + i];
            const float k = (f - g) / (h - g);
            const float l = splDer[node12 + i - 1];
            const float m = splDer[node12 + i];
            const float n = fr->v0;
            const float o = res;
            const float p = l * (h - g) - (o - n);
            const float q = -m * (h - g) + (o - n);
            res = (float)(lerp_d((double)k, (double)n, (double)o) +
                          (double)(k * (1.0F - k)) * lerp_d((double)k, (double)p, (double)q));
            sp--;
        }
    }
    return res;
}

// ---------------------------------------------------------------------------
// 1.18+ climate -> biome tree (cubiomes get_np_dist / get_resulting_node /
// climateToBiome). The recursive tree search has a fixed max depth of 5; it is
// unrolled into grn0..grn5 to satisfy OpenCL's no-recursion rule.
// ---------------------------------------------------------------------------

static inline ulong np_dist(const long np[6],
                            __global const int *param,
                            __global const ulong *nodes,
                            int idx, int plus1)
{
    ulong ds = 0;
    ulong node = nodes[idx];
    for (int i = 0; i < 6; i++) {
        int j = (int)((node >> (8 * i)) & 0xFFUL);
        long a = np[i] - (long)param[2 * j + 1] + plus1;
        long b = (long)param[2 * j] - np[i];
        ulong d = a > 0 ? (ulong)a : (b > 0 ? (ulong)b : 0UL);
        d = d * d;
        ds += d;
    }
    return ds;
}

#define GRN_ARGS \
    const long np[6], __global const uint *steps, __global const int *param, \
    __global const ulong *nodes, const int len, const int order, const int plus1, \
    const int idx, const int alt, const ulong ds_in, const int depth

static int grn0(GRN_ARGS);
static int grn1(GRN_ARGS);
static int grn2(GRN_ARGS);
static int grn3(GRN_ARGS);
static int grn4(GRN_ARGS);
static int grn5(GRN_ARGS);

#define GRN_BODY(NEXT) \
    if (depth >= 8 || steps[depth] == 0) return idx; \
    uint step = 0; \
    int d = depth; \
    do { step = steps[d]; d++; } while (d < 7 && idx + (int)step >= len); \
    ulong node = nodes[idx]; \
    int inner = (int)(node >> 48); \
    int leaf = alt; \
    ulong ds = ds_in; \
    for (int i = 0; i < order; i++) { \
        ulong ds_inner = np_dist(np, param, nodes, inner, plus1); \
        if (ds_inner < ds) { \
            int leaf2 = NEXT(np, steps, param, nodes, len, order, plus1, inner, leaf, ds, d); \
            ulong ds_leaf2 = (inner == leaf2) ? ds_inner \
                                              : np_dist(np, param, nodes, leaf2, plus1); \
            if (ds_leaf2 < ds) { ds = ds_leaf2; leaf = leaf2; } \
        } \
        inner += (int)step; \
        if (inner >= len) break; \
    } \
    return leaf;

static int grn0(GRN_ARGS) { GRN_BODY(grn1) }
static int grn1(GRN_ARGS) { GRN_BODY(grn2) }
static int grn2(GRN_ARGS) { GRN_BODY(grn3) }
static int grn3(GRN_ARGS) { GRN_BODY(grn4) }
static int grn4(GRN_ARGS) { GRN_BODY(grn5) }
static int grn5(GRN_ARGS) { return idx; } // called at depth >= 5; cubiomes' steps[5] == 0

static int climate_to_biome(
    const long np[6],
    __global const uint *steps,
    __global const int *param,
    __global const ulong *nodes,
    const int len, const int order, const int plus1)
{
    int idx = grn0(np, steps, param, nodes, len, order, plus1, 0, 0, (ulong)(-1), 0);
    return (int)((nodes[idx] >> 48) & 0xFFUL);
}

// ---------------------------------------------------------------------------
// 1.18+ 3D voronoi mapping at 1:1 (cubiomes voronoiAccess3D + getVoronoiCell).
// ---------------------------------------------------------------------------

static inline ulong mc_step_seed(ulong s, ulong salt)
{
    return s * (s * 6364136223846793005UL + 1442695040888963407UL) + salt;
}

static inline void voronoi_cell(ulong sha, int a, int b, int c,
                                int *x, int *y, int *z, int sc)
{
    ulong s = sha;
    s = mc_step_seed(s, (ulong)(long)a);
    s = mc_step_seed(s, (ulong)(long)b);
    s = mc_step_seed(s, (ulong)(long)c);
    s = mc_step_seed(s, (ulong)(long)a);
    s = mc_step_seed(s, (ulong)(long)b);
    s = mc_step_seed(s, (ulong)(long)c);

    *x = (int)((((s >> 24) & 1023UL) - 512UL) * (ulong)sc);
    s = mc_step_seed(s, sha);
    *y = (int)((((s >> 24) & 1023UL) - 512UL) * (ulong)sc);
    s = mc_step_seed(s, sha);
    *z = (int)((((s >> 24) & 1023UL) - 512UL) * (ulong)sc);
}

static inline void voronoi_access3d(ulong sha, int x, int y, int z,
                                    int *x4, int *y4, int *z4)
{
    x -= 2;
    y -= 2;
    z -= 2;
    int pX = floor_div(x, 4);
    int pY = floor_div(y, 4);
    int pZ = floor_div(z, 4);
    int dx = (x - pX * 4) * 2560;
    int dy = (y - pY * 4) * 2560;
    int dz = (z - pZ * 4) * 2560;
    int ax = 0, ay = 0, az = 0;
    int dmin = 0x7FFFFFFF;

    for (int i = 0; i < 8; i++) {
        int bx = (i & 4) != 0;
        int by = (i & 2) != 0;
        int bz = (i & 1) != 0;
        int cx = pX + bx;
        int cy = pY + by;
        int cz = pZ + bz;
        int rx, ry, rz;
        voronoi_cell(sha, cx, cy, cz, &rx, &ry, &rz, 9);
        rx += dx - 10 * 1024 * bx;
        ry += dy - 10 * 1024 * by;
        rz += dz - 10 * 1024 * bz;
        int d = rx * rx + ry * ry + rz * rz;
        if (d < dmin) {
            dmin = d;
            ax = cx;
            ay = cy;
            az = cz;
        }
    }
    *x4 = ax;
    *y4 = ay;
    *z4 = az;
}

// ---------------------------------------------------------------------------
// sampleBiomeNoise (cubiomes biomenoise.c). `skipShift` corresponds to cubiomes'
// SAMPLE_NO_SHIFT flag, which genBiomeNoiseScaled enables for scale > 4 (the
// ring's coarse pre-sampling path).
// ---------------------------------------------------------------------------

static int sample_biome_noise(
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    __global const int *octStart,
    __global const int *octCount,
    __global const double *noiseAmp,
    __global const float *splLoc,
    __global const float *splDer,
    __global const int *splMeta,
    const int splRoot,
    __global const uint *btSteps,
    __global const int *btParam,
    __global const ulong *btNodes,
    const int btLen, const int btOrder, const int btPlus1,
    int x, int y, int z, int skipShift,
    __global double *dbg, __global int *dbgId)
{
    double px = (double)x;
    double pz = (double)z;
    double shx = 0.0, shz = 0.0;
    if (!skipShift) {
        // cubiomes:
        //   px += sampleDoublePerlin(&bn->climate[NP_SHIFT], x, 0, z) * 4.0;
        //   pz += sampleDoublePerlin(&bn->climate[NP_SHIFT], z, x, 0) * 4.0;
        // The second call has y = x (not 0), which is why the general 3D
        // perlin path is required for an exact port.
        shx = sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                   4, (double)x, 0.0, (double)z);
        shz = sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                   4, (double)z, (double)x, 0.0);
        px += shx * 4.0;
        pz += shz * 4.0;
    }

    float c = (float)sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                          2, px, 0.0, pz);
    float e = (float)sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                          3, px, 0.0, pz);
    float w = (float)sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                          5, px, 0.0, pz);

    float np_param[4];
    np_param[0] = c;
    np_param[1] = e;
    np_param[2] = (float)peaks_and_valleys(w);
    np_param[3] = w;

    // C: double off = getSpline(...) + 0.015F; the float+float addition happens
    // in float and is then widened to double on assignment.
    float spl = get_spline(splRoot, splLoc, splDer, splMeta, np_param);
    double off = (double)(spl + 0.015F);
    double d = 1.0 - (y * 4) / 128.0 - 83.0 / 160.0 + off;

    float t = (float)sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                          0, px, 0.0, pz);
    float h = (float)sample_double_perlin(octData, perm, permH2, octStart, octCount, noiseAmp,
                                          1, px, 0.0, pz);

    long np[6];
    np[0] = (long)(10000.0f * t);
    np[1] = (long)(10000.0f * h);
    np[2] = (long)(10000.0f * c);
    np[3] = (long)(10000.0f * e);
    np[4] = (long)(10000.0f * d);
    np[5] = (long)(10000.0f * w);

    int id = climate_to_biome(np, btSteps, btParam, btNodes, btLen, btOrder, btPlus1);
    if (dbg) {
        dbg[0] = (double)np[0];
        dbg[1] = (double)np[1];
        dbg[2] = (double)np[2];
        dbg[3] = (double)np[3];
        dbg[4] = (double)np[4];
        dbg[5] = (double)np[5];
        dbg[6] = px;
        dbg[7] = pz;
        dbg[8] = off;
        dbg[9] = d;
        dbg[10] = (double)c;
        dbg[11] = (double)e;
        dbg[12] = (double)w;
        dbg[13] = (double)t;
        dbg[14] = (double)h;
        dbg[15] = shx;
        dbg[16] = shz;
        dbg[17] = (double)spl;
        dbg[18] = (double)x;
        dbg[19] = (double)z;
    }
    if (dbgId) *dbgId = id;
    return id;
}

// ---------------------------------------------------------------------------
// grid kernel
//
// Each work-item computes one output cell at block coordinate
//   bx = originX + ix*stepX, bz = originZ + iz*stepZ, by = yBlock
// and maps it the same way BiomeMap::biomeAtY / genAreaAtY does:
//   scale==1  : voronoiAccess3D(sha, bx, by, bz) -> sampleBiomeNoise(x4,y4,z4)
//   scale==4  : sampleBiomeNoise(floorDiv(bx,4), floorDiv(by,4), floorDiv(bz,4))
//   scale>4   : cubiomes genBiomeNoise3D coarse path:
//               (floorDiv(bx,scale)*(scale/4)+scale/8, floorDiv(by,scale), ...)
//               with SAMPLE_NO_SHIFT (cubiomes genBiomeNoise3D(..., opt=1)).
//
// outWeight optionally receives spawnWeight(biomeId, Java) from weightLut[256]
// (0 for a negative biome id, mirroring the multi-farm callback).
// ---------------------------------------------------------------------------

__kernel void biome_grid(
    __global int *outBiome,
    __global double *outWeight,
    __global const double *weightLut,
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    __global const int *octStart,
    __global const int *octCount,
    __global const double *noiseAmp,
    __global const float *splLoc,
    __global const float *splDer,
    __global const int *splMeta,
    __global const uint *btSteps,
    __global const int *btParam,
    __global const ulong *btNodes,
    const int btLen, const int btOrder, const int btPlus1,
    const int splRoot,
    const ulong voronoiSha,
    const int originX, const int originZ, const int yBlock,
    const int w, const int h, const int stepX, const int stepZ,
    const int scale)
{
    int gid = (int)get_global_id(0);
    if (gid >= w * h) return;
    int ix = gid % w;
    int iz = gid / w;
    int bx = originX + ix * stepX;
    int bz = originZ + iz * stepZ;

    // BiomeMap::genAreaAtY only accepts scales {1,4,16,64}; anything else is
    // coerced to 4 (BiomeMap.cpp:397). Repeat that here so the GPU result is a
    // drop-in replacement for the current CPU path (including the quirky
    // placement of the ring's coarse weight grid).
    int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;

    int id;
    if (s == 1) {
        int x4, y4, z4;
        voronoi_access3d(voronoiSha, bx, yBlock, bz, &x4, &y4, &z4);
        id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                splLoc, splDer, splMeta, splRoot,
                                btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                x4, y4, z4, 0, 0, 0);
    } else if (s == 4) {
        id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                splLoc, splDer, splMeta, splRoot,
                                btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                floor_div(bx, 4), floor_div(yBlock, 4), floor_div(bz, 4), 0,
                                0, 0);
    } else {
        // cubiomes genBiomeNoise3D for r.scale in {16,64}: scale= r.scale/4,
        // mid=scale/2, SAMPLE_NO_SHIFT, and (in cubiomes) a sequential
        // previous-biome hint.
        int sc = s >> 2;
        int mid = sc >> 1;
        int xi = floor_div(bx, s) * sc + mid;
        int zi = floor_div(bz, s) * sc + mid;
        int yi = floor_div(yBlock, s);
        id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                splLoc, splDer, splMeta, splRoot,
                                btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                xi, yi, zi, 1, 0, 0);
    }

    outBiome[gid] = id;
    if (outWeight) {
        double wv;
        if (id < 0) wv = 0.0;
        else if (id < 256) wv = weightLut[id];
        else wv = 1.0;
        outWeight[gid] = wv;
    }
}

// Diagnostic kernel for parity debugging: samples one 1:4 biome point and dumps
// intermediate climate values (np[0..5], perturbed px/pz, spline offsets,
// climate floats, shift noise, raw spline result, inputs). Not used by the
// production-shaped biome_grid path; kept for the prototype's diagnostic mode.
__kernel void biome_debug(
    __global double *dbgOut,
    __global int *dbgId,
    __global const double *octData,
    __global const uchar *perm,
    __global const uchar *permH2,
    __global const int *octStart,
    __global const int *octCount,
    __global const double *noiseAmp,
    __global const float *splLoc,
    __global const float *splDer,
    __global const int *splMeta,
    __global const uint *btSteps,
    __global const int *btParam,
    __global const ulong *btNodes,
    const int btLen, const int btOrder, const int btPlus1,
    const int splRoot,
    const int x, const int y, const int z, const int skipShift)
{
    sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                       splLoc, splDer, splMeta, splRoot,
                       btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                       x, y, z, skipShift, dbgOut, dbgId);
}
