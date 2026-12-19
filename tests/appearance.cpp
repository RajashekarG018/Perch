#include "../desktop/app.cpp"
#include "../desktop/contour.h"
#include <cassert>
#include <cstdio>
namespace perch {
HWND window{};
bool expanded=true,pinned=false;
float scale=1.f;
void togglePin() {}
void hold(bool) {}
void refresh() {}
void openPanel(bool) {}
void collapsePanel() {}
void showSettings() {}
void alert(const std::wstring&,const std::wstring&) {}
void preview(int dpi) {
    scale=dpi/100.f;
    int w=int(540*scale),h=int(268*scale),gap=int(20*scale);
    Bitmap sheet(2*w+3*gap,3*h+4*gap,PixelFormat32bppARGB);
    Graphics canvas(&sheet);
    canvas.Clear(Color(100,112,134));
    for(int i=0;i<6;i++) {
        page=Page(i%5);
        phone.state=i==5?"paired":"alone";
        if(i==5)page=Transfer;
        if(i==3)noteStatus=L"Saved";
        Bitmap surface(w,h,PixelFormat32bppARGB);
        {
            Graphics g(&surface);
            g.Clear(Color(0,0,0));
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.ScaleTransform(scale,scale);
            draw(g,true,false);
            assert(tip(82,237)==L"Home" && tip(176,237)==L"Transfer");
            if(page==Home) assert(tip(106,122)==L"Transfer");
            if(page==Notes) label(g,L"Check the transfer on mobile data.",46,90,440,28,16);
            if(page==Focus) label(g,L"Review the next milestone",203,94,280,24,16);
        }
        Contour contour(w,h,scale,true);
        for(int y=0;y<h;y++){
            int x0=int(std::floor(std::min(contour.inset(float(y)),contour.inset(float(y+1)))));
            for(int x=0;x<x0;x++) {
                surface.SetPixel(x,y,Color(0,0,0,0));surface.SetPixel(w-1-x,y,Color(0,0,0,0));
            }
            contour.row(y,[&](int x,BYTE a) {
                surface.SetPixel(x,y,Color(a,0,0,0));surface.SetPixel(w-1-x,y,Color(a,0,0,0));
            });
        }
        canvas.DrawImage(&surface,gap+(i%2)*(w+gap),gap+(i/2)*(h+gap),w,h);
    }
    CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
    assert(sheet.Save((L"build/appearance-"+std::to_wstring(dpi)+L".png").c_str(),&png,nullptr)==Ok);
}
}
int main() {
    Gdiplus::GdiplusStartupInput start;
    ULONG_PTR cookie{};
    assert(Gdiplus::GdiplusStartup(&cookie,&start,nullptr)==Gdiplus::Ok);
    perch::testing=true;
    for(int dpi:{100,125,150}) perch::preview(dpi);
    perch::fonts.clear();
    Gdiplus::GdiplusShutdown(cookie);
    puts("Rendered all views at 100%, 125% and 150%.");
}
