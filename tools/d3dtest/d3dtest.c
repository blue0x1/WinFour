/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* d3dtest: clear a render target on the AMD adapter (VendorId 0x1002) and read it back. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
int main(int argc, char **argv) {
    FILE *o = fopen(argc > 1 ? argv[1] : "C:\\ps4amd\\d3dtest.txt", "w");
    IDXGIFactory1 *f; IDXGIAdapter1 *a = NULL, *t; UINT i;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) { fprintf(o, "no factory\n"); return 1; }
    for (i = 0; IDXGIFactory1_EnumAdapters1(f, i, &t) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d; IDXGIAdapter1_GetDesc1(t, &d);
        fprintf(o, "adapter %u: %ls vendor %04x dev %04x vram %llu MB\n", i, d.Description, d.VendorId, d.DeviceId,
                (unsigned long long)d.DedicatedVideoMemory >> 20);
        if (d.VendorId == 0x1002 && !a) a = t;
    }
    if (!a) { fprintf(o, "no AMD adapter\n"); fclose(o); return 1; }
    ID3D11Device *dev; ID3D11DeviceContext *ctx; D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    fprintf(o, "D3D11CreateDevice hr %08lx fl %x\n", hr, fl); fflush(o);
    if (FAILED(hr)) { fclose(o); return 1; }
    D3D11_TEXTURE2D_DESC td = {256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *rt, *st; ID3D11RenderTargetView *rtv;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
    LARGE_INTEGER fq, t0, t1; QueryPerformanceFrequency(&fq);
    int k, ok = 0;
    for (k = 0; k < 50; k++) {
        float c[4] = {(k % 5) / 4.0f, 0.5f, 0.25f, 1.0f};
        QueryPerformanceCounter(&t0);
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, c);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
        D3D11_MAPPED_SUBRESOURCE m;
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
        QueryPerformanceCounter(&t1);
        if (FAILED(hr)) { fprintf(o, "map %d hr %08lx\n", k, hr); break; }
        unsigned px = ((unsigned *)m.pData)[128 * (m.RowPitch / 4) + 128];
        unsigned want = (unsigned)((k % 5) * 255 / 4 + 0.5) | (128u << 8) | (64u << 16) | (255u << 24);
        if (k < 6 || k == 49) fprintf(o, "iter %d pixel %08x (want ~%08x) %.2f ms\n", k, px, want, (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart);
        if ((px & 0xff) == (want & 0xff) || (px & 0xff) + 1 == (want & 0xff) || (px & 0xff) == (want & 0xff) + 1) ok++;
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    fprintf(o, "matches %d/50, device removed reason %08lx\n", ok, ID3D11Device_GetDeviceRemovedReason(dev));
    fclose(o); return 0;
}
