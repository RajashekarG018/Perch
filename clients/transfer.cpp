#include "transfer.h"
#include "../desktop/accountless.h"
#include "json.hpp"
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <chrono>

namespace tx {
using namespace std;
namespace fs = std::filesystem;
using Json = nlohmann::json;
namespace {
constexpr size_t chunk = 1024*1024, limit = 250*chunk;
wstring site, host;
INTERNET_PORT port;
bool secure;
fs::path stateFile;
Json device;
string displayedPeer;
void check(bool ok, const char* message) { if(!ok) throw runtime_error(message); }
string utf8(const wstring& w) {
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);
    check(n>0,"Invalid text.");
    string s(n,0);
    WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);
    return s;
}
wstring wide(const string& s) {
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    check(n>0,"Invalid text.");
    wstring w(n,0);
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),w.data(),n);
    return w;
}
PUCHAR bytes(const string& s) { return reinterpret_cast<PUCHAR>(const_cast<char*>(s.data())); }
string hex(const string& data) {
    string result;
    constexpr char digits[]="0123456789abcdef";
    for(unsigned char b:data) { result+=digits[b>>4]; result+=digits[b&15]; }
    return result;
}
bool valid(const string& s,size_t n=64) {
    return s.size()==n && s.find_first_not_of("0123456789abcdef")==string::npos;
}
string unhex(const string& s) {
    check(valid(s),"Invalid pairing key.");
    string data;
    for(size_t i=0;i<s.size();i+=2) data+=char(stoul(s.substr(i,2),nullptr,16));
    return data;
}
string randomHex(int n) {
    string s(n,0);
    check(BCryptGenRandom(nullptr,bytes(s),n,BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,"Windows random number generation failed.");
    return hex(s);
}
string digest(const string& in,const string& secret={}) {
    BCRYPT_ALG_HANDLE alg{};
    check(!BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,secret.empty()?0:BCRYPT_ALG_HANDLE_HMAC_FLAG),"SHA-256 unavailable.");
    string result(32,0);
    auto status=BCryptHash(alg,secret.empty()?nullptr:bytes(secret),ULONG(secret.size()),bytes(in),ULONG(in.size()),bytes(result),32);
    BCryptCloseAlgorithmProvider(alg,0);
    check(!status,"Key derivation failed.");
    return result;
}
string derive(const string& peer,const string& label) {
    check(valid(peer),"Invalid phone identity.");
    return digest("perch-v1|"+hex(digest(device.at("token")))+"|"+peer+"|"+label,unhex(device.at("root")));
}
string fileKey(const Item& f) {
    check(valid(f.id,32) && f.size>=0 && f.size<=limit,"Invalid file details.");
    return derive(device.at("peer"),string("file|")+(f.outgoing?"pc":"phone")+"|"+f.id+"|"+to_string(f.size));
}
// Same per-direction, per-file key and big-endian nonce layout as mobile.mjs.
string crypt(bool encrypt,const string& key,unsigned index,const string& data) {
    check(encrypt || data.size()>=16,"Truncated encrypted file.");
    struct Cipher {
        BCRYPT_ALG_HANDLE alg{};
        BCRYPT_KEY_HANDLE key{};
        ~Cipher(){if(key) BCryptDestroyKey(key); if(alg) BCryptCloseAlgorithmProvider(alg,0);}
    } c;
    check(!BCryptOpenAlgorithmProvider(&c.alg,BCRYPT_AES_ALGORITHM,nullptr,0) &&
        !BCryptSetProperty(c.alg,BCRYPT_CHAINING_MODE,(PUCHAR)BCRYPT_CHAIN_MODE_GCM,sizeof(BCRYPT_CHAIN_MODE_GCM),0) &&
        !BCryptGenerateSymmetricKey(c.alg,&c.key,nullptr,0,bytes(key),32,0),"AES-GCM unavailable.");
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    BYTE iv[12]{};
    for(int i=0;i<4;i++) iv[11-i]=BYTE(index>>(8*i));
    DWORD n=DWORD(data.size())-(encrypt?0:16), written=0;
    string out(n+16,0);
    info.pbNonce=iv; info.cbNonce=12;
    info.pbTag=encrypt?bytes(out)+n:bytes(data)+n; info.cbTag=16;
    auto fn=encrypt?BCryptEncrypt:BCryptDecrypt;
    auto rc=fn(c.key,n?bytes(data):nullptr,n,&info,nullptr,0,n?bytes(out):nullptr,n,&written,0);
    check(!rc && written==n,"Integrity check failed. Please resend the file.");
    out.resize(n+(encrypt?16:0));
    return out;
}
string encode(const string& data) {
    DWORD n=0, flags=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
    check(CryptBinaryToStringA(bytes(data),DWORD(data.size()),flags,nullptr,&n),"Filename encoding failed.");
    string s(n,0);
    check(CryptBinaryToStringA(bytes(data),DWORD(data.size()),flags,s.data(),&n),"Filename encoding failed.");
    s.resize(n);
    while(!s.empty() && s.back()=='=') s.pop_back();
    replace(s.begin(),s.end(),'+','-');replace(s.begin(),s.end(),'/','_');
    return s;
}
string decode(string s) {
    check(!s.empty() && s.size()<=4096,"Invalid filename.");
    replace(s.begin(),s.end(),'-','+');replace(s.begin(),s.end(),'_','/');
    while(s.size()%4) s+='=';
    DWORD n=DWORD(s.size());
    string result(n,0);
    check(CryptStringToBinaryA(s.data(),n,CRYPT_STRING_BASE64,bytes(result),&n,nullptr,nullptr),"Invalid filename encoding.");
    result.resize(n);
    return result;
}

void persist() {
    string data=device.dump();
    DATA_BLOB in{DWORD(data.size()),bytes(data)},out{};
    check(CryptProtectData(&in,L"Perch device",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out),"Cannot protect device keys.");
    auto tmp=stateFile; tmp+=L".new";
    ofstream stream(tmp,ios::binary|ios::trunc);
    stream.write((char*)out.pbData,out.cbData);stream.close();LocalFree(out.pbData);
    check(stream && MoveFileExW(tmp.c_str(),stateFile.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH),"Cannot save device keys.");
}
void load() {
    if(!fs::exists(stateFile)) {
        device=Json{{"site",utf8(site)},{"token",randomHex(32)}};
        persist();return;
    }
    ifstream stream(stateFile,ios::binary);
    string data{istreambuf_iterator<char>(stream),{}};
    DATA_BLOB in{DWORD(data.size()),bytes(data)},out{};
    check(!data.empty() && CryptUnprotectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out),"Cannot unlock device keys.");
    device=Json::parse(out.pbData,out.pbData+out.cbData,nullptr,false);
    SecureZeroMemory(out.pbData,out.cbData);LocalFree(out.pbData);
    check(device.is_object() && device.value("site","")==utf8(site) && valid(device.value("token","")),"Wrong inbox or damaged device keys.");
}
struct Http {
    HINTERNET h;
    explicit Http(HINTERNET value):h(value) { check(h,"Inbox unavailable. Check your internet connection."); }
    ~Http(){WinHttpCloseHandle(h);}
};
struct Interrupted : runtime_error { using runtime_error::runtime_error; };
string requestOnce(const wchar_t* verb,const string& route,const string& body,bool raw) {
    Http session(WinHttpOpen(L"Perch/1",secure?WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY:WINHTTP_ACCESS_TYPE_NO_PROXY,nullptr,nullptr,0));
    WinHttpSetTimeouts(session.h,5000,6000,15000,15000);
    Http connection(WinHttpConnect(session.h,host.c_str(),port,0));
    Http req(WinHttpOpenRequest(connection.h,verb,wide("/api/"+route).c_str(),nullptr,nullptr,nullptr,secure?WINHTTP_FLAG_SECURE:0));
    DWORD disable=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_COOKIES;
    check(WinHttpSetOption(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)),"Cannot secure request.");
    wstring headers=L"X-Perch-Token: "+wide(device.at("token"))+L"\r\n";
    if(!body.empty()) headers+=raw?L"Content-Type: application/octet-stream\r\n":L"Content-Type: application/json\r\n";
    if(!WinHttpSendRequest(req.h,headers.c_str(),DWORD(headers.size()),body.empty()?nullptr:bytes(body),DWORD(body.size()),DWORD(body.size()),0) ||
       !WinHttpReceiveResponse(req.h,nullptr)) {
        auto error=GetLastError();
        if(error==ERROR_WINHTTP_TIMEOUT || error==ERROR_WINHTTP_CONNECTION_ERROR || error==ERROR_WINHTTP_CANNOT_CONNECT)
            throw Interrupted("Relay disconnected. Check your connection.");
        throw runtime_error("Cannot reach the inbox. Check your connection.");
    }
    DWORD code{}, size=sizeof(code);
    check(WinHttpQueryHeaders(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&size,nullptr),"Invalid server response.");
    string response;
    for(;;) {
        char buf[16384]; DWORD n{};
        if(!WinHttpReadData(req.h,buf,sizeof(buf),&n)) throw Interrupted("Interrupted download.");
        if(!n) break;
        check(response.size()+n<=chunk+16,"Unexpected response size.");
        response.append(buf,n);
    }
    if(code==502 || code==503 || code==504) throw Interrupted("Relay temporarily unavailable.");
    if(code!=200) {
        auto err=Json::parse(response,nullptr,false);
        throw runtime_error(err.is_object()?err.value("message","Inbox unavailable."):"Inbox unavailable (HTTP "+to_string(code)+").");
    }
    return response;
}
string request(const wchar_t* verb,const string& route,const string& body={},bool raw=false) {
    // Retry only replay-safe transfers, with the original encrypted bytes.
    const bool retry=raw || route=="offer" || route=="finish";
    for(int attempt=0;;++attempt) {
        try { return requestOnce(verb,route,body,raw); }
        catch(const Interrupted&) {
            if(!retry || attempt>=2) throw;
            Sleep(attempt?800:250);
        }
    }
}
Json api(const string& path,const Json& payload=nullptr) {
    auto result=Json::parse(payload.is_null()?request(L"GET",path):request(L"POST",path,payload.dump()),nullptr,false);
    check(result.is_object(),"Unexpected inbox response. Check private access.");
    return result;
}
Status unpack(const Json& value) {
    check(value.at("role")=="pc","Wrong device role.");
    Status st;
    st.state=value.at("state");st.expires=value.at("expires");
    displayedPeer.clear();
    if(st.state=="waiting" && device.contains("invite"))
        st.url=site+L"/#pair="+wide(device.at("invite"))+L"."+wide(device.at("root"));
    if(st.state=="pending" || st.state=="paired") {
        string peer=value.at("peer");
        bool pinned=device.value("peer","")==peer;
        check(pinned || (!device.contains("peer") && st.state=="pending"),"Phone identity changed. Revoke pairing.");
        auto hash=derive(peer,"verify");
        unsigned code=0;
        for(int i=0;i<4;i++) code=code*256+BYTE(hash[i]);
        st.code=to_wstring(1000000+code%1000000).substr(1);
        st.confirmed=pinned && value.value("confirmed",false);
        displayedPeer=peer;
    }
    return st;
}
void report(const Progress& progress,int pct) {
    if(progress && !progress(pct)) throw runtime_error("Transfer cancelled.");
}
string route(const Item& f,int index){return "chunk/"+f.id+"/"+to_string(index);}
} // namespace

void configure(const wstring& origin,const wstring& dir) {
    URL_COMPONENTS u{sizeof(u)};
    u.dwHostNameLength=u.dwUrlPathLength=u.dwUserNameLength=u.dwPasswordLength=u.dwExtraInfoLength=DWORD(-1);
    check(WinHttpCrackUrl(origin.c_str(),0,0,&u) && u.dwHostNameLength && !u.dwUrlPathLength &&
        !u.dwUserNameLength && !u.dwPasswordLength && !u.dwExtraInfoLength,"Use a bare HTTPS origin without a trailing slash.");
    host.assign(u.lpszHostName,u.dwHostNameLength);port=u.nPort;
    secure=u.nScheme==INTERNET_SCHEME_HTTPS;
#ifdef PERCH_LOOPBACK_TEST
    check(secure || host==L"127.0.0.1","Expected loopback test server.");
#else
    check(secure || (origin==accountless::loopback),"Use HTTPS for remote transfers.");
#endif
    site=origin;
    fs::create_directories(dir);
    stateFile=fs::path(dir)/L"device.dat";
    load();
}
string bootstrapHash() { return hex(digest(device.at("token"))); }
Status status() {
    if(!device.value("registered",false)) {
        auto result=api("setup",Json::object());
        device["registered"]=true;persist();
        return unpack(result);
    }
    return unpack(api("status"));
}
Status invite() {
    auto state=api("status").at("state").get<string>();
    check(state=="alone" || state=="waiting","Cancel the current pairing first.");
    device.erase("peer");device["root"]=randomHex(32);device["invite"]=randomHex(32);persist();
    return unpack(api("invite",{{"invite",device.at("invite")}}));
}
Status confirm() {
    check(valid(displayedPeer),"Check both codes again.");
    device["peer"]=displayedPeer;persist();
    return unpack(api("confirm",{{"peer",displayedPeer}}));
}
void revoke() {
    api("revoke",Json::object());
    device.erase("root");device.erase("peer");device.erase("invite");displayedPeer.clear();persist();
}
vector<Item> list() {
    vector<Item> result;
    auto data=api("list");
    for(const auto& rec:data.at("items")) {
        Item f;
        f.id=rec.at("id").get<string>();f.size=rec.at("size");f.expires=rec.at("expires");f.outgoing=rec.at("outgoing");
        auto key=fileKey(f);
        try { f.name=wide(crypt(false,key,0,decode(rec.at("meta")))); }
        catch(const runtime_error&) { f.name=L"Damaged file · request a resend";f.damaged=true; }
        for(auto& ch:f.name)
            if(ch<32 || wcschr(L"\\/:*?\"<>|",ch) || (ch>=0x202a && ch<=0x202e) || (ch>=0x2066 && ch<=0x2069)) ch=L'_';
        result.push_back(f);
    }
    return result;
}
void remove(const string& id) { check(valid(id,32),"Invalid file.");api("remove",{{"id",id}}); }
void send(const wstring& path,const Progress& progress) {
    fs::path p(path);
    ifstream input(p,ios::binary|ios::ate);
    check(input.good(),"Cannot open file. Check its location.");
    Item f{randomHex(16),p.filename().wstring(),input.tellg(),0,true};
    check(f.size>=0 && f.size<=limit,"Choose a file of 250 MiB or less.");
    input.seekg(0);
    auto key=fileKey(f);
    report(progress,0);
    api("offer",{{"id",f.id},{"size",f.size},{"meta",encode(crypt(true,key,0,utf8(f.name)))}});
    try {
        int count=max(1,int((f.size+chunk-1)/chunk));
        for(int i=0;i<count;i++) {
            string data(min(chunk,size_t(f.size)-i*chunk),0);
            check(bool(input.read(data.data(),data.size())),"The file changed during upload.");
            request(L"PUT",route(f,i),crypt(true,key,i+1,data),true);
            report(progress,99*(i+1)/count);
        }
        check(input.peek()==EOF,"The file changed during upload.");
    } catch(...) { try{tx::remove(f.id);}catch(...){} throw; }
    // A lost finish response can mean the file is already waiting for pickup.
    // Only pre-publication failures may automatically remove a reservation.
    try { api("finish",{{"id",f.id}}); }
    catch(const Interrupted&) { throw runtime_error("Upload unconfirmed. Check Sent before retrying."); }
    if(progress) progress(100);
}
wstring receive(const string& id,const wstring& folder,const Progress& progress) {
    auto files=tx::list();
    auto it=find_if(files.begin(),files.end(),[&](const Item& f){return !f.outgoing && f.id==id;});
    check(it!=files.end(),"File expired or removed.");
    check(!it->damaged,"Damaged file details. Ask the sender to resend.");
    auto& f=*it; auto key=fileKey(f);
    fs::create_directories(folder);
    auto tmp=fs::path(folder)/(randomHex(16)+".part");
    HANDLE out=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    check(out!=INVALID_HANDLE_VALUE,"Cannot write to Downloads.");
    try {
        report(progress,0);
        int count=max(1,int((f.size+chunk-1)/chunk));
        for(int i=0;i<count;i++) {
            auto data=request(L"GET",route(f,i),{},true);
            check(data.size()==16+min(chunk,size_t(f.size)-i*chunk),"Incomplete download.");
            auto clear=crypt(false,key,i+1,data);
            DWORD n=0;
            check(WriteFile(out,clear.data(),DWORD(clear.size()),&n,nullptr) && n==clear.size(),"Write failed. Check disk space.");
            report(progress,99*(i+1)/count);
        }
        check(FlushFileBuffers(out),"Cannot flush file. Check disk space.");
        CloseHandle(out);out=INVALID_HANDLE_VALUE;
        // Only allow a short extension, never use a sender-supplied path.
        auto ext=fs::path(f.name).extension().wstring();
        if(ext.size()>12 || ext.find_first_not_of(L".0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")!=wstring::npos) ext.clear();
        auto dest=fs::path(folder)/(L"Perch-"+wide(randomHex(8))+ext);
        check(MoveFileExW(tmp.c_str(),dest.c_str(),MOVEFILE_WRITE_THROUGH),"Cannot save verified file.");
        if(progress) progress(100);
        return dest.wstring();
    } catch(...) {
        if(out!=INVALID_HANDLE_VALUE) CloseHandle(out);
        DeleteFileW(tmp.c_str());throw;
    }
}
} // namespace tx
