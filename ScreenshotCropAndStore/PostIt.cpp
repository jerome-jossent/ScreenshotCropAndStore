#include "PostIt.h"
#include <windowsx.h>
#include <shellapi.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comctl32.lib")
// Contrôles communs v6 : le slider d'opacité prend le style visuel moderne de Windows.
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace
{
    constexpr wchar_t kClassName[] = L"ScreenshotCropAndStorePostItClass";
    constexpr wchar_t kFlyoutClassName[] = L"ScreenshotCropAndStoreOpacityFlyoutClass";

    // Contour fin AJOUTÉ autour de l'image (la fenêtre = image + contour) : il ne recouvre
    // donc aucun pixel de la capture. Sans lui, un post-it clair sur un fond clair serait
    // invisible. Mettre kDrawThinBorder à false pour une fenêtre strictement sans bord.
    constexpr bool kDrawThinBorder = true;
    constexpr COLORREF kBorderColor = RGB(70, 70, 70);
    constexpr int kBorderPx = kDrawThinBorder ? 1 : 0;   // épaisseur du contour, en pixels physiques

    constexpr int kMinOpacityPercent = 15;               // opacité minimale
    constexpr double kMinOpacity = kMinOpacityPercent / 100.0;
    constexpr double kOpacityPerNotch = 0.10;            // Alt + molette : variation par cran
    constexpr double kZoomPerNotch = 1.10;               // molette : facteur de zoom par cran
    constexpr int kGripAt96Dpi = 8;                      // zone de redimensionnement (px à 96 DPI)
    constexpr int kSliderWidthPx = 200;                  // largeur du slider d'opacité (pixels physiques)

    // Attributs DWM (valeurs recopiées ici pour ne pas dépendre de la version du SDK).
    constexpr DWORD kDwmCornerPreference = 33;     // DWMWA_WINDOW_CORNER_PREFERENCE
    constexpr DWORD kDwmBorderColor = 34;          // DWMWA_BORDER_COLOR
    constexpr int kDwmDoNotRound = 1;              // DWMWCP_DONOTROUND
    constexpr DWORD kDwmColorNone = 0xFFFFFFFE;    // DWMWA_COLOR_NONE

    enum : UINT
    {
        kCmdClose = 1,
        kCmdTopmost,
        kCmdActualSize,
        kCmdOpacity,
        kCmdClickThrough,
        kCmdCloseAndDelete
    };

    // Bornes en largeur de l'IMAGE affichée (hors contour). La hauteur s'en déduit via le ratio.
    struct Limits
    {
        int minIW, maxIW;
    };

    struct PostItWindow
    {
        std::shared_ptr<const PostItImage> image;
        double opacity = 1.0;
        bool liveSizing = false;   // true pendant un redimensionnement à la souris (rendu rapide)
        bool dragging = false;
        POINT dragOffset{};
    };

    struct OpacityFlyout
    {
        HWND postIt = nullptr;
        HWND label = nullptr;
        HWND slider = nullptr;
        HFONT font = nullptr;
    };

    std::vector<HWND> g_postIts;
    bool g_clickThrough = false;
    HWND g_opacityFlyout = nullptr;

    // Zoom de 10 % à 800 %, sans jamais dépasser 16384 px ni descendre sous ~16 px pour la
    // plus petite dimension de l'image.
    Limits ComputeLimits(const PostItImage& img)
    {
        double minDim = static_cast<double>((std::min)(img.width, img.height));
        double maxDim = static_cast<double>((std::max)(img.width, img.height));

        double minScale = (std::min)(1.0, (std::max)(0.1, 16.0 / minDim));
        double maxScale = (std::max)(1.0, (std::min)(8.0, 16384.0 / maxDim));

        Limits l;
        l.minIW = (std::max)(1, static_cast<int>(std::lround(img.width * minScale)));
        l.maxIW = (std::max)(l.minIW, static_cast<int>(std::lround(img.width * maxScale)));
        return l;
    }

    int InnerHeightForWidth(const PostItImage& img, int iw)
    {
        return (std::max)(1, static_cast<int>(std::lround(iw * static_cast<double>(img.height) / img.width)));
    }

    // Taille de fenêtre = image + contour de chaque côté.
    int WindowW(int iw) { return iw + 2 * kBorderPx; }
    int WindowH(const PostItImage& img, int iw) { return InnerHeightForWidth(img, iw) + 2 * kBorderPx; }

    void ApplyClickThrough(HWND hwnd, bool enabled)
    {
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (enabled) ex |= WS_EX_TRANSPARENT;
        else ex &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
    }

    void ApplyOpacity(HWND hwnd, const PostItWindow& s)
    {
        BYTE alpha = static_cast<BYTE>(std::lround(s.opacity * 255.0));
        SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
    }

    // Zoom à la molette : la fenêtre grandit/rétrécit autour du curseur (le point visé reste
    // sous la souris), le ratio de l'image est toujours conservé.
    void ZoomAt(HWND hwnd, PostItWindow& s, int wheelDelta, POINT screenPt)
    {
        const PostItImage& img = *s.image;
        Limits lim = ComputeLimits(img);

        RECT r; GetWindowRect(hwnd, &r);
        int oldW = r.right - r.left;
        int oldH = r.bottom - r.top;
        int oldIW = oldW - 2 * kBorderPx;
        if (oldW <= 0 || oldH <= 0 || oldIW <= 0) return;

        double factor = std::pow(kZoomPerNotch, wheelDelta / 120.0);
        int newIW = static_cast<int>(std::lround(oldIW * factor));
        if (newIW == oldIW) newIW += (wheelDelta > 0 ? 1 : -1); // garantit une progression sur les petites tailles
        newIW = std::clamp(newIW, lim.minIW, lim.maxIW);

        int newW = WindowW(newIW);
        int newH = WindowH(img, newIW);
        if (newW == oldW && newH == oldH) return;

        double fx = std::clamp((screenPt.x - r.left) / static_cast<double>(oldW), 0.0, 1.0);
        double fy = std::clamp((screenPt.y - r.top) / static_cast<double>(oldH), 0.0, 1.0);
        int x = static_cast<int>(std::lround(screenPt.x - fx * newW));
        int y = static_cast<int>(std::lround(screenPt.y - fy * newH));

        SetWindowPos(hwnd, nullptr, x, y, newW, newH, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    // Échelle 1:1 : 1 pixel de l'image = 1 pixel physique de l'écran. Centré sur la position actuelle.
    void SetActualSize(HWND hwnd, PostItWindow& s)
    {
        const PostItImage& img = *s.image;
        Limits lim = ComputeLimits(img);

        RECT r; GetWindowRect(hwnd, &r);
        int oldW = r.right - r.left;
        int oldH = r.bottom - r.top;

        int iw = std::clamp(img.width, lim.minIW, lim.maxIW);
        int w = WindowW(iw);
        int h = WindowH(img, iw);
        int x = r.left + (oldW - w) / 2;
        int y = r.top + (oldH - h) / 2;

        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    bool FileExists(const std::wstring& path)
    {
        if (path.empty()) return false;
        DWORD attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
    }

    // Envoie le fichier dans la corbeille (récupérable), sans boîte de dialogue système.
    bool MoveFileToRecycleBin(const std::wstring& path)
    {
        std::wstring from = path;
        from.push_back(L'\0'); // SHFileOperation exige une double terminaison nulle

        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
        return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
    }

    // Demande confirmation, supprime le fichier de la capture (corbeille) puis ferme le post-it.
    // Si la suppression échoue, le post-it reste ouvert.
    void CloseAndDelete(HWND hwnd, const PostItWindow& s)
    {
        const std::wstring path = s.image->filePath; // copie : 's' peut disparaître pendant la boîte de dialogue

        std::wstring question = L"Fermer ce post-it et supprimer le fichier de la capture ?\n\n" + path +
            L"\n\nLe fichier sera placé dans la corbeille.";
        int answer = MessageBoxW(hwnd, question.c_str(), L"ScreenshotCropAndStore",
            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND);

        // La fenêtre a pu être fermée entre-temps (ex. "Fermer tous les post-its").
        if (answer != IDYES || !IsWindow(hwnd)) return;

        if (FileExists(path) && !MoveFileToRecycleBin(path))
        {
            MessageBoxW(hwnd, L"Impossible de supprimer le fichier. Le post-it reste ouvert.",
                L"ScreenshotCropAndStore", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
            return;
        }

        DestroyWindow(hwnd);
    }

    // ---------------------------------------------------------------------------------
    // Panneau d'opacité : petite fenêtre avec un vrai slider (un menu Windows natif ne peut
    // pas héberger de slider interactif de façon fiable). Se ferme dès qu'on clique ailleurs.
    // ---------------------------------------------------------------------------------

    void ApplyOpacityFromFlyout(const OpacityFlyout& fl, int percent)
    {
        if (!IsWindow(fl.postIt)) return;
        auto* s = reinterpret_cast<PostItWindow*>(GetWindowLongPtrW(fl.postIt, GWLP_USERDATA));
        if (!s) return;

        s->opacity = std::clamp(percent / 100.0, kMinOpacity, 1.0);
        ApplyOpacity(fl.postIt, *s);
    }

    LRESULT CALLBACK OpacityFlyoutProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        auto* fl = reinterpret_cast<OpacityFlyout*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        switch (msg)
        {
        case WM_NCCREATE:
        {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            break;
        }

        // Clic ailleurs (ou changement de fenêtre active) : le panneau se ferme.
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) DestroyWindow(hwnd);
            return 0;

        case WM_HSCROLL:
            if (fl && reinterpret_cast<HWND>(lParam) == fl->slider)
            {
                int pct = static_cast<int>(SendMessageW(fl->slider, TBM_GETPOS, 0, 0));
                pct = std::clamp(pct, kMinOpacityPercent, 100);

                wchar_t text[64];
                swprintf_s(text, L"Opacité : %d %%", pct);
                SetWindowTextW(fl->label, text);

                ApplyOpacityFromFlyout(*fl, pct);
            }
            return 0;

        case WM_NCDESTROY:
            if (g_opacityFlyout == hwnd) g_opacityFlyout = nullptr;
            if (fl)
            {
                if (fl->font) DeleteObject(fl->font);
                delete fl;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }

        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void ShowOpacityFlyout(HWND postIt, const PostItWindow& s, POINT at)
    {
        static bool classRegistered = false;
        static bool commonControlsReady = false;
        HINSTANCE hInst = GetModuleHandleW(nullptr);

        if (!commonControlsReady)
        {
            INITCOMMONCONTROLSEX icc{};
            icc.dwSize = sizeof(icc);
            icc.dwICC = ICC_BAR_CLASSES;
            InitCommonControlsEx(&icc);
            commonControlsReady = true;
        }

        if (!classRegistered)
        {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_DROPSHADOW;
            wc.lpfnWndProc = OpacityFlyoutProc;
            wc.hInstance = hInst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
            wc.lpszClassName = kFlyoutClassName;
            if (!RegisterClassExW(&wc)) return;
            classRegistered = true;
        }

        if (g_opacityFlyout && IsWindow(g_opacityFlyout)) DestroyWindow(g_opacityFlyout);
        g_opacityFlyout = nullptr;

        // Mise en page (marges et hauteurs mises à l'échelle du DPI ; le slider fait 200 px exacts).
        int dpi = static_cast<int>(GetDpiForWindow(postIt));
        int pad = MulDiv(12, dpi, 96);
        int labelH = MulDiv(20, dpi, 96);
        int gap = MulDiv(4, dpi, 96);
        int sliderH = MulDiv(32, dpi, 96);

        int clientW = 2 * pad + kSliderWidthPx;
        int clientH = 2 * pad + labelH + gap + sliderH;

        const DWORD style = WS_POPUP | WS_BORDER;
        const DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        RECT wr{ 0, 0, clientW, clientH };
        AdjustWindowRectEx(&wr, style, FALSE, exStyle);
        int ww = wr.right - wr.left;
        int wh = wr.bottom - wr.top;

        // Position : à l'emplacement du menu, ramenée dans la zone de travail de l'écran.
        HMONITOR monitor = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(monitor, &mi);
        int x = at.x;
        int y = at.y;
        if (x + ww > mi.rcWork.right) x = mi.rcWork.right - ww;
        if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y < mi.rcWork.top) y = mi.rcWork.top;

        auto* fl = new OpacityFlyout();
        fl->postIt = postIt;

        HWND hwnd = CreateWindowExW(exStyle, kFlyoutClassName, L"Opacité", style,
            x, y, ww, wh, postIt, nullptr, hInst, fl);
        if (!hwnd)
        {
            delete fl;
            return;
        }

        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, static_cast<UINT>(dpi)))
            fl->font = CreateFontIndirectW(&ncm.lfMessageFont);

        int pct = std::clamp(static_cast<int>(std::lround(s.opacity * 100.0)), kMinOpacityPercent, 100);

        wchar_t text[64];
        swprintf_s(text, L"Opacité : %d %%", pct);

        fl->label = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
            pad, pad, kSliderWidthPx, labelH, hwnd, nullptr, hInst, nullptr);
        if (fl->font) SendMessageW(fl->label, WM_SETFONT, reinterpret_cast<WPARAM>(fl->font), TRUE);

        fl->slider = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
            pad, pad + labelH + gap, kSliderWidthPx, sliderH, hwnd, nullptr, hInst, nullptr);
        SendMessageW(fl->slider, TBM_SETRANGE, TRUE, MAKELONG(kMinOpacityPercent, 100));
        SendMessageW(fl->slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(fl->slider, TBM_SETLINESIZE, 0, 1);
        SendMessageW(fl->slider, TBM_SETPOS, TRUE, pct);

        g_opacityFlyout = hwnd;
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        SetFocus(fl->slider);
    }

    void ShowContextMenu(HWND hwnd, PostItWindow& s)
    {
        bool isTopmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        int opacityPct = static_cast<int>(std::lround(s.opacity * 100.0));

        wchar_t opacityLabel[64];
        swprintf_s(opacityLabel, L"Opacité : %d %%\u2026", opacityPct);

        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING | (isTopmost ? MF_CHECKED : 0), kCmdTopmost, L"Toujours au premier plan");
        AppendMenuW(menu, MF_STRING, kCmdActualSize, L"Échelle 1:1");
        AppendMenuW(menu, MF_STRING, kCmdOpacity, opacityLabel);
        AppendMenuW(menu, MF_STRING | (g_clickThrough ? MF_CHECKED : 0), kCmdClickThrough,
            L"Mode traversable (se désactive via l'icône de la barre des tâches)");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdClose, L"Fermer");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        // Grisé si le fichier de la capture n'existe plus (déjà supprimé, enregistrement échoué...).
        AppendMenuW(menu, MF_STRING | (FileExists(s.image->filePath) ? 0 : MF_GRAYED),
            kCmdCloseAndDelete, L"Fermer et supprimer\u2026");

        POINT pt; GetCursorPos(&pt);
        SetForegroundWindow(hwnd); // nécessaire pour que le menu se referme correctement
        UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr));
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);

        switch (cmd)
        {
        case kCmdTopmost:
            SetWindowPos(hwnd, isTopmost ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            break;
        case kCmdActualSize:
            SetActualSize(hwnd, s);
            break;
        case kCmdOpacity:
            ShowOpacityFlyout(hwnd, s, pt);
            break;
        case kCmdClickThrough:
            SetPostItsClickThrough(!g_clickThrough);
            break;
        case kCmdClose:
            DestroyWindow(hwnd); // 's' est libéré dans WM_NCDESTROY : ne plus l'utiliser après
            break;
        case kCmdCloseAndDelete:
            CloseAndDelete(hwnd, s);
            break;
        }
    }

    // Zones de redimensionnement sur les bords/coins ; l'intérieur sert au déplacement.
    LRESULT HitTest(HWND hwnd, LPARAM lParam)
    {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        RECT rc; GetWindowRect(hwnd, &rc);

        int grip = MulDiv(kGripAt96Dpi, static_cast<int>(GetDpiForWindow(hwnd)), 96);
        grip = (std::max)(3, (std::min)(grip, static_cast<int>((std::min)(rc.right - rc.left, rc.bottom - rc.top) / 3)));

        bool left = pt.x < rc.left + grip;
        bool right = pt.x >= rc.right - grip;
        bool top = pt.y < rc.top + grip;
        bool bottom = pt.y >= rc.bottom - grip;

        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        return HTCLIENT;
    }

    void Paint(HWND hwnd, const PostItWindow& s)
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);

        RECT rc; GetClientRect(hwnd, &rc);
        const PostItImage& img = *s.image;

        // L'image occupe le rectangle intérieur ; le contour est dessiné AUTOUR (jamais dessus).
        int innerW = (std::max)(1, static_cast<int>(rc.right) - 2 * kBorderPx);
        int innerH = (std::max)(1, static_cast<int>(rc.bottom) - 2 * kBorderPx);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = img.width;
        bmi.bmiHeader.biHeight = -img.height; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        // Au-delà de 200 % (ou pendant un redimensionnement à la souris) : pixels nets, sans
        // lissage. Sinon rendu lissé de qualité (réduction notamment).
        double scale = static_cast<double>(innerW) / img.width;
        SetStretchBltMode(hdc, (s.liveSizing || scale > 2.0) ? COLORONCOLOR : HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);

        StretchDIBits(hdc, kBorderPx, kBorderPx, innerW, innerH,
            0, 0, img.width, img.height,
            img.pixels.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);

        if (kBorderPx > 0)
        {
            HBRUSH brush = CreateSolidBrush(kBorderColor);
            RECT fr = rc;
            for (int i = 0; i < kBorderPx; ++i)
            {
                FrameRect(hdc, &fr, brush);
                InflateRect(&fr, -1, -1);
            }
            DeleteObject(brush);
        }

        EndPaint(hwnd, &ps);
    }

    LRESULT CALLBACK PostItWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        PostItWindow* self = reinterpret_cast<PostItWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        switch (msg)
        {
        case WM_NCCREATE:
        {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            break;
        }

        // Pas de zone non cliente : toute la fenêtre est l'image + son contour (WS_THICKFRAME
        // n'est là que pour que Windows gère proprement le redimensionnement par les bords).
        case WM_NCCALCSIZE:
            return 0;

        case WM_NCHITTEST:
            return HitTest(hwnd, lParam);

        case WM_GETMINMAXINFO:
            if (self)
            {
                const PostItImage& img = *self->image;
                Limits lim = ComputeLimits(img);
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
                mmi->ptMinTrackSize.x = WindowW(lim.minIW);
                mmi->ptMinTrackSize.y = WindowH(img, lim.minIW);
                mmi->ptMaxTrackSize.x = WindowW(lim.maxIW);
                mmi->ptMaxTrackSize.y = WindowH(img, lim.maxIW);
                return 0;
            }
            break;

        // Redimensionnement par les bords : on impose le ratio de l'image (contour exclu).
        case WM_SIZING:
            if (self)
            {
                RECT* r = reinterpret_cast<RECT*>(lParam);
                const PostItImage& img = *self->image;
                Limits lim = ComputeLimits(img);
                int edge = static_cast<int>(wParam);

                bool leftEdge = (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT);
                bool topEdge = (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT);
                bool heightDriven = (edge == WMSZ_TOP || edge == WMSZ_BOTTOM);

                int iw = (r->right - r->left) - 2 * kBorderPx;
                int ih = (r->bottom - r->top) - 2 * kBorderPx;
                if (heightDriven)
                    iw = static_cast<int>(std::lround(ih * static_cast<double>(img.width) / img.height));

                iw = std::clamp(iw, lim.minIW, lim.maxIW);
                int newW = WindowW(iw);
                int newH = WindowH(img, iw);

                if (leftEdge) r->left = r->right - newW; else r->right = r->left + newW;
                if (topEdge) r->top = r->bottom - newH; else r->bottom = r->top + newH;
                return TRUE;
            }
            break;

        case WM_ENTERSIZEMOVE:
            if (self) self->liveSizing = true;
            return 0;

        case WM_EXITSIZEMOVE:
            if (self) self->liveSizing = false;
            InvalidateRect(hwnd, nullptr, FALSE); // repeint en qualité complète
            return 0;

        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        // On garde la taille en pixels quand la fenêtre passe sur un écran d'échelle différente.
        case WM_DPICHANGED:
            return 0;

        // Empêche le double-clic sur un bord (agrandissement vertical Windows) et le
        // maximiser/minimiser, qui casseraient le ratio.
        case WM_NCLBUTTONDBLCLK:
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_MAXIMIZE || (wParam & 0xFFF0) == SC_MINIMIZE) return 0;
            break;

        // Alt seul ne doit pas déclencher le mode "menu" de Windows (on utilise Alt + molette).
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            if (wParam == VK_MENU) return 0;
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            if (self)
            {
                Paint(hwnd, *self);
                return 0;
            }
            break;

        // Déplacement : glisser avec le bouton gauche.
        case WM_LBUTTONDOWN:
            if (self)
            {
                POINT p; GetCursorPos(&p);
                RECT r; GetWindowRect(hwnd, &r);
                self->dragOffset = { p.x - r.left, p.y - r.top };
                self->dragging = true;
                SetCapture(hwnd);
            }
            return 0;

        case WM_MOUSEMOVE:
            if (self && self->dragging)
            {
                POINT p; GetCursorPos(&p);
                SetWindowPos(hwnd, nullptr, p.x - self->dragOffset.x, p.y - self->dragOffset.y, 0, 0,
                    SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;

        case WM_LBUTTONUP:
            if (self && self->dragging)
            {
                self->dragging = false;
                ReleaseCapture();
            }
            return 0;

        case WM_CAPTURECHANGED:
            if (self) self->dragging = false;
            return 0;

        case WM_RBUTTONUP:
            if (self) ShowContextMenu(hwnd, *self);
            return 0;

        // Molette : zoom. Alt + molette : opacité.
        case WM_MOUSEWHEEL:
            if (self)
            {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                if (GetKeyState(VK_MENU) & 0x8000)
                {
                    self->opacity = std::clamp(self->opacity + kOpacityPerNotch * delta / 120.0, kMinOpacity, 1.0);
                    ApplyOpacity(hwnd, *self);
                }
                else
                {
                    POINT p{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                    ZoomAt(hwnd, *self, delta, p);
                }
            }
            return 0;

        case WM_NCDESTROY:
            g_postIts.erase(std::remove(g_postIts.begin(), g_postIts.end(), hwnd), g_postIts.end());
            delete self;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }

        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    bool EnsureClassRegistered(HINSTANCE hInstance)
    {
        static bool registered = false;
        if (registered) return true;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = PostItWndProc;
        wc.hInstance = hInstance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;

        registered = RegisterClassExW(&wc) != 0;
        return registered;
    }
}

void OpenPostIt(HINSTANCE hInstance, std::shared_ptr<const PostItImage> image)
{
    if (!image || image->width <= 0 || image->height <= 0 || image->pixels.empty()) return;
    if (!EnsureClassRegistered(hInstance)) return;

    // Position : là où la capture a été prise (l'image se superpose exactement à la zone
    // d'origine, le contour étant ajouté autour), avec un léger décalage en cascade si
    // d'autres post-its sont déjà ouverts.
    int cascade = 28 * static_cast<int>(g_postIts.size() % 8);
    POINT origin{ image->screenOrigin.x + cascade - kBorderPx, image->screenOrigin.y + cascade - kBorderPx };

    HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(monitor, &mi);
    const RECT wa = mi.rcWork;

    // Taille initiale : échelle 1:1, réduite (ratio conservé) si l'image dépasse la zone de travail.
    Limits lim = ComputeLimits(*image);
    double fit = (std::min)(0.95 * (wa.right - wa.left) / (image->width + 2 * kBorderPx),
                            0.95 * (wa.bottom - wa.top) / (image->height + 2 * kBorderPx));
    int iw = image->width;
    if (fit < 1.0) iw = static_cast<int>(std::lround(image->width * fit));
    iw = std::clamp(iw, lim.minIW, lim.maxIW);
    int w = WindowW(iw);
    int h = WindowH(*image, iw);

    int x = origin.x;
    int y = origin.y;
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    auto* state = new PostItWindow();
    state->image = std::move(image);

    DWORD exStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED; // TOOLWINDOW : ni barre des tâches ni Alt-Tab
    if (g_clickThrough) exStyle |= WS_EX_TRANSPARENT;

    HWND hwnd = CreateWindowExW(exStyle, kClassName, L"Post-it", WS_POPUP | WS_THICKFRAME,
        x, y, w, h, nullptr, nullptr, hInstance, state);
    if (!hwnd)
    {
        delete state;
        return;
    }

    ApplyOpacity(hwnd, *state); // indispensable : une fenêtre "layered" n'apparaît qu'après cet appel

    // Windows 11 : pas de coins arrondis ni de liseré de couleur d'accentuation autour de l'image.
    int cornerPref = kDwmDoNotRound;
    DwmSetWindowAttribute(hwnd, kDwmCornerPreference, &cornerPref, sizeof(cornerPref));
    DWORD borderColor = kDwmColorNone;
    DwmSetWindowAttribute(hwnd, kDwmBorderColor, &borderColor, sizeof(borderColor));

    g_postIts.push_back(hwnd);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
}

void CloseAllPostIts()
{
    std::vector<HWND> copy = g_postIts; // WM_NCDESTROY modifie g_postIts pendant l'itération
    for (HWND h : copy) DestroyWindow(h);
}

int PostItCount()
{
    return static_cast<int>(g_postIts.size());
}

bool PostItsClickThrough()
{
    return g_clickThrough;
}

void SetPostItsClickThrough(bool enabled)
{
    g_clickThrough = enabled;
    for (HWND h : g_postIts) ApplyClickThrough(h, enabled);
}
