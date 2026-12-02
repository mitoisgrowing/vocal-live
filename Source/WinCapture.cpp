// Screen grab of a rectangle (physical pixels), kept apart because windows.h clashes with JUCE names.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <vector>
#include <algorithm>
#include <cstdint>

// Screen grab of a rectangle (screen coordinates, physical pixels) - composited, so GPU-drawn plugins come out right.
// Refuses when anything that isn't our own window covers the rectangle (other apps, popups), so a stale picture is kept instead.
bool vlCaptureWindow (void* hwnd, int x, int y, int w, int h, std::vector<uint32_t>& out)
{
    HWND top = (HWND) hwnd;
    if (w <= 0 || h <= 0 || GetForegroundWindow() != top) return false;
    const POINT pts[] = { { x + 3, y + 3 }, { x + w - 4, y + 3 }, { x + 3, y + h - 4 }, { x + w - 4, y + h - 4 }, { x + w / 2, y + h / 2 },
                          { x + w / 2, y + 3 }, { x + w / 2, y + h - 4 }, { x + 3, y + h / 2 }, { x + w - 4, y + h / 2 } };
    for (auto p : pts)
    {
        HWND at = WindowFromPoint (p);
        if (at == nullptr || GetAncestor (at, GA_ROOT) != top) return false;
    }
    HDC screen = GetDC (nullptr);
    HDC mem = CreateCompatibleDC (screen);
    HBITMAP bmp = CreateCompatibleBitmap (screen, w, h);
    HGDIOBJ old = SelectObject (mem, bmp);
    bool ok = BitBlt (mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) != 0;
    SelectObject (mem, old);
    BITMAPINFO bi {};
    bi.bmiHeader.biSize = sizeof (bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down rows
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.resize ((size_t) w * (size_t) h);
    ok = ok && GetDIBits (mem, bmp, 0, (UINT) h, out.data(), &bi, DIB_RGB_COLORS) == h;
    DeleteObject (bmp);
    DeleteDC (mem);
    ReleaseDC (nullptr, screen);
    return ok;
}

// Private bytes of this process in MB (what the app itself costs, plugins included).
int vlProcessMemoryMB()
{
    PROCESS_MEMORY_COUNTERS_EX pmc {};
    if (! K32GetProcessMemoryInfo (GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*) &pmc, sizeof (pmc))) return 0;
    return (int) (pmc.PrivateUsage / (1024 * 1024));
}
