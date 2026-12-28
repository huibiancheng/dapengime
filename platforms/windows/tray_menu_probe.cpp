/* 开发用：在任务栏里自动定位"蓝底白字"托盘图标，右键点击并截屏菜单
   用法: tray_menu <out.bmp>
   返回 0 = 找到图标并点击成功，1 = 没找到图标 */
#include <windows.h>
#include <cstdio>
#include <cstdlib>

static bool IsBrandBlue(BYTE r, BYTE g, BYTE b) {
    /* 图标底色 RGB(0x1F,0x5F,0xC0)，抗锯齿后会有偏差，给个范围 */
    return b > 140 && b < 230 && r < 70 && g > 55 && g < 125 && b > r + 90;
}

static void SaveBmp(int x, int y, int w, int h, const char* path) {
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY);
    SelectObject(mem, old);

    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(bi);
    bi.biWidth = w;
    bi.biHeight = -h;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP dib = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ o2 = SelectObject(dc, dib);
    BitBlt(dc, 0, 0, w, h, screen, x, y, SRCCOPY);

    BITMAPFILEHEADER fh = {};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(bi);
    fh.bfSize = fh.bfOffBits + w * h * 4;
    if (FILE* f = std::fopen(path, "wb")) {
        std::fwrite(&fh, sizeof(fh), 1, f);
        std::fwrite(&bi, sizeof(bi), 1, f);
        std::fwrite(bits, w * h * 4, 1, f);
        std::fclose(f);
    }
    SelectObject(dc, o2);
    DeleteObject(dib);
    DeleteDC(dc);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

int main(int argc, char** argv) {
    const char* out = argc > 1 ? argv[1] : "C:\\Users\\dpsuf\\AppData\\Local\\Temp\\tray_menu.bmp";
    const int W = GetSystemMetrics(SM_CXSCREEN);
    const int H = GetSystemMetrics(SM_CYSCREEN);

    /* 只在任务栏右半段找，避免命中壁纸里的蓝色 */
    /* 只扫任务栏条本身（高度约 48px），避免命中壁纸 */
    const int x0 = W - 700, y0 = H - 44, w = 700, h = 38;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, screen, x0, y0, SRCCOPY);
    SelectObject(mem, old);

    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(bi);
    bi.biWidth = w;
    bi.biHeight = -h;
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC dc2 = CreateCompatibleDC(screen);
    HGDIOBJ o2 = SelectObject(dc2, dib);
    BitBlt(dc2, 0, 0, w, h, screen, x0, y0, SRCCOPY);
    SelectObject(dc2, o2);
    DeleteDC(dc2);

    int sum_x = 0, sum_y = 0, cnt = 0;
    const BYTE* px = (const BYTE*)bits;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const BYTE* p = px + (y * w + x) * 4;
            if (IsBrandBlue(p[2], p[1], p[0])) {
                sum_x += x;
                sum_y += y;
                ++cnt;
            }
        }
    }
    DeleteObject(dib);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);

    if (cnt < 40) {
        std::printf("not found (blue pixels=%d)\n", cnt);
        return 1;
    }
    const int cx = x0 + sum_x / cnt;
    const int cy = y0 + sum_y / cnt;
    std::printf("icon at (%d,%d) blue=%d\n", cx, cy, cnt);

    POINT oldpt;
    GetCursorPos(&oldpt);
    SetCursorPos(cx, cy);
    Sleep(150);
    INPUT in[2] = {};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    SendInput(2, in, sizeof(INPUT));
    Sleep(900);
    {
        HWND fg = GetForegroundWindow();
        char cls[64] = {0};
        GetClassNameA(fg, cls, 64);
        std::printf("foreground class=%s\n", cls);
    }
    SaveBmp(W - 560, cy - 300, 540, 330, out);
    SetCursorPos(oldpt.x, oldpt.y);
    return 0;
}
