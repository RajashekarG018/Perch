#include "../desktop/note.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

int main() {
    namespace fs = std::filesystem;
    auto dir=fs::temp_directory_path()/(L"perch-note-test-"+std::to_wstring(GetCurrentProcessId()));
    if(!fs::create_directory(dir) || !SetEnvironmentVariableW(L"LOCALAPPDATA",dir.c_str())) return 2;
    assert(note::load().empty());
    note::save(L"old",nullptr,0);
    note::save(L"latest \u2605\r\nsecond line",nullptr,0);
    note::save(std::wstring(6000,L'\u2605'),nullptr,0); // >16 KiB after encoding
    note::shutdown();
    assert(note::load()==L"latest \u2605\r\nsecond line");
    auto path=dir/L"Perch";
    std::ofstream(path/L"note.draft")<<"recovered";
    assert(note::load()==L"recovered");
    assert(!fs::exists(path/L"note.draft"));
    fs::remove(path/L"note.txt");
    fs::remove(path);
    fs::remove(dir);
    std::cout<<"Note ordering, UTF-8 limit and draft recovery passed.\n";
}
