#include "../clients/transfer.h"
#include "../clients/json.hpp"
#include <windows.h>
#include <filesystem>
#include <iostream>
#include <string>
using Json=nlohmann::json;
std::wstring wide(const std::string& s) {
    if(s.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    if(!n) throw std::runtime_error("Invalid UTF-8");
    std::wstring w(n,0);
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),w.data(),n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if(w.empty()) return {};
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);
    if(!n) throw std::runtime_error("Invalid UTF-16");
    std::string s(n,0);
    WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);
    return s;
}
Json status(const tx::Status& s) {
    return {{"state",s.state},{"code",narrow(s.code)},{"url",narrow(s.url)},{"confirmed",s.confirmed}};
}
int main() {
    std::string line;
    while(std::getline(std::cin,line)) {
        Json result;
        try {
            auto cmd=Json::parse(line);
            auto op=cmd.at("op").get<std::string>();
            if(op=="configure") {
                tx::configure(wide(cmd.at("origin")),wide(cmd.at("dir")));
                result={{"hash",tx::bootstrapHash()}};
            } else if(op=="status") result=status(tx::status());
            else if(op=="invite") result=status(tx::invite());
            else if(op=="confirm") result=status(tx::confirm());
            else if(op=="send") {
                tx::send(wide(cmd.at("path")),[](int){return true;});
                result=true;
            } else if(op=="receive") {
                result=narrow(tx::receive(cmd.at("id"),wide(cmd.at("dir")),[](int){return true;}));
            } else if(op=="list") {
                result=Json::array();
                for(auto& f:tx::list()) result.push_back({{"id",f.id},{"name",narrow(f.name)},{"size",f.size},{"outgoing",f.outgoing},{"damaged",f.damaged}});
            } else if(op=="remove") {tx::remove(cmd.at("id"));result=true;}
            else if(op=="revoke") {tx::revoke();result=true;}
            else throw std::runtime_error("Unknown command");
            std::cout << Json{{"ok",true},{"result",result}}.dump() << std::endl;
        } catch(const std::exception& e) {
            std::cout << Json{{"ok",false},{"error",e.what()}}.dump() << std::endl;
        }
    }
}
