/* Exercise IDXGIOutput5::DuplicateOutput1 the way ClickShare does; dump one frame as BMP. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <d3d11.h>
#include <dxgi1_6.h>

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    ID3D11Device *dev; ID3D11DeviceContext *ctx; IDXGIDevice *dxdev; IDXGIAdapter *ad;
    IDXGIOutput *out; IDXGIOutput5 *out5; IDXGIOutputDuplication *dup;
    DXGI_FORMAT fmts[] = { DXGI_FORMAT_B8G8R8A8_UNORM };
    DXGI_OUTDUPL_DESC dd; DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource *res; ID3D11Texture2D *tex, *staging;
    D3D11_TEXTURE2D_DESC td; D3D11_MAPPED_SUBRESOURCE map; HRESULT hr; int i; DWORD t0;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                           D3D11_SDK_VERSION, &dev, NULL, &ctx);
    printf("D3D11CreateDevice %#lx\n", hr); if (FAILED(hr)) return 1;
    hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxdev); printf("QI IDXGIDevice %#lx\n", hr); if (FAILED(hr)) return 1;
    hr = IDXGIDevice_GetAdapter(dxdev, &ad); printf("GetAdapter %#lx\n", hr); if (FAILED(hr)) return 1;
    hr = IDXGIAdapter_EnumOutputs(ad, 0, &out); printf("EnumOutputs %#lx\n", hr); if (FAILED(hr)) return 1;
    hr = IDXGIOutput_QueryInterface(out, &IID_IDXGIOutput5, (void **)&out5); printf("QI IDXGIOutput5 %#lx\n", hr); if (FAILED(hr)) return 1;
    hr = IDXGIOutput5_DuplicateOutput1(out5, (IUnknown *)dev, 0, 1, fmts, &dup);
    printf("DuplicateOutput1 %#lx\n", hr); if (FAILED(hr)) return 1;
    IDXGIOutputDuplication_GetDesc(dup, &dd);
    printf("desc %ux%u fmt %u\n", dd.ModeDesc.Width, dd.ModeDesc.Height, dd.ModeDesc.Format);

    t0 = GetTickCount();
    for (i = 0; i < 30; i++)
    {
        hr = IDXGIOutputDuplication_AcquireNextFrame(dup, 500, &fi, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) { printf("timeout\n"); continue; }
        if (FAILED(hr)) { printf("AcquireNextFrame %#lx\n", hr); return 1; }
        if (i < 29) { IDXGIResource_Release(res); IDXGIOutputDuplication_ReleaseFrame(dup); }
    }
    printf("30 acquires in %lu ms\n", GetTickCount() - t0);

    IDXGIResource_QueryInterface(res, &IID_ID3D11Texture2D, (void **)&tex);
    ID3D11Texture2D_GetDesc(tex, &td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &staging);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)tex);
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
    printf("Map %#lx pitch %u\n", hr, map.RowPitch);
    {
        FILE *f = fopen(argc > 1 ? argv[1] : "frame.bmp", "wb");
        BITMAPFILEHEADER bf = { 0x4d42, 0, 0, 0, sizeof(bf) + sizeof(BITMAPINFOHEADER) };
        BITMAPINFOHEADER bi = { sizeof(bi), td.Width, -(LONG)td.Height, 1, 32, BI_RGB };
        unsigned y;
        bf.bfSize = bf.bfOffBits + td.Width * 4 * td.Height;
        fwrite(&bf, sizeof(bf), 1, f); fwrite(&bi, sizeof(bi), 1, f);
        for (y = 0; y < td.Height; y++) fwrite((BYTE *)map.pData + y * map.RowPitch, td.Width * 4, 1, f);
        fclose(f);
    }
    IDXGIOutputDuplication_ReleaseFrame(dup);
    printf("ok\n");
    return 0;
}
