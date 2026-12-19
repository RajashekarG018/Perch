#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace perch {
// Fractional coverage for the pill and the two concave shoulders of the
// expanded panel. Text and the native edit controls keep their normal HWND.
struct Contour {
    int w,h;
    float radius,shoulder;
    Contour(int width,int height,float scale,bool open)
        :w(width),h(height),radius(std::min(height*.5f,24.f*scale)),shoulder(open?8.f*scale:0.f){}
    float inset(float y) const {
        if(y<shoulder) return std::sqrt(std::max(0.f,y*(2.f*shoulder-y)));
        float dy=std::max(0.f,radius-(shoulder>0?h-y:std::min(y,h-y)));
        return shoulder+radius-std::sqrt(std::max(0.f,radius*radius-dy*dy));
    }
    template<class Put> int row(int y,Put put) const {
        float lo=inset(float(y)),hi=inset(float(y+1));
        if(lo>hi)std::swap(lo,hi);
        const int inside=int(std::ceil(hi));
        for(int x=int(std::floor(lo));x<inside;++x) {
            float coverage=0;
            for(int i=0;i<12;++i)
                coverage+=std::clamp(float(x+1)-inset(y+(i+.5f)/12.f),0.f,1.f);
            put(x,BYTE(std::round(coverage*(255.f/12))));
        }
        return inside;
    }
};

// Only the antialiased fringe needs a transparent surface. It is nonactivating,
// click-through and never covers an interactive pixel. No background sampling.
class Fringe {
    HWND layer{};
    bool visible{};
public:
    void hide() {
        if(layer && IsWindowVisible(layer)) ShowWindow(layer,SW_HIDE);
    }
    void show() {
        if(layer && visible && !IsWindowVisible(layer)) ShowWindow(layer,SW_SHOWNOACTIVATE);
    }
    void destroy() {
        if(layer) DestroyWindow(layer);
        layer=nullptr;visible=false;
    }
    HRGN prepare(HWND owner,int x,int y,const Contour& shape) {
        if(!layer)
            layer=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW,
                L"STATIC",nullptr,WS_POPUP,0,0,1,1,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!layer)return nullptr;
        const int w=shape.w,h=shape.h;
        BITMAPINFO info{};
        info.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};
        HDC dc=CreateCompatibleDC(nullptr);
        if(!dc)return nullptr;
        void* data{};
        HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
        if(!bitmap){DeleteDC(dc);return nullptr;}
        auto old=SelectObject(dc,bitmap);
        auto pixels=static_cast<uint32_t*>(data);
        std::fill_n(pixels,size_t(w)*h,0u);
        std::vector<RECT> runs;
        for(int i=0;i<h;++i) {
            int start=shape.row(i,[&](int col,BYTE alpha) {
                pixels[i*w+col]=pixels[i*w+w-1-col]=uint32_t(alpha)<<24;
            });
            if(!runs.empty() && runs.back().left==start) ++runs.back().bottom;
            else runs.push_back({start,i,w-start,i+1});
        }
        DWORD bytes=DWORD(runs.size()*sizeof(RECT));
        std::vector<BYTE> region(sizeof(RGNDATAHEADER)+bytes);
        auto r=reinterpret_cast<RGNDATA*>(region.data());
        r->rdh={sizeof(RGNDATAHEADER),RDH_RECTANGLES,DWORD(runs.size()),bytes,{0,0,w,h}};
        memcpy(r->Buffer,runs.data(),bytes);
        HRGN interior=ExtCreateRegion(nullptr,DWORD(region.size()),r);
        POINT pos{x,y},src{};
        SIZE size{w,h};
        BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        visible=interior && UpdateLayeredWindow(layer,nullptr,&pos,&size,dc,&src,0,&blend,ULW_ALPHA);
        SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
        if(!visible){if(interior)DeleteObject(interior);hide();return nullptr;}
        if(IsWindowVisible(owner)) show();
        return interior;
    }
};
}
