#pragma once
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <stdexcept>

namespace accountless {
inline constexpr wchar_t loopback[]=L"http://127.0.0.1:47831";
inline std::filesystem::path folder() {
    wchar_t root[32768]{};
    auto n=GetEnvironmentVariableW(L"LOCALAPPDATA",root,32768);
    if(!n || n>=32768) throw std::runtime_error("Missing Windows local data folder.");
    return std::filesystem::path(root)/L"Perch"/L"Accountless";
}
inline std::wstring origin() {
    std::ifstream in(folder()/L"origin.txt");
    std::string site;
    if(!std::getline(in,site) || site.empty()) throw std::runtime_error("Run PerchSetup to choose your relay first.");
    return {site.begin(),site.end()};
}
inline std::filesystem::path profile(const std::wstring& site) {
    return folder()/(site==loopback?L"local":L"remote");
}
inline void writeConfig(const std::filesystem::path& path,const std::string& value) {
    auto tmp=path;tmp+=L".new";
    std::ofstream stream(tmp,std::ios::binary|std::ios::trunc);
    stream<<value<<'\n';
    stream.close();
    if(!stream || !MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Could not save relay configuration.");
}
} // namespace accountless
