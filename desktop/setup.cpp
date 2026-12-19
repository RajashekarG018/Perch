#include "accountless.h"
#include "../clients/transfer.h"
#include <iostream>
int wmain(int argc,wchar_t** argv) {
    if(argc!=2) {
        std::cerr<<"Usage: PerchSetup.exe --local | https://your-relay-host | --check\n";
        return 2;
    }
    try {
        std::wstring site=argv[1];
        if(site==L"--check") {
            site=accountless::origin();
            tx::configure(site,accountless::profile(site).wstring());
            auto status=tx::status();
            std::cout<<"Accountless inbox connected ("<<status.state<<").\n";
            return 0;
        }
        for(auto c:site) if(c<33||c>126) throw std::runtime_error("Use an ASCII HTTPS origin.");
        if(site==L"--local") site=accountless::loopback;
        auto dir=accountless::profile(site);
        tx::configure(site,dir.wstring());
        if(site==accountless::loopback) {
            accountless::writeConfig(dir/L"bootstrap.txt",tx::bootstrapHash());
            std::cout<<"Loopback device ready. Start the local relay before opening Transfer.\n";
        } else std::cout<<"Set your Worker's PERCH_BOOTSTRAP_HASH to\n"<<tx::bootstrapHash()<<"\n";
        accountless::writeConfig(accountless::folder()/L"origin.txt",std::string(site.begin(),site.end()));
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<e.what()<<"\n"; return 1;
    }
}
