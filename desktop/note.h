#pragma once
#include <windows.h>
#include <string>
namespace note {
std::wstring load();
void save(std::wstring text, HWND owner, UINT doneMessage);
void shutdown();
}
