#pragma once
#include "perch.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace perch::art {
using namespace Gdiplus;
inline const Color ink(0,0,0), white(248,249,250), gray(162,164,170), mint(135,238,202);
inline const Color panel(14,14,15), hover(19,19,21), button(31,31,34), line(42,42,45);

inline void rounded(GraphicsPath& p,float x,float y,float w,float h,float radius) {
    float d=std::min({2*radius,w,h});
    if(d<=0) {p.AddRectangle(RectF(x,y,w,h));return;}
    p.AddArc(x,y,d,d,180.f,90.f);p.AddArc(x+w-d,y,d,d,270.f,90.f);
    p.AddArc(x+w-d,y+h-d,d,d,0.f,90.f);p.AddArc(x,y+h-d,d,d,90.f,90.f);
    p.CloseFigure();
}
inline void fill(Graphics& g,float x,float y,float w,float h,float r,Color color) {
    if(w<=0 || h<=0)return;
    SolidBrush b(color);GraphicsPath p;rounded(p,x,y,w,h,r);g.FillPath(&b,&p);
}
inline void outline(Graphics& g,float x,float y,float w,float h,float r,Color color,float stroke=1.f) {
    Pen pen(color,stroke);GraphicsPath p;rounded(p,x,y,w,h,r);g.DrawPath(&pen,&p);
}
struct Stroke:Pen {
    Stroke(Color c,float width):Pen(c,width) {
        SetLineJoin(LineJoinRound);SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    }
};
inline void path(Graphics& g,Pen& pen,std::initializer_list<PointF> points) {
    g.DrawLines(&pen,points.begin(),int(points.size()));
}
inline void dot(Graphics& g,float x,float y,float r,Color c) {
    SolidBrush b(c);g.FillEllipse(&b,x-r,y-r,2*r,2*r);
}
enum Symbol { House,Swap,ClockFace,Paper,Folder,Pin,Settings,Down,Play,Pause,Up,Remove,Add,
              Left,Right,Refresh,Mark,Send,Arrow,Check,File,Inbox };
inline void icon(Graphics& g,Symbol s,float x,float y,float size,Color c) {
    auto state=g.Save();
    g.TranslateTransform(x-size/2,y-size/2);
    g.ScaleTransform(size/24,size/24);
    Stroke p(c,size<=18?2.12f:1.8f);
    switch(s) {
        case House: {
            GraphicsPath h; h.AddLine(3.f,10.f,12.f,2.9f);h.AddLine(12.f,2.9f,21.f,10.f);
            h.AddLine(21.f,10.f,21.f,19.f);h.AddArc(19.f,17.f,2.f,4.f,0.f,90.f);
            h.AddLine(20.f,21.f,15.f,21.f);h.AddLine(15.f,21.f,15.f,15.f);
            h.AddArc(13.f,14.f,2.f,2.f,0.f,-90.f);h.AddLine(14.f,14.f,10.f,14.f);
            h.AddArc(9.f,14.f,2.f,2.f,270.f,-90.f);h.AddLine(9.f,15.f,9.f,21.f);
            h.AddLine(9.f,21.f,4.f,21.f);h.AddArc(3.f,17.f,2.f,4.f,90.f,90.f);
            h.CloseFigure();g.DrawPath(&p,&h);break;
        }
        case Swap:
            path(g,p,{{3,8},{20,8},{15,3}});path(g,p,{{21,16},{4,16},{9,21}});break;
        case ClockFace:
            g.DrawEllipse(&p,3.5f,5.f,17.f,17.f);path(g,p,{{10,2},{14,2}});
            path(g,p,{{19,6.5f},{20.5f,5}});path(g,p,{{12,13.5f},{15,10}});break;
        case Paper:
            path(g,p,{{20,14},{13,21},{5,21},{3.5f,19.5f},{3.5f,4},{5,2.5f},{18.5f,2.5f},{20,4},{20,14},{14.5f,14},{13,15.5f},{13,21}});
            path(g,p,{{7.5f,7.5f},{16,7.5f}});path(g,p,{{7.5f,11},{12,11}});break;
        case Folder: {
            GraphicsPath f;f.AddArc(2.f,4.f,4.f,4.f,180.f,90.f);
            f.AddLine(4.f,4.f,9.f,4.f);f.AddLine(9.f,4.f,12.f,7.f);
            f.AddArc(18.f,7.f,4.f,4.f,270.f,90.f);f.AddArc(18.f,16.f,4.f,4.f,0.f,90.f);
            f.AddArc(2.f,16.f,4.f,4.f,90.f,90.f);f.CloseFigure();g.DrawPath(&p,&f);
            path(g,p,{{2,10},{22,10}});break;
        }
        case Pin:
            g.TranslateTransform(12.f,12.f);g.RotateTransform(35);g.TranslateTransform(-12.f,-12.f);
            path(g,p,{{6,3},{18,3}});path(g,p,{{8,3},{8,10},{5,13},{5,14},{19,14},{19,13},{16,10},{16,3}});
            path(g,p,{{12,14},{12,21}});break;
        case Settings:
            path(g,p,{{3,7},{6,7}});path(g,p,{{12,7},{21,7}});
            path(g,p,{{3,17},{12,17}});path(g,p,{{18,17},{21,17}});
            g.DrawEllipse(&p,6.f,4.f,6.f,6.f);g.DrawEllipse(&p,12.f,14.f,6.f,6.f);break;
        case Down: path(g,p,{{5,9},{12,16},{19,9}});break;
        case Up: path(g,p,{{5,15},{12,8},{19,15}});break;
        case Left: path(g,p,{{15,5},{8,12},{15,19}});break;
        case Right: path(g,p,{{9,5},{16,12},{9,19}});break;
        case Play: path(g,p,{{7,4},{19,12},{7,20},{7,4}});break;
        case Pause: fill(g,6,4,4,16,1.5f,c);fill(g,14,4,4,16,1.5f,c);break;
        case Remove: path(g,p,{{6,6},{18,18}});path(g,p,{{18,6},{6,18}});break;
        case Add: path(g,p,{{5,12},{19,12}});path(g,p,{{12,5},{12,19}});break;
        case Check: path(g,p,{{4,12},{9,17},{20,6}});break;
        case Refresh:
            g.DrawArc(&p,3.5f,3.5f,17.f,17.f,15.f,313.f);path(g,p,{{20,3},{20,8},{15,8}});break;
        case Mark: {
            // The two sweeping wings also form the slash in the tray mark.
            GraphicsPath wing;wing.AddBezier(1.f,6.f,6.f,5.f,9.f,7.f,11.f,11.f);
            wing.AddBezier(11.f,11.f,14.f,5.f,18.f,3.f,23.f,4.f);
            wing.AddBezier(23.f,4.f,17.f,6.f,16.f,14.f,10.f,18.f);
            wing.AddBezier(10.f,18.f,8.f,12.f,5.f,8.f,1.f,6.f);
            wing.CloseFigure();SolidBrush brush(c);g.FillPath(&brush,&wing);
            path(g,p,{{5,20},{17,20}});break;
        }
        case Arrow: path(g,p,{{4,12},{20,12}});path(g,p,{{13,5},{20,12},{13,19}});break;
        case Send: path(g,p,{{12,20},{12,4}});path(g,p,{{5,11},{12,4},{19,11}});break;
        case File: path(g,p,{{5,3},{14,3},{19,8},{19,21},{5,21},{5,3}});path(g,p,{{14,3},{14,8},{19,8}});break;
        case Inbox: path(g,p,{{2,13},{6,5},{18,5},{22,13},{22,20},{2,20},{2,13},{8,13},{10,16},{14,16},{16,13},{22,13}});break;
    }
    g.Restore(state);
}

// Larger illustrations share an optical 64 x 56 grid, with a single accent.
inline void illustration(Graphics& g,Symbol s,float x,float y,float zoom=1) {
    auto state=g.Save();
    g.TranslateTransform(x-32*zoom,y-28*zoom);g.ScaleTransform(zoom,zoom);
    Stroke edge(white,1.9f),detail(Color(148,151,156),1.5f),accent(mint,2.1f);
    if(s==Swap) {
        fill(g,3,11,40,29,4,Color(14,15,16));outline(g,3,11,40,29,4,white,1.9f);
        path(g,edge,{{1,44},{44,44}});
        fill(g,37,16,25,35,5,ink);fill(g,40,16,21,32,4,Color(18,19,20));
        outline(g,40,16,21,32,4,white,1.9f);path(g,detail,{{48,44},{53,44}});
        path(g,accent,{{14,23},{31,23},{27,19}});path(g,accent,{{31,29},{14,29},{18,33}});
    } else if(s==ClockFace) {
        g.DrawEllipse(&edge,9.f,5.f,46.f,46.f);
        for(int i=0;i<12;i++) {
            float a=i*3.14159265f/6,dx=std::sin(a),dy=-std::cos(a);
            g.DrawLine(&detail,32+dx*17,28+dy*17,32+dx*19,28+dy*19);
        }
        g.DrawArc(&accent,9.f,5.f,46.f,46.f,-90.f,150.f);
        path(g,edge,{{32,16},{32,28},{40,33}});dot(g,32,28,2.4f,mint);
    } else {
        GraphicsPath folder;
        folder.AddArc(6.f,9.f,10.f,10.f,180.f,90.f);folder.AddLine(11.f,9.f,24.f,9.f);
        folder.AddLine(24.f,9.f,30.f,15.f);folder.AddArc(48.f,15.f,10.f,10.f,270.f,90.f);
        folder.AddArc(48.f,37.f,10.f,10.f,0.f,90.f);folder.AddArc(6.f,37.f,10.f,10.f,90.f,90.f);
        folder.CloseFigure();SolidBrush bg(Color(18,19,21));g.FillPath(&bg,&folder);g.DrawPath(&edge,&folder);
        fill(g,11,20,42,14,3,mint);
        fill(g,6,25,52,22,5,Color(22,23,25));outline(g,6,25,52,22,5,white,1.9f);
        path(g,detail,{{14,33},{26,33}});
    }
    g.Restore(state);
}
}
