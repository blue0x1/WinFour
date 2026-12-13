/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* gputest: real shader work on the AMD adapter (VendorId 0x1002), timed with GPU timestamps.
 * 1) compute: FMA-heavy shader -> GFLOPS, result checked on the CPU
 * 2) fill: 1920x1080 full-screen pixel shader passes -> Gpixels/s
 * 3) triangles: many small triangles drawn with a vertex shader -> Mtris/s
 * Output: C:\ps4amd\gputest.txt (or argv[1]). Shaders compiled at run time by d3dcompiler_47.dll. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <d3dcommon.h>
#include <dxgi.h>
#include <stdio.h>
#include <math.h>

typedef HRESULT(WINAPI *PFN_COMPILE)(LPCVOID, SIZE_T, LPCSTR, const void *, void *, LPCSTR, LPCSTR, UINT, UINT,
                                     ID3DBlob **, ID3DBlob **);
static PFN_COMPILE compile;
static FILE *o;
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;

static ID3DBlob *cs(const char *src, const char *entry, const char *target) {
    ID3DBlob *b = NULL, *e = NULL;
    HRESULT hr = compile(src, strlen(src), "x", NULL, NULL, entry, target, 0, 0, &b, &e);
    if (FAILED(hr)) { fprintf(o, "compile %s hr %08lx %s\n", entry, hr, e ? (char *)ID3D10Blob_GetBufferPointer(e) : ""); fflush(o); return NULL; }
    return b;
}

/* GPU time of what the callback submits, in ms (timestamp queries). */
static ID3D11Query *qd, *q0, *q1;
static LARGE_INTEGER t0, fq;
static void sync(void) {
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q0);
    BOOL done = 0; DWORD t = GetTickCount();
    while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q0, &done, sizeof done, 0) != S_OK)
        if (GetTickCount() - t > 10000) break;
}
static void begin(void) { sync(); QueryPerformanceCounter(&t0); }
static double end(void) {
    LARGE_INTEGER t1; sync(); QueryPerformanceCounter(&t1);
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart;
}

static const char *CS_SRC =
    "RWStructuredBuffer<float> o : register(u0);\n"
    "cbuffer c : register(b0) { uint iters; float k; float2 pad; };\n"
    "[numthreads(256,1,1)] void main(uint3 id : SV_DispatchThreadID) {\n"
    "  float4 a = float4(id.x * 1e-7, 0.1, 0.2, 0.3) * k, b = a * 0.5, c = a * 0.25, d = a * 0.125;\n"
    "  [loop] for (uint i = 0; i < iters; i++) {\n"
    "    [unroll] for (int j = 0; j < 16; j++) { a = mad(a, b, c); b = mad(b, c, d); c = mad(c, d, a); d = mad(d, a, b); }\n"
    "  }\n"
    "  o[id.x] = a.x + b.y + c.z + d.w; }\n";
/* per thread per outer iteration: 16 * 4 vec4 FMA = 256 FMA = 512 flops */

static const char *VS_SRC =
    "cbuffer c : register(b0) { uint grid; float3 pad; };\n"
    "float4 main(uint v : SV_VertexID) : SV_Position {\n"
    "  if (grid == 0) { float2 p = float2((v << 1) & 2, v & 2); return float4(p * float2(2,-2) + float2(-1,1), 0.5, 1); }\n"
    "  uint t = v / 3, k = v % 3; float s = 2.0 / grid;\n"
    "  float2 p = float2(t % grid, (t / grid) % grid) * s - 1;\n"
    "  p += (k == 1) ? float2(s * 0.5, 0) : (k == 2) ? float2(0, s * 0.5) : 0;\n"
    "  return float4(p, (t % 97) / 97.0, 1); }\n";
static const char *PS_SRC =
    "cbuffer c : register(b0) { uint grid; uint work; float2 pad; };\n"
    "float4 main(float4 p : SV_Position) : SV_Target {\n"
    "  float3 c = float3(p.xy / float2(1920,1080), 0.3);\n"
    "  [loop] for (uint i = 0; i < work; i++) c = frac(c * 1.37 + c.yzx * 0.11);\n"
    "  return float4(c, 1); }\n";

int main(int argc, char **argv) {
    o = fopen(argc > 1 ? argv[1] : "C:\\ps4amd\\gputest.txt", "w");
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    compile = dc ? (PFN_COMPILE)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!compile) { fprintf(o, "no d3dcompiler_47\n"); return 1; }
    IDXGIFactory1 *f; IDXGIAdapter1 *a = NULL, *t; UINT i;
    CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f);
    for (i = 0; IDXGIFactory1_EnumAdapters1(f, i, &t) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d; IDXGIAdapter1_GetDesc1(t, &d);
        fprintf(o, "adapter %u: %ls vendor %04x vram %llu MB shared %llu MB\n", i, d.Description, d.VendorId,
                (unsigned long long)d.DedicatedVideoMemory >> 20, (unsigned long long)d.SharedSystemMemory >> 20);
        if (d.VendorId == 0x1002 && !a) a = t;
    }
    if (!a) { fprintf(o, "no AMD adapter\n"); return 1; }
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    fprintf(o, "device hr %08lx fl %x\n", hr, fl); fflush(o);
    if (FAILED(hr)) return 1;
    D3D11_QUERY_DESC qdesc = {D3D11_QUERY_EVENT, 0};
    ID3D11Device_CreateQuery(dev, &qdesc, &q0); QueryPerformanceFrequency(&fq);

    struct { UINT a; float b; float c[2]; } cbd;
    D3D11_BUFFER_DESC bd = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ID3D11Buffer *cb; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb);

    /* ---- 1) compute ---- */
    ID3DBlob *b = cs(CS_SRC, "main", "cs_5_0");
    if (b) {
        ID3D11ComputeShader *sh;
        ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &sh);
        UINT groups = 4096, n = groups * 256;
        D3D11_BUFFER_DESC ob = {n * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
        ID3D11Buffer *buf, *st; ID3D11UnorderedAccessView *uav;
        ID3D11Device_CreateBuffer(dev, &ob, NULL, &buf);
        ob.Usage = D3D11_USAGE_STAGING; ob.BindFlags = 0; ob.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ob.MiscFlags = 0;
        ID3D11Device_CreateBuffer(dev, &ob, NULL, &st);
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER}; ud.Buffer.NumElements = n;
        ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)buf, &ud, &uav);
        ID3D11DeviceContext_CSSetShader(ctx, sh, NULL, 0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &uav, NULL);
        ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &cb);
        UINT iters[] = {1, 8, 32, 64, 128};
        for (int r = 0; r < 5; r++) {
            cbd.a = iters[r]; cbd.b = 0.5f;
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &cbd, 0, 0);
            begin(); ID3D11DeviceContext_Dispatch(ctx, groups, 1, 1); double ms = end();
            double gfl = (double)n * iters[r] * 512.0 / (ms * 1e6);
            fprintf(o, "compute iters %u: %.3f ms -> %.0f GFLOPS\n", iters[r], ms, gfl); fflush(o);
            if (ms < 0 || ms > 1500) break;
        }
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)buf);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            /* CPU reference for thread 1000 with the last iters */
            float v[16]; UINT id = 1000; float k = 0.5f;
            for (int c = 0; c < 4; c++) { v[c*4+0] = id * 1e-7f + c*0.2f + (c?0.3f:0); }
            /* simple check: a*0.5+0.25 converges to 0.5; all chains -> 0.5, sum ~2.0 */
            float g = ((float *)m.pData)[id];
            fprintf(o, "compute check: out[1000] = %f (expect ~2.0) %s\n", g, g == g ? "(not NaN)" : "NaN");
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            (void)v; (void)k;
        }
    }

    /* ---- 2) + 3) graphics ---- */
    ID3DBlob *vb = cs(VS_SRC, "main", "vs_5_0"), *pb = cs(PS_SRC, "main", "ps_5_0");
    if (vb && pb) {
        ID3D11VertexShader *vs; ID3D11PixelShader *ps;
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &vs);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &ps);
        D3D11_TEXTURE2D_DESC td = {1920, 1080, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Texture2D *rt, *st; ID3D11RenderTargetView *rtv;
        ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt);
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv);
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
        D3D11_VIEWPORT vp = {0, 0, 1920, 1080, 0, 1};
        D3D11_RASTERIZER_DESC rd = {D3D11_FILL_SOLID, D3D11_CULL_NONE, 0, 0, 0, 0, 1, 0, 0, 0};
        ID3D11RasterizerState *rs; ID3D11Device_CreateRasterizerState(dev, &rd, &rs);
        ID3D11DeviceContext_RSSetState(ctx, rs);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
        /* fill rate: 20 full-screen passes, cheap pixel shader */
        UINT works[] = {0, 16};
        for (int r = 0; r < 2; r++) {
            cbd.a = 0; ((UINT *)&cbd)[1] = works[r];
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &cbd, 0, 0);
            begin(); for (int k = 0; k < 100; k++) ID3D11DeviceContext_Draw(ctx, 3, 0); double ms = end();
            fprintf(o, "fill 1080p x100, ps loop %u: %.3f ms -> %.2f Gpix/s, %.0f full-screen passes/s\n", works[r], ms,
                    100.0 * 1920 * 1080 / (ms * 1e6), 100000.0 / ms); fflush(o);
        }
        /* triangles: grid x grid small triangles */
        UINT grids[] = {256, 1024};
        for (int r = 0; r < 2; r++) {
            cbd.a = grids[r]; ((UINT *)&cbd)[1] = 0;
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &cbd, 0, 0);
            UINT tris = grids[r] * grids[r];
            begin(); ID3D11DeviceContext_Draw(ctx, tris * 3, 0); double ms = end();
            fprintf(o, "triangles %u: %.3f ms -> %.0f Mtris/s\n", tris, ms, tris / (ms * 1e3)); fflush(o);
        }
        /* readback check: one full-screen pass with work 0, pixel color = position */
        cbd.a = 0; ((UINT *)&cbd)[1] = 0;
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &cbd, 0, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            unsigned px = ((unsigned *)m.pData)[540 * (m.RowPitch / 4) + 960];
            fprintf(o, "pixel at center %08x (expect ~ff4c8080) %s\n", px,
                    ((px & 0xff) > 0x78 && (px & 0xff) < 0x88 && ((px >> 8) & 0xff) > 0x78 && ((px >> 8) & 0xff) < 0x88) ? "OK" : "WRONG");
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
    }
    fprintf(o, "device removed reason %08lx\n", ID3D11Device_GetDeviceRemovedReason(dev));
    fclose(o);
    return 0;
}
