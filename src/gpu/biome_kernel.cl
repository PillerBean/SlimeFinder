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
    int x, int y, int z, int skipShift)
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

    return climate_to_biome(np, btSteps, btParam, btNodes, btLen, btOrder, btPlus1);
}

// ---------------------------------------------------------------------------
// production grid kernel: biome weight grid (1e9 fixed point, int64).
//
// Each work-item computes one output cell at block coordinate
//   bx = originX + ix*stepX, bz = originZ + iz*stepZ, by = yBlock
// and maps it the same way BiomeMap::biomeAtY / genAreaAtY does:
//   scale==1  : voronoiAccess3D(sha, bx, by, bz) -> sampleBiomeNoise(x4,y4,z4)
//   scale==4  : sampleBiomeNoise(floorDiv(bx,4), floorDiv(by,4), floorDiv(bz,4))
//   scale>4   : cubiomes genBiomeNoise3D coarse path (kept for compatibility)
//
// weightLut[biomeId] already holds the fixed-point spawn weight
//   llround(spawnWeight(biomeId, platform) * 1e9)
// computed on the host from the same SpawnWeights table the CPU callback uses.
// A negative biome id yields 0. singleBiomeId >= 0 skips all biome sampling and
// emits weightLut[singleBiomeId] (single-biome world type).
// ---------------------------------------------------------------------------

__kernel void biome_weights_grid(
    __global long *outWeight,
    __global const long *weightLut,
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
    const int scale,
    const int singleBiomeId)
{
    int gid = (int)get_global_id(0);
    if (gid >= w * h) return;
    int ix = gid % w;
    int iz = gid / w;
    int bx = originX + ix * stepX;
    int bz = originZ + iz * stepZ;

    int id;
    if (singleBiomeId >= 0) {
        id = singleBiomeId;
    } else {
        // BiomeMap::genAreaAtY only accepts scales {1,4,16,64}; anything else
        // is coerced to 4 (BiomeMap.cpp:397). Repeat that here for parity with
        // the current CPU path (the production host validates scale 1/4).
        int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
        if (s == 1) {
            int x4, y4, z4;
            voronoi_access3d(voronoiSha, bx, yBlock, bz, &x4, &y4, &z4);
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    x4, y4, z4, 0);
        } else if (s == 4) {
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    floor_div(bx, 4), floor_div(yBlock, 4), floor_div(bz, 4), 0);
        } else {
            // cubiomes genBiomeNoise3D for r.scale in {16,64}: scale=r.scale/4,
            // mid=scale/2, SAMPLE_NO_SHIFT, sequential previous-biome hint.
            int sc = s >> 2;
            int mid = sc >> 1;
            int xi = floor_div(bx, s) * sc + mid;
            int zi = floor_div(bz, s) * sc + mid;
            int yi = floor_div(yBlock, s);
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    xi, yi, zi, 1);
        }
    }

    long wv;
    if (id < 0) wv = 0;
    else if (id < 256) wv = weightLut[id];
    else wv = 1000000000L;
    outWeight[gid] = wv;
}

// =====================================================================================
// v3.19.x (strict-ring-gpu): single-player ring strict stages.
//
// These kernels live in the fp64 biome program because strict ring statistics and
// height refinement accumulate weights in double precision exactly like the CPU
// reference.  Biome weights are generated by chunkWeights (1:4 cell grid) and
// consumed here.  All block/chunk predicates reproduce SlimeEngine bit-for-bit
// (same Java LCG / Bedrock MT19937 fast path as sample_ring_scores).
// =====================================================================================

static inline int rs_floor_div16(int v)
{
    return v >= 0 ? (v >> 4) : -(((-v) + 15) >> 4);
}

static inline int rs_floor_div4(int v)
{
    return v >= 0 ? (v >> 2) : -(((-v) + 3) >> 2);
}

// floor(sqrt(v)) for v >= 0 using fp64 (cubiomes uses std::sqrt(double) the same way).
static inline int rs_isqrt(int v)
{
    if (v <= 0) return 0;
    return (int)floor(sqrt((double)v));
}

// ---------- Java slime predicate (identical to slime_kernel.cl) ----------
static inline ulong rs_java_row_base(long worldSeed, int cz)
{
    uint czu = (uint)cz;
    uint t3u = czu * czu;
    long t3s = (long)(int)t3u;
    uint t4u = czu * 389711u;
    long t4s = (long)(int)t4u;
    ulong b = (ulong)worldSeed;
    b += (ulong)((ulong)t3s * 4392871UL);
    b += (ulong)t4s;
    return b;
}

static inline ulong rs_java_x_tail(int x)
{
    uint xu = (uint)x;
    uint t1u = (xu * xu) * 4987142u;
    uint t2u = xu * 5947611u;
    return (ulong)(long)(int)t1u + (ulong)(long)(int)t2u;
}

static inline int rs_mod10_is_zero(uint bits)
{
    if ((bits & 1u) != 0u) return 0;
    return ((bits * 0xCCCCCCCDu) <= 0x33333333u) ? 1 : 0;
}

static inline int rs_java_mod10_from_lcg(ulong lcg, uint bits)
{
    if (bits >= 2147483640u) {
        const ulong kMask = 0xFFFFFFFFFFFFUL;
        ulong s = lcg & kMask;
        for (;;) {
            s = (s * 0x5DEECE66DUL + 0xBUL) & kMask;
            const uint b = (uint)(s >> 17u);
            const uint v = b % 10u;
            if (b - v + 9u < 0x80000000u) return v == 0 ? 1 : 0;
        }
    }
    return rs_mod10_is_zero(bits);
}

static inline ulong rs_java_lcg48(ulong x)
{
    const uint kMlo = 0xDEECE66Du;
    const uint kMhi = 5u;
    const uint kMlo16 = 0xE66Du;
    const uint lo = (uint)x;
    const uint hi = (uint)(x >> 32) & 0xFFFFu;
    const ulong p1 = (ulong)lo * (ulong)kMlo;
    const uint cross = ((uint)(lo * kMhi) + (uint)(hi * kMlo16)) & 0xFFFFu;
    return (p1 + ((ulong)cross << 32) + 0xBUL) & 0xFFFFFFFFFFFFUL;
}

static inline int rs_java_is_slime_from_base(ulong rowBase, int cx)
{
    ulong s = rowBase + rs_java_x_tail(cx);
    s ^= 987234911UL;
    const ulong lcg = rs_java_lcg48((s ^ 0x5DEECE66DUL) & 0xFFFFFFFFFFFFUL);
    const uint bits = (uint)(lcg >> 17);
    return rs_java_mod10_from_lcg(lcg, bits);
}

static inline int rs_java_is_slime(long worldSeed, int cx, int cz)
{
    return rs_java_is_slime_from_base(rs_java_row_base(worldSeed, cz), cx);
}

// ---------- Bedrock slime predicate (MT19937 fast path) ----------
static inline int rs_bedrock_is_slime(int cx, int cz)
{
    uint m0 = ((uint)cx * 0x1F1F1F1Fu) ^ (uint)cz;
    uint m1 = 1812433253u * (m0 ^ (m0 >> 30u)) + 1u;
    uint cur = m1;
    for (uint i = 2u; i <= 397u; ++i) {
        cur = 1812433253u * (cur ^ (cur >> 30u)) + i;
    }
    uint y = (m0 & 0x80000000u) | (m1 & 0x7FFFFFFFu);
    uint v = cur ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    v ^= (v >> 11u);
    v ^= (v << 7u) & 0x9D2C5680u;
    v ^= (v << 15u) & 0xEFC60000u;
    v ^= (v >> 18u);
    return (v % 10u) == 0u ? 1 : 0;
}

static inline int rs_slime(int version, long worldSeed, int cx, int cz)
{
    return (version == 0) ? rs_java_is_slime(worldSeed, cx, cz) : rs_bedrock_is_slime(cx, cz);
}

// ---------- 1) strict 1-block stats ----------
// centers: x,z block coordinates (count*2).  weights: count windows of gw*gw int64 (1e9
// fixed point, gap at index 0 must be 0; gw = (2*winRadius)/4 + 3) or ignored when
// useBiome==0.  Block loop order (dz ascending, x ascending over the same two spans as
// measureRowsImpl) matches the CPU reference so double accumulation is bit-identical
// for statBands==1 and within floating-point noise otherwise.
__kernel void ring_strict_stats(
    int version, long worldSeed,
    __global const int* centers, int count,
    int innerRadius, int outerRadius,
    __global const long* weights, int winRadius, int useBiome,
    int statBands,
    __global long* outBlocks, __global double* outWeight, __global int* outChunks)
{
    const int idx = (int)get_global_id(0);
    if (idx >= count) return;
    const int bx = centers[idx * 2];
    const int bz = centers[idx * 2 + 1];
    const int R = outerRadius;
    const int inner = innerRadius > 0 ? innerRadius : 0;
    const int R2 = R * R;
    const int inner2 = inner * inner;
    const int gw = (2 * winRadius) / 4 + 3;
    const int c4x0 = rs_floor_div4(bx - winRadius);
    const int c4z0 = rs_floor_div4(bz - winRadius);
    __global const long* wg = weights + (size_t)idx * (size_t)gw * (size_t)gw;

    long blocks = 0;
    double wsum = 0.0;
    // Replicate CPU measureStrictForCandidates' banded double summation exactly:
    // each band [r0,r1] (same row split) accumulates its own sum, then band sums are
    // added in order.  With flat weights identical to CPU this makes coveredWeight
    // bit-identical, so stable_sort tie order cannot drift.
    const int bands = statBands > 0 ? statBands : 1;
    const int rows = 2 * R + 1;
    for (int b = 0; b < bands; ++b) {
        const int r0 = -R + (rows * b) / bands;
        const int r1 = -R + (rows * (b + 1)) / bands - 1;
        double bandW = 0.0;
        long bandBlocks = 0;
    for (int dz = r0; dz <= r1; ++dz) {
        const int remOut = R2 - dz * dz;
        if (remOut < 0) continue;
        int halfOut = rs_isqrt(remOut);
        while ((halfOut + 1) * (halfOut + 1) + dz * dz <= R2) ++halfOut;
        while (halfOut > 0 && halfOut * halfOut + dz * dz > R2) --halfOut;
        int halfIn = -1;
        if (inner2 > 0) {
            const int remIn = inner2 - 1 - dz * dz;
            if (remIn >= 0) {
                halfIn = rs_isqrt(remIn);
                while ((halfIn + 1) * (halfIn + 1) + dz * dz <= inner2 - 1) ++halfIn;
                while (halfIn > 0 && halfIn * halfIn + dz * dz > inner2 - 1) --halfIn;
            }
        }
        const int z = bz + dz;
        const int cz = rs_floor_div16(z);
        const ulong rowBase = (version == 0) ? rs_java_row_base(worldSeed, cz) : 0UL;
        // Two x spans identical to measureRowsImpl::scanSpan.
        for (int seg = 0; seg < 2; ++seg) {
            int x0, x1;
            if (seg == 0) {
                const int cut = (halfIn + 1 > 1) ? (halfIn + 1) : 1;
                x0 = -halfOut;
                x1 = -cut;
            } else {
                x0 = (halfIn + 1 > 0) ? (halfIn + 1) : 0;
                x1 = halfOut;
            }
            if (x0 > x1) continue;
            int lastChunk = rs_floor_div16(bx + x0);
            int hit = (version == 0) ? rs_java_is_slime_from_base(rowBase, lastChunk)
                                     : rs_bedrock_is_slime(lastChunk, cz);
            for (int dx = x0; dx <= x1; ++dx) {
                const int x = bx + dx;
                const int cx = rs_floor_div16(x);
                if (cx != lastChunk) {
                    lastChunk = cx;
                    hit = (version == 0) ? rs_java_is_slime_from_base(rowBase, cx)
                                         : rs_bedrock_is_slime(cx, cz);
                }
                if (!hit) continue;
                ++bandBlocks;
                if (useBiome) {
                    const int gx = rs_floor_div4(x) - c4x0;
                    const int gz = rs_floor_div4(z) - c4z0;
                    if (gx >= 0 && gz >= 0 && gx < gw && gz < gw) {
                        bandW += (double)((float)((double)wg[(size_t)gz * gw + gx] * 1.0e-9));
                    } else {
                        bandW += 1.0; // CPU weightAt out-of-window fallback
                    }
                } else {
                    bandW += 1.0;
                }
            }
        }
    }
        blocks += bandBlocks;
        wsum += bandW;
    }

    // covered chunks: chunk rectangle intersects the annulus (countChunksInAnnulus).
    int nch = 0;
    const int c0x = rs_floor_div16(bx - R) - 1, c1x = rs_floor_div16(bx + R) + 1;
    const int c0z = rs_floor_div16(bz - R) - 1, c1z = rs_floor_div16(bz + R) + 1;
    const long inner2l = (long)inner * (long)inner;
    const long R2l = (long)R * (long)R;
    for (int gz = c0z; gz <= c1z; ++gz) {
        const ulong rowBase = (version == 0) ? rs_java_row_base(worldSeed, gz) : 0UL;
        for (int gx = c0x; gx <= c1x; ++gx) {
            const int hit = (version == 0) ? rs_java_is_slime_from_base(rowBase, gx)
                                           : rs_bedrock_is_slime(gx, gz);
            if (!hit) continue;
            const long x0 = (long)gx * 16L, x1 = x0 + 16L;
            const long z0 = (long)gz * 16L, z1 = z0 + 16L;
            const long nx = x0 > (long)bx ? x0 : (((long)bx > x1) ? x1 : (long)bx);
            const long nz = z0 > (long)bz ? z0 : (((long)bz > z1) ? z1 : (long)bz);
            const long dxn = nx - (long)bx, dzn = nz - (long)bz;
            const long dmin2 = dxn * dxn + dzn * dzn;
            const long ax0 = x0 - (long)bx, ax1 = x1 - (long)bx;
            const long az0 = z0 - (long)bz, az1 = z1 - (long)bz;
            const long fx = (ax0 < 0 ? -ax0 : ax0) > (ax1 < 0 ? -ax1 : ax1) ? x0 : x1;
            const long fz = (az0 < 0 ? -az0 : az0) > (az1 < 0 ? -az1 : az1) ? z0 : z1;
            const long fdx = fx - (long)bx, fdz = fz - (long)bz;
            const long dmax2 = fdx * fdx + fdz * fdz;
            if (dmin2 <= R2l && dmax2 >= inner2l) ++nch;
        }
    }

    outBlocks[idx] = blocks;
    outWeight[idx] = wsum;
    outChunks[idx] = nch;
}

// =====================================================================================
// v3.19.x (strict-ring-gpu): batched weight windows + height refinement.
//
// The per-candidate single kernels were dominated by launch latency and by scanning
// empty blocks; these batched kernels work on compact per-candidate block lists that
// are built on the GPU in CPU order (dz ascending, dx ascending) so double sums stay
// comparable with the CPU reference.
// =====================================================================================

// Per-candidate biome weight windows (1:4 grid for ring stats/height, or any integer
// step/scale combination supported by biome_weights_grid).  Work item = one output cell:
//   gid = candidate * cellsPer + (iz * cellsW + ix)
// Cell (ix,iz) of candidate c samples block (originX[c]+ix*stepX, yBlocks[c],
// originZ[c]+iz*stepZ) exactly like biome_weights_grid -> same 1e9 fixed-point weights.
__kernel void ring_biome_weight_windows(
    __global long *outWeight,
    __global const long *weightLut,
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
    __global const int *originX, __global const int *originZ, __global const int *yBlocks,
    const int count, const int cellsPer, const int cellsW, const int cellsH,
    const int stepX, const int stepZ,
    const int scale,
    const int singleBiomeId)
{
    const int gid = (int)get_global_id(0);
    if (gid >= count * cellsPer) return;
    const int ci = gid / cellsPer;
    const int locIdx = gid - ci * cellsPer;
    const int ix = locIdx % cellsW;
    const int iz = locIdx / cellsW;
    if (ix >= cellsW || iz >= cellsH) return;
    const int bx = originX[ci] + ix * stepX;
    const int bz = originZ[ci] + iz * stepZ;
    const int yBlock = yBlocks[ci];

    int id;
    if (singleBiomeId >= 0) {
        id = singleBiomeId;
    } else {
        int s = (scale == 1 || scale == 4 || scale == 16 || scale == 64) ? scale : 4;
        if (s == 1) {
            int x4, y4, z4;
            voronoi_access3d(voronoiSha, bx, yBlock, bz, &x4, &y4, &z4);
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    x4, y4, z4, 0);
        } else if (s == 4) {
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    floor_div(bx, 4), floor_div(yBlock, 4), floor_div(bz, 4), 0);
        } else {
            int sc = s >> 2;
            int mid = sc >> 1;
            int xi = floor_div(bx, s) * sc + mid;
            int zi = floor_div(bz, s) * sc + mid;
            int yi = floor_div(yBlock, s);
            id = sample_biome_noise(octData, perm, permH2, octStart, octCount, noiseAmp,
                                    splLoc, splDer, splMeta, splRoot,
                                    btSteps, btParam, btNodes, btLen, btOrder, btPlus1,
                                    xi, yi, zi, 1);
        }
    }

    long wv;
    if (id < 0) wv = 0;
    else if (id < 256) wv = weightLut[id];
    else wv = 1000000000L;
    outWeight[gid] = wv;
}

// ---------- height refinement: batched slime chunk maps ----------
// out layout: [candidate][chunkH][chunkW]; chunk window origin for candidate c is
// floorDiv16(center - win).
__kernel void ring_slime_chunks_batch(
    int version, long worldSeed,
    __global const int *centers, int count,
    int win, int chunkW, int chunkH,
    __global uchar *out)
{
    const int gid = (int)get_global_id(0);
    const int per = chunkW * chunkH;
    if (gid >= count * per) return;
    const int ci = gid / per;
    int rem = gid - ci * per;
    const int lx = rem % chunkW;
    const int lz = rem / chunkW;
    const int bx = centers[ci * 2];
    const int bz = centers[ci * 2 + 1];
    const int chunkMinX = rs_floor_div16(bx - win);
    const int chunkMinZ = rs_floor_div16(bz - win);
    out[gid] = (uchar)(rs_slime(version, worldSeed, chunkMinX + lx, chunkMinZ + lz) ? 1 : 0);
}

// ---------- height refinement: compact per-candidate block lists ----------
// One work item per candidate (single-threaded per candidate) scanning blocks in the
// exact CPU order (dz outer, dx inner) and appending slime blocks with weight > 0.
// Output arrays are indexed [candidate * maxBlocks + k]; counts[c] = number of blocks.
__kernel void ring_blocks_batch(
    __global const uchar *slimeChunks, int chunkW, int chunkH,
    __global const long *weights, int weightW, int weightH,
    __global const int *centers, int count,
    int win, int side, int useBiome,
    __global int *blockDx, __global int *blockDz, __global double *blockW,
    __global int *counts)
{
    const int ci = (int)get_global_id(0);
    if (ci >= count) return;
    const int bx = centers[ci * 2];
    const int bz = centers[ci * 2 + 1];
    const int chunkMinX = rs_floor_div16(bx - win);
    const int chunkMinZ = rs_floor_div16(bz - win);
    const int cellMinX = rs_floor_div4(bx - win);
    const int cellMinZ = rs_floor_div4(bz - win);
    __global const uchar *sm = slimeChunks + (size_t)ci * (size_t)chunkW * (size_t)chunkH;
    __global const long *wg = weights + (size_t)ci * (size_t)weightW * (size_t)weightH;
    const size_t base = (size_t)ci * (size_t)side * (size_t)side;
    int n = 0;
    for (int dz = -win; dz <= win; ++dz) {
        const int wz = bz + dz;
        const int cz = rs_floor_div16(wz);
        const int sz = cz - chunkMinZ;
        if (sz < 0 || sz >= chunkH) continue;
        const int gz4 = rs_floor_div4(wz) - cellMinZ;
        for (int dx = -win; dx <= win; ++dx) {
            const int wx = bx + dx;
            const int cx = rs_floor_div16(wx);
            const int sx = cx - chunkMinX;
            if (sx < 0 || sx >= chunkW) continue;
            if (sm[(size_t)sz * chunkW + sx] == 0) continue;
            double w = 1.0;
            if (useBiome) {
                const int gx4 = rs_floor_div4(wx) - cellMinX;
                if (gx4 >= 0 && gz4 >= 0 && gx4 < weightW && gz4 < weightH) {
                    w = (double)((float)((double)wg[(size_t)gz4 * weightW + gx4] * 1.0e-9));
                } else {
                    w = 1.0;
                }
                if (w <= 0.0) continue;
            }
            blockDx[base + (size_t)n] = dx;
            blockDz[base + (size_t)n] = dz;
            blockW[base + (size_t)n] = w;
            ++n;
        }
    }
    counts[ci] = n;
}

static inline int rs_min_height_strict_inner(int rho2, int inner)
{
    const int inner2 = inner * inner;
    if (rho2 >= inner2) return 0;
    return (int)floor(sqrt((double)(inner2 - rho2))) + 1;
}

// ---------- height refinement: batched H-profile eval ----------
// Work item = (candidate, offset index). offX/offZ are flat [count * nOff].
// fixedHeight >= 0: only that height (2D annulus = refineFixedHeightWeighted); else
// H=0..24 maximum (HeightRefiner::eval / tie rules identical to CPU).
__kernel void ring_height_eval_batch(
    __global const int *blockDx, __global const int *blockDz, __global const double *blockW,
    __global const int *counts, int maxBlocks,
    __global const int *offX, __global const int *offZ, int nOff,
    int count, int innerRadius, int outerRadius,
    int fixedHeight,
    __global double *outArea)
{
    const int gid = (int)get_global_id(0);
    if (gid >= count * nOff) return;
    const int ci = gid / nOff;
    const int t = gid - ci * nOff;
    const int ox = offX[gid];
    const int oz = offZ[gid];
    const int n = counts[ci];
    __global const int *dxs = blockDx + (size_t)ci * (size_t)maxBlocks;
    __global const int *dzs = blockDz + (size_t)ci * (size_t)maxBlocks;
    __global const double *ws = blockW + (size_t)ci * (size_t)maxBlocks;
    const int R = outerRadius;
    const int inner = innerRadius;
    const int R2 = R * R;
    if (fixedHeight >= 0) {
        // refineFixedHeightWeighted: direct 2D annulus at the fixed height:
        //   inner^2 <= rx^2 + rz^2 + h^2 <= outer^2 (inclusive, CPU exact comparison).
        const int inner2 = inner * inner;
        const int h2 = fixedHeight * fixedHeight;
        double area = 0.0;
        for (int k = 0; k < n; ++k) {
            const int rx = dxs[k] - ox, rz = dzs[k] - oz;
            const int d2 = rx * rx + rz * rz + h2;
            if (d2 < inner2 || d2 > R2) continue;
            area += ws[k];
        }
        outArea[gid] = area;
        return;
    }
    double diff[26];
    for (int i = 0; i < 26; ++i) diff[i] = 0.0;
    for (int k = 0; k < n; ++k) {
        const int rx = dxs[k] - ox, rz = dzs[k] - oz;
        const int rho2 = rx * rx + rz * rz;
        if (rho2 > R2) continue;
        const int hi2 = R2 - rho2;
        const int lo = rs_min_height_strict_inner(rho2, inner);
        int hi = (int)floor(sqrt((double)hi2));
        if (hi > 24) hi = 24;
        if (lo <= hi) {
            diff[lo] += ws[k];
            diff[hi + 1] -= ws[k];
        }
    }
    double cur = 0.0, best = 0.0;
    for (int h = 0; h <= 24; ++h) {
        cur += diff[h];
        if (cur > best) best = cur;
    }
    outArea[gid] = best;
}

// ---------- height refinement: batched final H-profile + block counts ----------
// One work item per candidate; ox/oz are the selected offsets.  Outputs
// outProf[c*25+h] and outCnt[c*25+h] (host derives finalH / bandLo..Hi / coveredBlocks
// exactly like HeightRefiner::refine).
__kernel void ring_height_profile_batch(
    __global const int *blockDx, __global const int *blockDz, __global const double *blockW,
    __global const int *counts, int maxBlocks,
    __global const int *oxs, __global const int *ozs,
    int count, int innerRadius, int outerRadius,
    __global double *outProf, __global long *outCnt)
{
    const int ci = (int)get_global_id(0);
    if (ci >= count) return;
    const int ox = oxs[ci];
    const int oz = ozs[ci];
    const int n = counts[ci];
    __global const int *dxs = blockDx + (size_t)ci * (size_t)maxBlocks;
    __global const int *dzs = blockDz + (size_t)ci * (size_t)maxBlocks;
    __global const double *ws = blockW + (size_t)ci * (size_t)maxBlocks;
    const int R = outerRadius;
    const int inner = innerRadius;
    const int R2 = R * R;
    double diff[26];
    long cnt[26];
    for (int i = 0; i < 26; ++i) {
        diff[i] = 0.0;
        cnt[i] = 0L;
    }
    for (int k = 0; k < n; ++k) {
        const int rx = dxs[k] - ox, rz = dzs[k] - oz;
        const int rho2 = rx * rx + rz * rz;
        if (rho2 > R2) continue;
        const int hi2 = R2 - rho2;
        const int lo = rs_min_height_strict_inner(rho2, inner);
        int hi = (int)floor(sqrt((double)hi2));
        if (hi > 24) hi = 24;
        if (lo <= hi) {
            diff[lo] += ws[k];
            diff[hi + 1] -= ws[k];
            cnt[lo] += 1L;
            cnt[hi + 1] -= 1L;
        }
    }
    double cur = 0.0;
    long curCnt = 0L;
    __global double *prof = outProf + (size_t)ci * 25u;
    __global long *cc = outCnt + (size_t)ci * 25u;
    for (int h = 0; h <= 24; ++h) {
        cur += diff[h];
        curCnt += cnt[h];
        prof[h] = cur;
        cc[h] = curCnt;
    }
}
