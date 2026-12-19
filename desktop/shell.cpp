// Native window host. No rendering or frame timer remains active at rest.
#include "perch.h"
#include "art.h"
#include "contour.h"
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <psapi.h>
#include <timeapi.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace perch {
HWND window = nullptr;
float scale = 1.f;
bool expanded = false, pinned = false;

namespace {
using std::wstring;
constexpr wchar_t windowClass[] = L"Perch.Widget.1";
constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr UINT TRAY = WM_APP+701, SYNC = WM_APP+702, SHOW = WM_APP+703;
constexpr UINT DWELL = 701, SYNC_TIMER = 702, BENCH = 703, RETRY_TRAY = 704;
constexpr int hkId = 42;
struct Shortcut { UINT mods, key; const wchar_t* label; };
constexpr Shortcut shortcuts[] = {
    { MOD_CONTROL|MOD_ALT, VK_SPACE, L"Ctrl + Alt + Space" },
    { MOD_CONTROL|MOD_SHIFT, VK_SPACE, L"Ctrl + Shift + Space" },
    { MOD_CONTROL|MOD_ALT, 'N', L"Ctrl + Alt + N" },
    { MOD_CONTROL|MOD_ALT, 'P', L"Ctrl + Alt + P" },
    { 0, 0, L"Off" }
};

// Selection of Win32 timers and watch events is intentionally sparse. A
// location hook follows JUST the foreground process, to catch F11 and maximize.
HWINEVENTHOOK foregroundHook{}, geometryHook{};
HWND watched{}, previous{}, tooltip{};
UINT taskbarCreated{};
bool ready{}, closing{}, entering{}, trayAdded{}, shortcutRegistered{};
bool hidden{}, fullscreen{}, maximized{}, peek{}, hovered{}, strip{};
bool hideStrip{}, reduceMotion{}, systemMotion{true}, openingMenu{}, syncPending{};
bool bench{}, fullBench{}, visibleBench{}, benchClosing{};
int shortcut{}, held{}, trayAttempts{};
wstring ini, tooltipText, deferredTitle, deferredMessage;
NOTIFYICONDATAW tray{};
RECT work{};
struct Box { int x{}, y{}, w{}, h{}; bool operator==(const Box&) const = default; };
Box current{}, goal{}, origin{}, hostBox{};
double started{}, duration{};
// Only arm a one-shot timer while in motion. Use the QPC timeline for
// deadlines so painting a frame does not add another refresh interval.
constexpr double framePeriod=1000./60.;
double nextFrame{};
HANDLE frameTimer{};
bool animating{};
bool motionResolution{};
int savedPriority=THREAD_PRIORITY_NORMAL;
void startPacing() {
    if (animating) return;
    savedPriority=GetThreadPriority(GetCurrentThread());
    if (savedPriority==THREAD_PRIORITY_NORMAL)
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL);
    motionResolution=timeBeginPeriod(1)==TIMERR_NOERROR;
}
void stopPacing() {
    if (motionResolution) timeEndPeriod(1);
    motionResolution=false;
    if (animating && savedPriority==THREAD_PRIORITY_NORMAL)
        SetThreadPriority(GetCurrentThread(),savedPriority);
}
float extent{}, startExtent{};
bool snapshotReady{}, snapshotDirty{}, smoothContour{};
Fringe fringe;

int px(float logical) { return int(std::round(logical*scale)); }
double ms() {
    static const double factor=[] {
        LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1000. / f.QuadPart;
    }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart*factor;
}

// One reusable back buffer for painting, one frozen panel used only in motion.
struct Surface {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ old{};
    int w{}, h{};
    void clear() {
        if (dc && old) SelectObject(dc,old);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        dc=nullptr; old=nullptr; bitmap=nullptr; w=h=0;
    }
    bool ensure(HDC target,int width,int height) {
        if (dc && width<=w && height<=h) return true;
        clear();
        dc=CreateCompatibleDC(target);
        bitmap=CreateCompatibleBitmap(target,width,height);
        if (!dc || !bitmap || !(old=SelectObject(dc,bitmap))) { clear(); return false; }
        w=width; h=height; return true;
    }
    ~Surface() { clear(); }
} back, slide;

void render(HDC dc, bool panel, bool thin) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.ScaleTransform(scale,scale);
    draw(g,panel,thin);
}

bool cachePanel(HDC target) {
    const int w=px(540),h=px(268);
    if (!slide.ensure(target,w,h)) return false;
    PatBlt(slide.dc,0,0,w,h,BLACKNESS);
    render(slide.dc,true,false);
    snapshotReady=true;
    snapshotDirty=false;
    return true;
}

void paint(HDC target) {
    if (!ready || current.w<1 || current.h<1) return;
    int w=current.w, h=current.h, fw=px(540), fh=px(268);
    if (animating && snapshotReady) {
        // Reveal the cached panel from the center. Keep the image stationary
        // beneath the animated clip, avoiding a full alpha composite and an
        // extra screen-sized copy on each tick.
        BitBlt(target,0,0,w,h,slide.dc,(fw-w)/2,current.y-hostBox.y,SRCCOPY);
        return;
    }
    if (!back.ensure(target,fw,fh)) {
        PatBlt(target,0,0,w,h,BLACKNESS);
        if (!animating) render(target,expanded,strip);
        return;
    }
    if (!animating && expanded) {
        if ((snapshotReady && !snapshotDirty) || cachePanel(target)) {
            BitBlt(target,0,0,w,h,slide.dc,0,0,SRCCOPY);
            return;
        }
    }
    PatBlt(back.dc,0,0,w,h,BLACKNESS);
    if (!animating) render(back.dc,expanded,strip);
    BitBlt(target,0,0,w,h,back.dc,0,0,SRCCOPY);
}

void shape(Box b,float t) {
    // Keep DWM's backing surface at its final size during motion. Resizing
    // the HWND for every frame forces repeated compositor allocations.
    // The input region still follows the exact visible contour.
    Box host=b;
    if (animating) {
        int w=px(540),h=px(268);
        host={int((work.left+work.right-w)/2),std::min(origin.y,goal.y),w,h};
    }
    if (b==current && host==hostBox && smoothContour==!animating) return;
    smoothContour=!animating;
    current=b;
    if (host!=hostBox) {
        hostBox=host;
        SetWindowPos(window,HWND_TOPMOST,host.x,host.y,host.w,host.h,
                     SWP_NOACTIVATE|SWP_NOREDRAW|SWP_NOCOPYBITS);
    }
    int r=std::min(b.h/2,px(24));
    int shoulder=px(8*t);
    HRGN region{};
    if(!animating) region=fringe.prepare(window,b.x,b.y,Contour(b.w,b.h,scale,t>.5f));
    if (!region && (t<=.01f || !shoulder)) {
        region=CreateRoundRectRgn(0,0,b.w+1,b.h+1,2*r,2*r);
    } else if(!region) {
        // Submit the non-overlapping scan lines in a single GDI operation.
        // Coalesce adjacent rows with identical insets.
        struct Ranges { RGNDATAHEADER header; RECT rows[256]; };
        Ranges ranges;
        ranges.header={sizeof(RGNDATAHEADER),RDH_RECTANGLES,0,0,{0,0,b.w,b.h}};
        auto& count=ranges.header.nCount;
        auto span=[&](int y,int end,int inset) {
            if(y>=end) return;
            if(count && ranges.rows[count-1].left==inset) ranges.rows[count-1].bottom=end;
            else ranges.rows[count++]={inset,y,b.w-inset,end};
        };
        r=std::min(r,190);
        shoulder=std::min(shoulder,60);
        for(int y=0;y<shoulder;++y)
            span(y,y+1,int(std::round(std::sqrt(double(2*shoulder*y-y*y)))));
        span(shoulder,b.h-r,shoulder);
        for(int y=0;y<r;++y)
            span(b.h-r+y,b.h-r+y+1,shoulder+r-int(std::round(std::sqrt(r*r-(y+.5)*(y+.5)))));
        ranges.header.nRgnSize=count*sizeof(RECT);
        region=ExtCreateRegion(nullptr,sizeof(RGNDATAHEADER)+ranges.header.nRgnSize,
                               reinterpret_cast<RGNDATA*>(&ranges));
    }
    if (region) {
        OffsetRgn(region,b.x-host.x,b.y-host.y);
        if (!SetWindowRgn(window,region,FALSE)) DeleteObject(region);
    }
    InvalidateRect(window,nullptr,FALSE);
}

void sizeToDesktop() {
    MONITORINFO info{sizeof(info)};
    GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&info);
    work=info.rcWork;
    float dpiScale=GetDpiForWindow(window)/96.f;
    scale=std::min({dpiScale,(work.right-work.left)/540.f,(work.bottom-work.top)/268.f});
    if (scale<=.1f) scale=1;
    BOOL enabled=TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&enabled,0);
    systemMotion=!!enabled;
}
bool wantStrip() { return !bench && !expanded && maximized && !peek; }
bool wantHidden() { return !bench && (hidden || fullscreen || (wantStrip() && hideStrip)); }
Box targetBox() {
    bool thin=wantStrip();
    bool big=!expanded && !thin && busy();
    int w=px(expanded ? 540 : big ? 144 : 96);
    int h=px(expanded ? 268 : thin ? 4 : big ? 30 : 24);
    int top = int(work.top)+(expanded||thin||peek ? 0 : px(6));
    if (bench && !visibleBench) top=GetSystemMetrics(SM_YVIRTUALSCREEN)-px(320);
    return {int((work.left+work.right-w)/2),top,w,h};
}
void finish() {
    if (frameTimer) CancelWaitableTimer(frameTimer);
    stopPacing();
    animating=false; extent=expanded ? 1.f : 0.f;
    strip=wantStrip();
    goal=targetBox();
    shape(goal,extent);
    // The settled panel doubles as the next collapse snapshot. Its hit map
    // remains valid until a real content change or the next compact paint.
    if (!expanded) {slide.clear(); snapshotReady=false;}
    InvalidateRect(window,nullptr,FALSE);
    if (expanded && !benchClosing) onSettled();
    UpdateWindow(window);
}
void step() {
    if (!animating) return;
    double z=(ms()-started)/duration;
    if (z>=1.) { finish(); return; }
    auto progress=1.-(1.-z)*(1.-z)*(1.-z);
    auto lerp=[&](int a,int b){ return int(std::lround(a+(b-a)*progress)); };
    extent=float(startExtent+((expanded?1:0)-startExtent)*progress);
    shape({lerp(origin.x,goal.x),lerp(origin.y,goal.y),lerp(origin.w,goal.w),lerp(origin.h,goal.h)},extent);
    UpdateWindow(window);
}
void transition() {
    goal=targetBox();
    if (current==goal || wantHidden() || !systemMotion || reduceMotion || !IsWindowVisible(window)) {
        finish(); return;
    }
    startExtent=extent; origin=current;
    duration=std::max(55.,(expanded?180.:140.)*std::abs((expanded?1.:0.)-extent));
    startPacing();
    started=ms()-2.;
    nextFrame=started+framePeriod;
    if (expanded) snapshotReady=false;
    fringe.hide();
    animating=true;
    step();
    // Spend the otherwise idle part of the first black frame preparing text.
    // Never synchronously lay out the whole panel midway through expansion.
    if (animating && expanded && !snapshotReady) {
        HDC dc=GetDC(window);
        if (dc) {cachePanel(dc);ReleaseDC(window,dc);}
    }
}

void hideTip() {
    if (tooltip && !tooltipText.empty()) SendMessageW(tooltip,TTM_POP,0,0);
    tooltipText.clear();
}
void setTip(POINT pt) {
    if (!tooltip || animating) return;
    wstring text=strip ? L"" : tip(int(pt.x/scale),int(pt.y/scale));
    if (tooltipText==text) return;
    hideTip();
    TOOLINFOW t{sizeof(t)};
    t.hwnd=window; t.uId=1;
    t.rect={0,0,current.w,current.h};
    SendMessageW(tooltip,TTM_NEWTOOLRECTW,0,(LPARAM)&t);
    tooltipText=std::move(text);
    t.lpszText=tooltipText.data();
    SendMessageW(tooltip,TTM_UPDATETIPTEXTW,0,(LPARAM)&t);
}
void initTip() {
    tooltip=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE,TOOLTIPS_CLASSW,nullptr,
        WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,
        window,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!tooltip) return;
    TOOLINFOW t{sizeof(t)};
    t.hwnd=window; t.uId=1; t.uFlags=TTF_TRANSPARENT;
    t.lpszText=tooltipText.data();
    SendMessageW(tooltip,TTM_ADDTOOLW,0,(LPARAM)&t);
    SendMessageW(tooltip,TTM_SETDELAYTIME,TTDT_INITIAL,480);
}
void resetHover() {
    KillTimer(window,DWELL); hovered=false; peek=false; hideTip();
}

bool own(HWND h) {
    DWORD pid{};
    GetWindowThreadProcessId(h,&pid);
    return pid==GetCurrentProcessId();
}
bool isShell(HWND h) {
    wchar_t name[64]{};
    GetClassNameW(h,name,64);
    return !wcscmp(name,L"Progman") || !wcscmp(name,L"WorkerW") || !wcscmp(name,L"Shell_TrayWnd")
        || !wcscmp(name,L"Shell_SecondaryTrayWnd");
}
void CALLBACK watchEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG object, LONG child,DWORD,DWORD) {
    if (ev==EVENT_OBJECT_LOCATIONCHANGE && (object!=OBJID_WINDOW || child || h!=watched)) return;
    if (window && ready && !syncPending) {
        syncPending=true;
        PostMessageW(window,SYNC,0,0);
    }
}
void syncWindow() {
    if (!ready || bench || held || openingMenu || closing) return;
    HWND h=GetForegroundWindow();
    if (!h) return;
    if (!own(h)) {
        if (h!=watched) {
            watched=h;
            if (geometryHook) { UnhookWinEvent(geometryHook); geometryHook=nullptr; }
            DWORD pid{};
            DWORD tid=GetWindowThreadProcessId(h,&pid);
            if (tid && pid && !isShell(h))
                geometryHook=SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,
                    nullptr,watchEvent,pid,tid,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
        }
        bool oldMax=maximized,oldFull=fullscreen;
        fullscreen=false; maximized=false;
        if (!isShell(h) && !IsIconic(h) && IsWindowVisible(h)) {
            MONITORINFO mi{sizeof(mi)};
            auto mon=MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);
            RECT frame{};
            if (GetMonitorInfoW(mon,&mi) && MonitorFromWindow(h,MONITOR_DEFAULTTONULL)==mon &&
                GetWindowRect(h,&frame)) {
                auto m=mi.rcMonitor;
                bool covers=frame.left<=m.left && frame.top<=m.top && frame.right>=m.right && frame.bottom>=m.bottom;
                auto style=GetWindowLongPtrW(h,GWL_STYLE);
                maximized=IsZoomed(h) || (frame.left<=work.left && frame.right>=work.right &&
                    frame.top<=work.top && frame.bottom>=work.bottom);
                fullscreen=covers && (!(style&WS_CAPTION) || !IsZoomed(h) || EqualRect(&frame,&m));
            }
        }
        if (expanded && !pinned && !entering) collapsePanel();
        if (oldMax!=maximized || oldFull!=fullscreen) resetHover();
    }
    refresh();
    if (!fullscreen && !deferredTitle.empty()) {
        alert(deferredTitle,deferredMessage);
        deferredTitle.clear(); deferredMessage.clear();
    }
}

void readPrefs() {
    if (bench) return;
    wchar_t folder[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,SHGFP_TYPE_CURRENT,folder))) return;
    ini=wstring(folder)+L"\\Perch";
    CreateDirectoryW(ini.c_str(),nullptr);
    ini+=L"\\shell.ini";
    auto get=[](const wchar_t* k) { return GetPrivateProfileIntW(L"widget",k,0,ini.c_str()); };
    hideStrip=get(L"hideStrip")!=0;
    reduceMotion=get(L"reduceMotion")!=0;
    shortcut=std::clamp<int>(get(L"shortcut"),0,int(std::size(shortcuts))-1);
}
void save(const wchar_t* key,int value) {
    if (!bench && !ini.empty()) WritePrivateProfileStringW(L"widget",key,std::to_wstring(value).c_str(),ini.c_str());
}
void setShortcut(int choice) {
    if (bench) return;
    if (shortcutRegistered) UnregisterHotKey(window,hkId);
    auto hot=shortcuts[choice];
    shortcutRegistered=hot.key && RegisterHotKey(window,hkId,hot.mods|MOD_NOREPEAT,hot.key);
    if (hot.key && !shortcutRegistered)
        alert(L"Shortcut unavailable",L"Another app uses this key combination. Choose a different shortcut from the Perch tray menu.");
    if (shortcut!=choice) save(L"shortcut",shortcut=choice);
}
void addTray() {
    if (bench || trayAdded) return;
    trayAdded=Shell_NotifyIconW(NIM_ADD,&tray)!=FALSE;
    if (!trayAdded && ++trayAttempts<=20) SetTimer(window,RETRY_TRAY,1500,nullptr);
    else KillTimer(window,RETRY_TRAY);
}
bool startup() {
    DWORD n=0;
    return RegGetValueW(HKEY_CURRENT_USER,runKey,L"Perch",RRF_RT_REG_SZ,nullptr,nullptr,&n)==ERROR_SUCCESS;
}
void toggleStartup() {
    if (bench) return;
    LSTATUS error;
    if (startup()) error=RegDeleteKeyValueW(HKEY_CURRENT_USER,runKey,L"Perch");
    else {
        wchar_t path[32768];
        auto len=GetModuleFileNameW(nullptr,path,32768);
        if (len==0 || len>=32768) return;
        wstring command=L"\""+wstring(path)+L"\"";
        if (command.size()>259) { alert(L"Path too long",L"Move Perch to a shorter path first."); return; }
        error=RegSetKeyValueW(HKEY_CURRENT_USER,runKey,L"Perch",REG_SZ,command.c_str(),DWORD(2*(command.size()+1)));
    }
    if (error!=ERROR_SUCCESS) alert(L"Startup unchanged",L"Windows did not allow updating the sign-in preference.");
}
void activatePanel() {
    if (bench || held) return;
    HWND fore=GetForegroundWindow();
    if (fore && !own(fore) && !isShell(fore)) previous=fore;
    SetForegroundWindow(window);
    if (GetForegroundWindow()==window) SetFocus(window);
}
void restore() {
    HWND h=previous;
    previous=nullptr;
    if (h && IsWindow(h) && IsWindowVisible(h) && !IsIconic(h) && GetForegroundWindow()==window)
        SetForegroundWindow(h);
}
} // namespace

void hold(bool enabled) {
    held=std::max(0,held+(enabled ? 1 : -1));
}
void alert(const wstring& title,const wstring& message) {
    if (bench) return;
    if (fullscreen) { deferredTitle=title; deferredMessage=message; return; }
    NOTIFYICONDATAW data=tray;
    data.uFlags=NIF_INFO;
    data.dwInfoFlags=NIIF_INFO|NIIF_NOSOUND;
    lstrcpynW(data.szInfoTitle,title.c_str(),int(std::size(data.szInfoTitle)));
    lstrcpynW(data.szInfo,message.c_str(),int(std::size(data.szInfo)));
    Shell_NotifyIconW(NIM_MODIFY,&data);
}
void refresh() {
    snapshotDirty=true;
    if (!ready || closing || entering) return;
    if (wantHidden()) {
        fringe.hide();
        if (IsWindowVisible(window)) ShowWindow(window,SW_HIDE);
        if (animating) finish();
        return;
    }
    if (!animating) {
        strip=wantStrip();
        shape(targetBox(),expanded?1.f:0.f);
    }
    if (!IsWindowVisible(window)) ShowWindow(window,SW_SHOWNOACTIVATE);
    if(!animating) fringe.show();
    InvalidateRect(window,nullptr,FALSE);
}
void openPanel(bool quickNote) {
    if (!ready || closing || entering) return;
    entering=true;
    resetHover();
    hidden=false;
    fullscreen=false;
    bool wasOpen=expanded;
    expanded=true; strip=false;
    SetWindowLongPtrW(window,GWL_EXSTYLE,GetWindowLongPtrW(window,GWL_EXSTYLE)&~LONG_PTR(WS_EX_NOACTIVATE));
    if (!IsWindowVisible(window)) ShowWindow(window,SW_SHOWNOACTIVATE);
    activatePanel();
    if (!wasOpen || quickNote) onOpen(quickNote);
    if (!wasOpen) transition();
    else if (!animating) { snapshotDirty=true; onSettled(); InvalidateRect(window,nullptr,FALSE); }
    entering=false;
}
void collapsePanel() {
    if (!expanded || closing || !ready || entering) return;
    entering=true;
    resetHover();
    expanded=false;
    onClose();
    SetWindowLongPtrW(window,GWL_EXSTYLE,GetWindowLongPtrW(window,GWL_EXSTYLE)|WS_EX_NOACTIVATE);
    restore();
    transition();
    entering=false;
}
void togglePin() {
    pinned=!pinned;
    refresh();
}
void showSettings() {
    if (openingMenu || bench || closing) return;
    openingMenu=true;
    hideTip();
    POINT cursor{}; GetCursorPos(&cursor);
    HMENU menu=CreatePopupMenu(), keys=CreatePopupMenu();
    auto check=[](bool yes) { return UINT(MF_STRING|(yes ? MF_CHECKED : 0)); };
    AppendMenuW(menu,MF_STRING,1,L"Open Perch");
    AppendMenuW(menu,MF_STRING,2,L"Quick note");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,check(pinned),3,L"Keep panel open");
    AppendMenuW(menu,check(hideStrip),4,L"Hide over maximized windows");
    AppendMenuW(menu,check(reduceMotion),5,L"Reduce motion");
    AppendMenuW(menu,check(startup()),6,L"Launch at sign-in");
    for (int i=0;i<int(std::size(shortcuts));++i)
        AppendMenuW(keys,check(i==shortcut),20+i,shortcuts[i].label);
    AppendMenuW(menu,MF_POPUP,(UINT_PTR)keys,!shortcutRegistered&&shortcuts[shortcut].key ?
        L"Note shortcut (unavailable)" : L"Note shortcut");
    AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
    AppendMenuW(menu,MF_STRING,7,hidden?L"Show widget":L"Hide widget");
    AppendMenuW(menu,MF_STRING,8,L"Exit Perch");
    HWND fore=GetForegroundWindow();
    if (fore && !own(fore) && !isShell(fore)) previous=fore;
    SetForegroundWindow(window);
    UINT cmd=TrackPopupMenu(menu,TPM_RIGHTBUTTON|TPM_RETURNCMD|TPM_NONOTIFY,
        cursor.x,cursor.y,0,window,nullptr);
    PostMessageW(window,WM_NULL,0,0);
    DestroyMenu(menu);
    openingMenu=false;
    if (cmd==1 || cmd==2) { openPanel(cmd==2); return; }
    if (cmd==3) { togglePin(); if (pinned && !expanded) { openPanel(); return; } }
    if (cmd==4) save(L"hideStrip",hideStrip=!hideStrip);
    if (cmd==5) save(L"reduceMotion",reduceMotion=!reduceMotion);
    if (cmd==6) toggleStartup();
    if (cmd==7) { hidden=!hidden; collapsePanel(); }
    if (cmd==8) PostMessageW(window,WM_CLOSE,0,0);
    if (cmd>=20 && cmd<20+std::size(shortcuts)) setShortcut(int(cmd)-20);
    if (!expanded) restore();
    refresh();
}
namespace {

// Bench runs in an isolated profile, without hotkeys, event hooks, tray icon or
// keyboard activation. The normal UI and transitions still use a real HWND.
struct Sample {
    size_t resident{}, commit{};
    DWORD handles{}, gdi{}, user{};
    void capture() {
        HANDLE proc=GetCurrentProcess();
        struct ExtendedUsage {
            PROCESS_MEMORY_COUNTERS_EX mem;
            size_t privateWs;
            ULONGLONG sharedCommit;
        } usage{};
        usage.mem.cb=sizeof(usage);
        GetProcessMemoryInfo(proc,reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&usage),sizeof(usage));
        resident=usage.privateWs;
        commit=usage.mem.PrivateUsage;
        if (!resident) {
            // Older PSAPI may not supply PrivateWorkingSetSize. Count only
            // resident private pages without trimming or touching their data.
            SYSTEM_INFO info{};
            GetSystemInfo(&info);
            uintptr_t addr=0;
            MEMORY_BASIC_INFORMATION range{};
            PSAPI_WORKING_SET_EX_INFORMATION pages[128]{};
            while (VirtualQuery((void*)addr,&range,sizeof(range))) {
                uintptr_t end=uintptr_t(range.BaseAddress)+range.RegionSize;
                if (end<=addr) break;
                if (range.State==MEM_COMMIT) {
                    for (auto a=addr;a<end;) {
                        DWORD count=0;
                        for (;count<128 && a<end;a+=info.dwPageSize)
                            pages[count++].VirtualAddress=(void*)a;
                        if (QueryWorkingSetEx(proc,pages,count*sizeof(*pages))) {
                            for (DWORD i=0;i<count;i++)
                                if (pages[i].VirtualAttributes.Valid && !pages[i].VirtualAttributes.Shared)
                                    resident+=info.dwPageSize;
                        }
                    }
                }
                addr=end;
            }
        }
        GetProcessHandleCount(proc,&handles);
        gdi=GetGuiResources(proc,GR_GDIOBJECTS);
        user=GetGuiResources(proc,GR_USEROBJECTS);
    }
    void write(std::ofstream& out) const {
        out<<"{\"private_working_set_bytes\":"<<resident<<",\"private_commit_bytes\":"<<commit
           <<",\"handles\":"<<handles<<",\"gdi\":"<<gdi<<",\"user\":"<<user<<"}";
    }
};
double cpuTime() {
    FILETIME a,b,k,u;
    GetProcessTimes(GetCurrentProcess(),&a,&b,&k,&u);
    ULARGE_INTEGER kernel{},user{};
    kernel.LowPart=k.dwLowDateTime; kernel.HighPart=k.dwHighDateTime;
    user.LowPart=u.dwLowDateTime; user.HighPart=u.dwHighDateTime;
    return (kernel.QuadPart+user.QuadPart)/10000.;
}
struct Trial {
    enum State { Idle, Warm, Cycles, Rest, Quiescent } state=Idle;
    Sample idle,warm,opened,end,after;
    std::vector<double> frames,latency,drawTimes,wakeDelays;
    double lastFrame{},cpu0{},time0{};
    int cycles{};
    void frame() {
        if (state!=Cycles) return;
        double now=ms();
        if (lastFrame!=0) frames.push_back(now-lastFrame);
        lastFrame=now;
    }
    void tick() {
        KillTimer(window,BENCH);
        if (animating) { SetTimer(window,BENCH,16,nullptr); return; }
        if (state==Idle) {
            idle.capture();
            state=Warm;
        }
        if (state==Warm || state==Cycles) {
            if (!expanded) {
                if (state==Warm && cycles==4) { warm.capture(); state=Cycles; cycles=0; }
                else if (state==Cycles && cycles>=100) {
                    end.capture(); state=Rest;
                    SetTimer(window,BENCH,fullBench ? 90000 : 1000,nullptr); return;
                }
                double t=ms();
                openPanel(false);
                UpdateWindow(window);
                if (state==Cycles) latency.push_back(ms()-t);
            } else {
                if (state==Cycles && cycles==0) opened.capture();
                ++cycles;
                collapsePanel();
            }
            lastFrame=0;
            if (animating) frame();
            SetTimer(window,BENCH,expanded?195:155,nullptr);
            return;
        }
        if (state==Rest) {
            after.capture();
            state=Quiescent;
            cpu0=cpuTime(); time0=ms();
            SetTimer(window,BENCH,fullBench ? 300000 : 2000,nullptr);
            return;
        }
        double elapsed=ms()-time0;
        SYSTEM_INFO sys{}; GetSystemInfo(&sys);
        double cpu=(cpuTime()-cpu0)*100./(elapsed*sys.dwNumberOfProcessors);
        SYSTEM_POWER_STATUS power{}; GetSystemPowerStatus(&power);
        auto p95=[](std::vector<double>& v) {
            if (v.empty()) return 0.;
            std::sort(v.begin(),v.end());
            return v[size_t(std::ceil(v.size()*.95))-1];
        };
        std::ofstream out("bench.json");
        out<<"{\n  \"visible\":"<<(visibleBench?"true":"false")
           <<", \"full\":"<<(fullBench?"true":"false")
           <<", \"scale\":"<<scale<<", \"cycles\":"<<cycles
           <<", \"ac_line_status\":"<<int(power.ACLineStatus)
           <<",\n  \"idle_ms\":"<<elapsed<<", \"idle_cpu_pct\":"<<cpu
           <<",\n  \"open_to_first_paint_p95_ms\":"<<p95(latency)
           <<", \"frame_intervals\":"<<frames.size()<<", \"frame_p95_ms\":"<<p95(frames)
           <<", \"frame_max_ms\":"<<(frames.empty()?0.:frames.back())
           <<", \"draw_p95_ms\":"<<p95(drawTimes)<<", \"wake_delay_p95_ms\":"<<p95(wakeDelays)
           <<",\n  \"unopened\":"; idle.write(out);
        out<<",\n  \"warm\":"; warm.write(out);
        out<<",\n  \"expanded\":"; opened.write(out);
        out<<",\n  \"collapsed\":"; end.write(out);
        out<<",\n  \"rested\":"; after.write(out);
        out<<"\n}\n"; out.close();
        benchClosing=true;
        PostMessageW(window,WM_CLOSE,0,0);
    }
} trial;

void quit() {
    if (closing) return;
    closing=true;
    if (geometryHook) UnhookWinEvent(geometryHook);
    if (foregroundHook) UnhookWinEvent(foregroundHook);
    if (shortcutRegistered) UnregisterHotKey(window,hkId);
    if (trayAdded) Shell_NotifyIconW(NIM_DELETE,&tray);
    fringe.destroy();
    if (ready) closeApp();
    ready=false;
    if (IsWindow(tooltip)) DestroyWindow(tooltip);
    DestroyWindow(window);
    window=nullptr;
}

LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l) {
    if (m==WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (m==WM_ERASEBKGND) return 1;
    if (!ready) return DefWindowProcW(h,m,w,l);
    if (m==WM_MOUSEACTIVATE && (!expanded || bench)) return MA_NOACTIVATE;
    if (m>=WM_MOUSEFIRST && m<=WM_MOUSELAST && (animating || bench)) return 0;
    if (m==WM_MOUSEMOVE) {
        if (!hovered) {
            hovered=true;
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};
            TrackMouseEvent(&track);
            if (strip) SetTimer(h,DWELL,250,nullptr);
        }
        setTip({GET_X_LPARAM(l),GET_Y_LPARAM(l)});
        if (tooltip && !tooltipText.empty()) {
            MSG event{h,m,w,l,DWORD(GetMessageTime()),{}};
            GetCursorPos(&event.pt);
            SendMessageW(tooltip,TTM_RELAYEVENT,0,(LPARAM)&event);
        }
    }
    if (m==WM_MOUSELEAVE) {
        bool retract=peek;
        resetHover();
        if (retract && !expanded && !held) refresh();
    }
    if (m==WM_LBUTTONDOWN && strip) { openPanel(); return 0; }
    LRESULT result=0;
    if (!closing && appMessage(m,w,l,result)) return result;
    if (m==taskbarCreated && m && !bench) {
        trayAdded=false; trayAttempts=0;
        addTray(); syncWindow(); return 0;
    }
    switch(m) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc=BeginPaint(h,&ps);
            if (animating) SetViewportOrgEx(dc,current.x-hostBox.x,current.y-hostBox.y,nullptr);
            paint(dc);
            EndPaint(h,&ps);
            return 0;
        }
        case WM_PRINTCLIENT: paint((HDC)w); return 0;
        case WM_TIMER:
            if (w==DWELL) {
                KillTimer(h,DWELL);
                if (strip && hovered && !expanded) { peek=true; refresh(); }
            } else if (w==SYNC_TIMER) {
                KillTimer(h,SYNC_TIMER); syncPending=false; syncWindow();
            } else if (w==BENCH && bench) trial.tick();
            else if (w==RETRY_TRAY) addTray();
            else break;
            return 0;
        case SYNC:
            // Coalesce event bursts during resize and F11 transitions.
            SetTimer(h,SYNC_TIMER,40,nullptr);
            return 0;
        case WM_DPICHANGED:
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
            if (m==WM_SETTINGCHANGE && w!=SPI_SETWORKAREA && w!=SPI_SETCLIENTAREAANIMATION) break;
            snapshotReady=false;
            sizeToDesktop();
            if (!entering && !closing) { finish(); syncWindow(); }
            return 0;
        case WM_POWERBROADCAST:
            if (w==PBT_APMRESUMEAUTOMATIC || w==PBT_APMRESUMESUSPEND) {
                sizeToDesktop(); syncWindow(); refresh();
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(w)==WA_INACTIVE && !pinned && !held && !openingMenu && !entering &&
                !bench && !own((HWND)l)) {
                // Never steal focus back from the newly clicked window.
                previous=nullptr;
                collapsePanel();
            }
            break;
        case WM_HOTKEY:
            if (w==hkId && !held && !bench) openPanel(true);
            return 0;
        case TRAY:
            if (l==WM_LBUTTONUP) openPanel();
            if (l==WM_RBUTTONUP || l==WM_CONTEXTMENU) showSettings();
            return 0;
        case SHOW: if (!held) openPanel(); return 0;
        case WM_CONTEXTMENU: if (!bench) showSettings(); return 0;
        case WM_CLOSE:
            if (!held && !openingMenu) quit();
            return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION: if (w) quit(); return 0;
    }
    return DefWindowProcW(h,m,w,l);
}
int run(HINSTANCE instance) {
    readPrefs();
    HICON icon=LoadIconW(instance,MAKEINTRESOURCEW(1));
    if (!icon) icon=LoadIconW(nullptr,IDI_APPLICATION);
    WNDCLASSW wc{};
    wc.hInstance=instance; wc.lpfnWndProc=proc; wc.lpszClassName=windowClass;
    wc.hIcon=icon; wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if (!RegisterClassW(&wc)) return 2;
    window=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,
        windowClass,L"Perch",WS_POPUP|WS_CLIPCHILDREN,0,0,1,1,nullptr,nullptr,instance,nullptr);
    if (!window) return 3;
    DWORD noCorner=1;
    DwmSetWindowAttribute(window,33,&noCorner,sizeof(noCorner));
    sizeToDesktop();
    tray.cbSize=sizeof(tray); tray.hWnd=window; tray.uID=1;
    tray.uFlags=NIF_ICON|NIF_TIP|NIF_MESSAGE;
    // Give the notification area a recognizable, DPI-sized mark.
    int size=GetSystemMetricsForDpi(SM_CXSMICON,GetDpiForWindow(window));
    Gdiplus::Bitmap mark(size,size,PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&mark);
        g.Clear(Gdiplus::Color(0,0,0,0));
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        art::fill(g,0,0,float(size),float(size),size*.29f,art::ink);
        art::icon(g,art::Mark,size*.5f,size*.47f,size*.89f,art::mint);
    }
    HICON trayIcon{};
    mark.GetHICON(&trayIcon);
    tray.hIcon=trayIcon?trayIcon:icon; tray.uCallbackMessage=TRAY;
    lstrcpynW(tray.szTip,L"Perch  ·  Right-click for settings",128);
    addTray(); setShortcut(shortcut);
    initApp();
    ready=true;
    if (!bench) {
        initTip(); taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
        foregroundHook=SetWinEventHook(EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND,nullptr,
            watchEvent,0,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS);
        syncWindow();
    } else {
        trial.frames.reserve(3000); trial.latency.reserve(100);
        SetTimer(window,BENCH,fullBench?60000:1000,nullptr);
    }
    refresh();
    frameTimer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                     TIMER_MODIFY_STATE|SYNCHRONIZE);
    if (!frameTimer) frameTimer=CreateWaitableTimerW(nullptr,FALSE,nullptr);
    MSG msg{};
    for (;;) {
        if (!animating) {
            if (GetMessageW(&msg,nullptr,0,0)<=0) break;
        } else if (ms()>=nextFrame) {
            // Skip missed deadlines rather than queueing catch-up frames.
            double now=ms();
            double late=now-nextFrame;
            nextFrame+=framePeriod*(1.+std::floor((now-nextFrame)/framePeriod));
            step();
            if (bench) {
                if (trial.state==Trial::Cycles) {
                    trial.wakeDelays.push_back(late);
                    trial.drawTimes.push_back(ms()-now);
                }
                trial.frame();
            }
            continue;
        } else if (!PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            double wait=nextFrame-ms();
            if (wait<=0.) continue;
            LARGE_INTEGER due{};
            due.QuadPart=-std::max<LONGLONG>(1,LONGLONG(wait*10000.));
            bool armed=frameTimer && SetWaitableTimer(frameTimer,&due,0,nullptr,nullptr,FALSE);
            MsgWaitForMultipleObjectsEx(armed?1:0,armed?&frameTimer:nullptr,
                DWORD(std::ceil(wait))+1,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            continue;
        }
        if (msg.message==WM_QUIT) break;
        if (msg.message==WM_KEYDOWN && msg.wParam==VK_TAB && expanded && !held &&
            IsChild(window,msg.hwnd)) {
            SendMessageW(window,WM_KEYDOWN,VK_TAB,msg.lParam);
            continue;
        }
        if (msg.message==WM_KEYDOWN && msg.wParam==VK_ESCAPE && expanded && !held &&
            (msg.hwnd==window || IsChild(window,msg.hwnd))) {
            collapsePanel();
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (window) quit();
    stopPacing();
    if (frameTimer) CloseHandle(frameTimer);
    back.clear(); slide.clear();
    if(trayIcon) DestroyIcon(trayIcon);
    return int(msg.wParam);
}
} // namespace
} // namespace perch

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR args,int) {
    using namespace perch;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const wstring arg=args?args:L"";
    fullBench=arg==L"--bench-full" || arg==L"--bench-full-visible";
    visibleBench=arg==L"--bench-visible" || arg==L"--bench-full-visible";
    bench=arg==L"--bench" || fullBench || visibleBench;
    if (bench) SetEnvironmentVariableW(L"PERCH_TEST",L"1");
    HANDLE mutex=nullptr;
    if (!bench) {
        mutex=CreateMutexW(nullptr,FALSE,L"Local\\Perch.Widget.1");
        if (mutex && GetLastError()==ERROR_ALREADY_EXISTS) {
            HWND prior=FindWindowW(windowClass,L"Perch");
            if (prior) {
                DWORD pid{};
                GetWindowThreadProcessId(prior,&pid);
                if (pid) AllowSetForegroundWindow(pid);
                PostMessageW(prior,SHOW,0,0);
            }
            CloseHandle(mutex);
            return 0;
        }
    }
    INITCOMMONCONTROLSEX common{sizeof(common),ICC_STANDARD_CLASSES|ICC_WIN95_CLASSES};
    InitCommonControlsEx(&common);
    HRESULT ole=OleInitialize(nullptr);
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR session{};
    int status=1;
    if (Gdiplus::GdiplusStartup(&session,&startup,nullptr)==Gdiplus::Ok) {
        status=run(instance);
        Gdiplus::GdiplusShutdown(session);
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    if (mutex) CloseHandle(mutex);
    return status;
}
