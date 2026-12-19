#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>
#include <cstddef>
namespace shelf {
using Paths=std::vector<std::wstring>;
void init(HWND window, std::function<void(Paths)> onDrop);
void shutdown();
Paths pick(HWND owner);
bool add(const std::wstring& path);
const std::vector<std::wstring>& paths();
void remove(size_t index);
void drag(size_t index);
}
