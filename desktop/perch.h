#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
namespace perch {
// Implemented in shell.cpp. All call sites are on the UI thread.
// sizes logical: panel 540x268, compact 96x24 (busy 144x30), strip 96x4
extern HWND window;
extern float scale; // visual desktop px per logical unit
extern bool expanded, pinned;
void openPanel(bool quickNote=false);
void collapsePanel();
void refresh(); // relayout compact dimensions when busy changes; repaint
void showSettings(); // popup menu at cursor, includes pin toggle, hotkey, hide, startup, quit
void togglePin();
void hold(bool enabled); // suppress dismissal while dragging, modal, etc.
void alert(const std::wstring& title,const std::wstring& message); // tray balloon, defer if full screen
// Implemented in app.cpp. GDI+ started by shell.
void initApp();  // after window created
void closeApp(); // before destruction
bool busy();  // compact enlarged?
void onOpen(bool quickNote); // when opening begins; call even when already expanded on quickNote
void onSettled(); // place child hwnds and focus after expand animation ends or dpi change
void onClose(); // at beginning of collapse. Hides child hwnds
void draw(Gdiplus::Graphics& g,bool panel,bool strip); // logical coordinates scale transform set by shell
std::wstring tip(int x,int y); // logical coords in current state
bool appMessage(UINT msg,WPARAM w,LPARAM l,LRESULT& result); // forward all messages including timer, mouse (physical coords), key, command. return true to consume. reserve timer ids >= 1000 for app
}
