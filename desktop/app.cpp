#include "perch.h"
#include "art.h"
#include "accountless.h"
#include "note.h"
#include "shelf.h"
#include "../clients/transfer.h"
#include "../vendor/qr/qrcodegen.hpp"
#include <windowsx.h>
#include <shlobj.h>
#include <shellapi.h>
#include <atomic>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cmath>
#include <optional>
#include <map>
#include <memory>

namespace perch {
namespace {
using namespace Gdiplus;
using namespace std;
namespace fs=std::filesystem;
constexpr UINT TICK=1000, SAVE=1001, POLL=1002, SAVED=WM_APP+801, COMPLETE=WM_APP+802, UPDATE=WM_APP+803;
enum Page { Home, Transfer, Focus, Notes, Files };
Page page=Home;
constexpr const wchar_t* names[]={L"Home",L"Transfer",L"Focus",L"Notes",L"Files"};
constexpr art::Symbol icons[]={art::House,art::Swap,art::ClockFace,art::Paper,art::Folder};
using art::white;using art::mint;using art::gray;using art::button;
int hoverIndex=-1;
HWND editor{},goal{};
HFONT font{};
HBRUSH background{};
bool testing{},dirty{},settled{},loadFailed{};
wstring noteStatus, shelfStatus;
int keyboard=-1;
struct Hit { Rect bounds; wstring label; function<void()> click; };
vector<Hit> hits;
// Font construction resolves the family through GDI+ and can stall a frame.
// These logical-pixel fonts follow the graphics transform on DPI changes.
map<int,unique_ptr<Font>> fonts;
struct Clock {
    ULONGLONG deadline{},left{},duration{};
    bool paused{},rest{},finished{};
    bool active() const { return left!=0; }
    void update() {
        if(!active() || paused) return;
        auto now=GetTickCount64();
        left=now<deadline ? deadline-now : 0;
        if(!left) {
            KillTimer(window,TICK);finished=true;
            alert(rest?L"Break complete":L"Focus complete",rest?L"Ready when you are.":L"Take a five-minute break.");
        }
    }
    void start(bool isBreak) {
        rest=isBreak;paused=finished=false;
        duration=left=(rest?5:25)*60000ULL;
        deadline=GetTickCount64()+left;
        SetTimer(window,TICK,1000,nullptr);
        collapsePanel();
    }
    void pause() {
        update();
        if(!active()) return;
        paused=!paused;
        if(paused) KillTimer(window,TICK);
        else {deadline=GetTickCount64()+left;SetTimer(window,TICK,1000,nullptr);}
        refresh();
    }
    wstring text() const {
        auto seconds=(left+999)/1000;
        return to_wstring(100+seconds/60).substr(1)+L":"+to_wstring(100+seconds%60).substr(1);
    }
} focus;

wstring value(HWND h) {
    wstring s(GetWindowTextLengthW(h)+1,0);
    s.resize(GetWindowTextW(h,s.data(),int(s.size())));
    return s;
}
void flush() {
    KillTimer(window,SAVE);
    if(!dirty || testing || loadFailed) return;
    dirty=false;
    note::save(value(editor),window,SAVED);
}
void place() {
    bool notes=expanded && settled && page==Notes;
    bool goalVisible=expanded && settled && page==Focus && !focus.active() && !focus.finished;
    for(auto h:{editor,goal}) {
        bool show=h==editor?notes:goalVisible;
        if(!show) { ShowWindow(h,SW_HIDE);continue; }
        auto px=[](int v){return int(round(v*scale));};
        SetWindowPos(h,HWND_TOP,px(h==editor?46:203),px(h==editor?90:96),px(h==editor?448:280),px(h==editor?94:24),SWP_NOACTIVATE|SWP_SHOWWINDOW);
        if(!testing && GetForegroundWindow()==window && keyboard<0) SetFocus(h);
    }
}

enum class Action { Check, Invite, Approve, Revoke, Send, Receive, Remove };
struct Reply {
    tx::Status status;
    vector<tx::Item> items;
    wstring message, error, saved;
    size_t completed{};
} reply;
tx::Status phone;
vector<tx::Item> items;
wstring message, failure, saved;
shelf::Paths selected;
atomic_size_t sendingIndex{};
string savedId;
bool working{},transferring{},upload{},sent{},confirmRevoke{};
int row{};
atomic_bool cancelled{};
atomic_int progress{};
thread worker;
ULONGLONG pollUntil{};
optional<qrcodegen::QrCode> qr;

wstring errorText(const char* text) {
    int n=MultiByteToWideChar(CP_UTF8,0,text,-1,nullptr,0);
    if(n<2) return L"Inbox unavailable.";
    wstring s(n,0); MultiByteToWideChar(CP_UTF8,0,text,-1,s.data(),n);
    s.resize(n-1);return s;
}
void schedule() {
    KillTimer(window,POLL);
    if(!expanded || page!=Transfer || working || !failure.empty() || (!selected.empty() && phone.state=="paired") || confirmRevoke) return;
    if(phone.state=="waiting" || phone.state=="pending") SetTimer(window,POLL,3000,nullptr);
    else if(phone.state=="paired" && GetTickCount64()<pollUntil) SetTimer(window,POLL,15000,nullptr);
}
void run(Action action,string id={}) {
    if(working || testing) return;
    KillTimer(window,POLL);
    auto paths=selected;
    working=true;upload=action==Action::Send;transferring=upload||action==Action::Receive;
    if(action==Action::Receive) savedId=id;
    if(action!=Action::Check) {message.clear();saved.clear();}
    cancelled=false;progress=0;sendingIndex=0;failure.clear();reply={};
    worker=thread([action,id,paths=std::move(paths)] {
        try {
            auto site=accountless::origin();
            tx::configure(site,accountless::profile(site).wstring());
            auto report=[](int p) {
                progress=p; PostMessageW(window,UPDATE,0,0);return !cancelled;
            };
            switch(action) {
                case Action::Invite: reply.status=tx::invite();break;
                case Action::Approve: reply.status=tx::confirm();break;
                case Action::Revoke: tx::revoke();reply.message=L"Phone unpaired.";break;
                case Action::Send: {
                    for(const auto& path:paths) {
                        if(cancelled) throw runtime_error("Transfer cancelled.");
                        sendingIndex=reply.completed;
                        tx::send(path,report);
                        ++reply.completed;
                    }
                    reply.message=paths.size()>1?to_wstring(paths.size())+L" files ready for pickup.":L"Ready for pickup on your phone.";
                    break;
                }
                case Action::Receive: {
                    PWSTR dir{};
                    if(FAILED(SHGetKnownFolderPath(FOLDERID_Downloads,0,nullptr,&dir))) throw runtime_error("Downloads folder unavailable.");
                    auto folder=fs::path(dir)/L"Perch";CoTaskMemFree(dir);
                    reply.saved=tx::receive(id,folder.wstring(),report);
                    reply.message=L"Verified and saved in Downloads\\Perch.";break;
                }
                case Action::Remove: tx::remove(id);reply.message=L"Removed from inbox.";break;
                case Action::Check: break;
            }
            if(reply.status.state.empty()) reply.status=tx::status();
            if(reply.status.state=="paired") reply.items=tx::list();
        } catch(const exception& e) { reply.error=errorText(e.what()); }
        PostMessageW(window,COMPLETE,0,0);
    });
    refresh();
}
void complete() {
    if(!worker.joinable()) return;
    worker.join();
    working=false;
    if(transferring) {
        if(upload) {
            selected.erase(selected.begin(),selected.begin()+min(reply.completed,selected.size()));
            if(reply.completed && !selected.empty()) reply.message=to_wstring(reply.completed)+L" sent · "+to_wstring(selected.size())+L" remaining";
            if(selected.empty()) {sent=true;row=0;}
        }
        if(!expanded || page!=Transfer) alert(L"Perch Transfer",reply.message.empty()?reply.error:reply.message);
    }
    transferring=false;
    if(!reply.saved.empty()) saved=reply.saved;
    if(!reply.message.empty()) message=reply.message;
    failure=reply.error;
    if(!reply.status.state.empty()) {
        if(phone.url!=reply.status.url) {
            qr.reset();
            if(!reply.status.url.empty()) {
                string url(reply.status.url.begin(),reply.status.url.end());
                qr=qrcodegen::QrCode::encodeText(url.c_str(),qrcodegen::QrCode::Ecc::LOW);
            }
        }
        phone=std::move(reply.status);
        items=std::move(reply.items);
        if(phone.state!="paired") {saved.clear();confirmRevoke=false;}
    }
    schedule();refresh();
}
void navigate(Page next) {
    if(page==Notes) flush();
    hoverIndex=keyboard=-1;page=next;
    if(!expanded) {openPanel();return;}
    if(page==Transfer) {
        pollUntil=GetTickCount64()+120000;
        if(!working) run(Action::Check);
    } else KillTimer(window,POLL);
    place(); refresh();
}
void stage(const shelf::Paths& paths) {
    shelfStatus.clear();
    for(const auto& path:paths) if(!shelf::add(path)) shelfStatus=L"Some skipped · duplicate or full";
}
void choose(bool send) {
    hold(true);auto paths=shelf::pick(window);hold(false);
    if(paths.empty()) return;
    if(send) {selected=std::move(paths);failure.clear();schedule();}
    else stage(paths);
    refresh();
}
void dropped(shelf::Paths paths) {
    if(expanded && page==Transfer && !working && !confirmRevoke && phone.state=="paired") {
        for(auto& path:paths) if(find(selected.begin(),selected.end(),path)==selected.end()) selected.push_back(std::move(path));
        failure.clear();schedule();refresh();return;
    }
    stage(paths);
    navigate(Files);
}


void box(Graphics& g,int x,int y,int w,int h,int r,Color color) {
    art::fill(g,float(x),float(y),float(w),float(h),float(r),color);
}
void divider(Graphics& g,int x,int y,int width) {
    auto state=g.Save();
    g.ResetTransform();g.SetSmoothingMode(SmoothingModeNone);
    SolidBrush brush(art::line);
    g.FillRectangle(&brush,int(round(x*scale)),int(round(y*scale)),int(round(width*scale)),1);
    g.Restore(state);
}
void label(Graphics& g,const wstring& s,int x,int y,int w,int h,int size,Color color=white,bool bold=false,bool centered=false,bool right=false) {
    if(s.empty()) return;
    auto& f=fonts[size*2+int(bold)];
    if(!f) {
        f=make_unique<Font>(bold?L"Segoe UI Semibold":L"Segoe UI",REAL(size),FontStyleRegular,UnitPixel);
        if(f->GetLastStatus()!=Ok) f=make_unique<Font>(L"Segoe UI",REAL(size),bold?FontStyleBold:FontStyleRegular,UnitPixel);
    }
    StringFormat fmt(StringFormat::GenericTypographic());
    fmt.SetFormatFlags(StringFormatFlagsNoWrap|StringFormatFlagsLineLimit);
    fmt.SetAlignment(right?StringAlignmentFar:centered?StringAlignmentCenter:StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentCenter);
    fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    SolidBrush brush(color);
    g.DrawString(s.c_str(),int(s.size()),f.get(),RectF(REAL(x),REAL(y),REAL(w),REAL(h)),&fmt,&brush);
}
bool hot() {return int(hits.size())==hoverIndex;}
void hit(int x,int y,int w,int h,wstring text,function<void()> fn) {
    hits.push_back({Rect(x,y,w,h),std::move(text),std::move(fn)});
}
void btn(Graphics& g,int x,int y,int w,int h,const wstring& name,function<void()> action,bool primary=false) {
    box(g,x,y,w,h,h/2,primary?(hot()?mint:white):(hot()?Color(50,50,54):button));
    label(g,name,x+4,y-1,w-8,h,14,primary?art::ink:white,true,true);
    hit(x,y,w,h,name,std::move(action));
}
void tool(Graphics& g,art::Symbol id,int x,int y,int size,const wstring& name,function<void()> action,bool active=false) {
    if(hot()||active) box(g,x-15,y-15,30,30,15,button);
    art::icon(g,id,float(x),float(y),float(size),active?mint:hot()?white:gray);
    hit(x-16,y-16,32,32,name,std::move(action));
}
void ring(Graphics& g,int x,int y,int size) {
    art::Stroke base(Color(53,54,57),size>30?4.f:2.f),arc(mint,size>30?4.f:2.f);
    g.DrawEllipse(&base,x,y,size,size);
    auto fraction=focus.duration?float(focus.left)/focus.duration:1.f;
    if(fraction>=1) g.DrawEllipse(&arc,x,y,size,size);
    else if(fraction>0) g.DrawArc(&arc,x,y,size,size,-90.f,360.f*fraction);
}
void compact(Graphics& g,bool strip) {
    if(strip) {if(focus.active() || transferring) box(g,0,0,96,4,2,mint);return;}
    if(transferring) {
        auto state=g.Save();
        if(!upload){g.TranslateTransform(56,30);g.RotateTransform(180);}
        art::icon(g,art::Send,28,15,18,mint);g.Restore(state);
        label(g,to_wstring(progress.load())+L"%",46,0,76,29,16,white,true,true);
        hit(0,0,144,30,L"Transfer progress",[]{navigate(Transfer);});
    } else if(focus.active()) {
        ring(g,14,7,16);
        label(g,focus.text(),34,0,69,29,16,white,true,true);
        art::icon(g,focus.paused?art::Play:art::Pause,120,15,15,white);
        hit(100,0,44,30,focus.paused?L"Resume":L"Pause",[]{focus.pause();});
        hit(0,0,100,30,L"Show focus session",[]{navigate(Focus);});
    } else {
        art::fill(g,31,10.5f,34,3,1.5f,hot()?white:Color(145,146,151));
        hit(0,0,96,24,L"Open Perch",[]{navigate(Home);});
    }
}
void home(Graphics& g) {
    int i=0;
    for(auto p:{Transfer,Focus,Files}) {
        int cx=106+164*i++;
        if(hot()) box(g,cx-76,54,152,144,17,art::hover);
        if(p==Focus && focus.active()) {
            ring(g,cx-23,71,46);
            art::icon(g,focus.paused?art::Play:art::Pause,float(cx),94,17,white);
        } else art::illustration(g,icons[p],float(cx),94);
        wstring title=p==Focus && focus.active()?focus.text():names[p];
        wstring sub;
        if(p==Focus) sub=focus.active()?(focus.paused?L"Paused":L"Focusing"):focus.finished?L"Session complete":L"25 minutes";
        if(p==Transfer) {
            auto incoming=count_if(items.begin(),items.end(),[](const auto& f){return !f.outgoing;});
            sub=transferring?to_wstring(progress.load())+L"% complete":incoming?to_wstring(incoming)+L" in inbox":L"Phone inbox";
        }
        if(p==Files) sub=shelf::paths().empty()?L"Empty shelf":to_wstring(shelf::paths().size())+L" of 5 staged";
        label(g,title,cx-77,128,154,28,19,white,true,true);
        label(g,sub,cx-77,158,154,22,14,gray,false,true);
        hit(cx-76,54,152,144,names[p],[p]{navigate(p);});
    }
    for(auto x:{188,352}) art::fill(g,float(x),80,1.f/scale,90,0,art::line);
}
void focusPage(Graphics& g) {
    if(!focus.active() && !focus.finished) {
        ring(g,51,73,103);
        label(g,L"25:00",46,101,114,43,30,white,true,true);
        label(g,L"Session goal",191,58,292,24,14,gray,true);
        box(g,190,87,307,40,11,art::panel);
        art::outline(g,190,87,307,40,11,GetFocus()==goal?Color(98,143,128):art::line);
        label(g,L"Then a 5 min break",191,145,148,40,14,gray);
        btn(g,345,145,152,39,L"Start focus",[]{focus.start(false);},true);
    } else {
        auto title=focus.rest?L"Break":value(goal);
        label(g,focus.finished?(focus.rest?L"Break complete":L"Focus complete"):title.empty()?L"Focusing":title,42,57,455,32,18,white,true);
        ring(g,52,107,66);
        art::icon(g,focus.finished?art::Check:focus.paused?art::Play:art::ClockFace,85,140,26,white);
        label(g,focus.text(),141,97,204,80,49,white,true);
        if(!focus.finished) btn(g,350,94,146,39,focus.paused?L"Resume":L"Pause",[]{focus.pause();},true);
        else if(!focus.rest) btn(g,350,94,146,39,L"5 min break",[]{focus.start(true);},true);
        btn(g,350,141,146,39,focus.finished?L"Done":L"Reset",[]{
            KillTimer(window,TICK);focus={};place();refresh();
        });
    }
}
void filesPage(Graphics& g) {
    auto& paths=shelf::paths();
    if(paths.empty()) {
        art::illustration(g,art::Folder,100,123,1.2f);
        label(g,L"Drop files here",177,64,319,32,22,white,true);
        label(g,L"Stage up to five files. Drag out to copy.",177,99,330,25,15,gray);
        btn(g,177,141,129,37,L"Add file",[]{choose(false);},true);
        return;
    }
    label(g,shelfStatus.empty()?to_wstring(paths.size())+L" of 5 staged":shelfStatus,38,46,240,30,14,gray,true);
    if(paths.size()>1) btn(g,282,45,112,30,L"Send all",[]{if(!working){selected=shelf::paths();navigate(Transfer);}},true);
    if(paths.size()<5)btn(g,406,45,95,30,L"Add file",[]{choose(false);});
    for(size_t i=0;i<paths.size();i++) {
        int y=78+25*int(i);
        auto path=paths[i];
        auto name=fs::path(path).filename().wstring();
        bool missing=GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES;
        if(hot()) box(g,30,y,341,25,7,art::hover);
        art::icon(g,art::File,47,float(y+12),16,gray);
        label(g,missing?L"Missing · "+name:name,65,y,303,24,14,missing?Color(253,153,139):white);
        hit(30,y,341,25,path,[i]{hold(true);shelf::drag(i);hold(false);});
        label(g,L"Send",386,y,66,24,14,hot()?white:mint,true,true);
        hit(386,y,66,24,L"Send to phone",[path]{if(!working){selected={path};navigate(Transfer);}});
        art::icon(g,art::Remove,486,float(y+12),16,hot()?white:gray);
        hit(468,y,36,24,L"Forget file",[i]{shelf::remove(i);shelfStatus.clear();refresh();});
    }
}

void transferPage(Graphics& g) {
    if(transferring) {
        auto index=sendingIndex.load();
        auto title=upload && selected.size()>1 ? L"Sending "+to_wstring(index+1)+L" of "+to_wstring(selected.size()) : wstring(upload?L"Sending to phone":L"Saving to laptop");
        label(g,title,39,61,337,34,21,white,true);
        label(g,to_wstring(progress.load())+L"%",382,61,115,34,21,mint,true,false,true);
        label(g,upload && index<selected.size()?fs::path(selected[index]).filename().wstring():L"Verifying download",39,96,458,24,15,gray);
        box(g,39,130,458,6,3,button);box(g,39,130,458*progress/100,6,3,mint);
        label(g,cancelled?L"Cancelling…":L"Encrypted transfer",39,151,303,36,14,gray);
        btn(g,390,151,107,36,L"Cancel",[]{cancelled=true;refresh();});return;
    }
    if(!failure.empty()) {
        label(g,message.empty()?L"Transfer unavailable":message,38,58,460,30,19,white,true);
        label(g,failure,38,92,465,32,15,gray);
        hit(38,92,465,32,failure,[]{});
        if(phone.state=="paired" || phone.state=="pending")
            btn(g,40,149,146,39,L"Unpair…",[]{failure.clear();confirmRevoke=true;refresh();});
        btn(g,341,149,155,39,L"Retry",[]{run(Action::Check);},true);return;
    }
    if(confirmRevoke) {
        label(g,L"Unpair this phone?",40,61,450,35,21,white,true);
        label(g,L"This removes all pending files for both devices.",40,98,468,30,16,gray);
        btn(g,40,145,218,42,L"Keep paired",[]{confirmRevoke=false;schedule();refresh();});
        btn(g,270,145,226,42,L"Unpair and clear",[]{if(!working){confirmRevoke=false;selected.clear();run(Action::Revoke);}},true);return;
    }
    if(phone.state.empty() || (working && phone.state=="alone")) {
        label(g,L"Connecting to your inbox…",30,91,480,65,18,white,true,true);return;
    }
    if(phone.state=="alone" || (phone.state=="waiting" && !qr)) {
        art::illustration(g,art::Swap,97,122,1.2f);
        label(g,L"Pair your phone",177,62,325,35,22,white,true);
        label(g,L"Scan once. Compare both codes.",177,99,330,24,15,gray);
        btn(g,177,141,166,38,L"Create invitation",[]{run(Action::Invite);},true);return;
    }
    if(phone.state=="waiting") {
        auto now=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        auto secs=max(0LL,(phone.expires-now+999)/1000);
        int n=qr->getSize(),px=max(1,int(150*scale)/(n+8)),size=(n+8)*px;
        int x=int(115*scale)-size/2,y=int(126*scale)-size/2;
        auto state=g.Save();g.ResetTransform();g.SetSmoothingMode(SmoothingModeNone);
        SolidBrush paper(Color(255,255,255)),ink(Color(0,0,0));
        g.FillRectangle(&paper,x,y,size,size);
        for(int r=0;r<n;r++) for(int c=0;c<n;c++) if(qr->getModule(c,r))
            g.FillRectangle(&ink,x+(4+c)*px,y+(4+r)*px,px,px);
        g.Restore(state);
        label(g,L"Pair your phone",208,59,295,33,21,white,true);
        label(g,L"Scan with your phone camera",208,94,295,25,15,gray);
        label(g,L"Expires in "+to_wstring(secs)+L" seconds",208,121,297,26,15,mint);
        btn(g,211,155,138,35,L"Cancel",[]{run(Action::Revoke);});return;
    }
    if(phone.state=="pending") {
        label(g,phone.confirmed?L"Waiting for your phone":L"Check the code on both devices",36,53,470,30,17,white,true,true);
        label(g,phone.code,36,82,470,56,36,mint,true,true);
        btn(g,43,146,217,41,L"Reject",[]{run(Action::Revoke);});
        if(!phone.confirmed) btn(g,273,146,220,41,L"Codes match",[]{run(Action::Approve);},true);
        return;
    }
    if(!selected.empty()) {
        auto count=selected.size();
        label(g,count>1?L"Send "+to_wstring(count)+L" files to phone?":L"Send to phone?",38,55,456,36,20,white,true);
        auto summary=fs::path(selected.front()).filename().wstring();
        if(count>1) summary+=L"  ·  "+fs::path(selected[1]).filename().wstring();
        if(count>2) summary+=L"  +"+to_wstring(count-2);
        label(g,summary,38,93,459,31,17,gray);
        btn(g,41,145,219,43,L"Cancel",[]{selected.clear();schedule();refresh();});
        btn(g,273,145,220,43,L"Send",[]{run(Action::Send);},true);return;
    }
    vector<tx::Item> visible;
    for(auto& f:items) if(f.outgoing==sent) visible.push_back(f);
    box(g,37,55,171,34,17,art::panel);
    for(int i=0;i<2;i++) {
        int x=39+84*i;
        if(sent==bool(i) || hot()) box(g,x,57,83,30,15,sent==bool(i)?button:art::hover);
        label(g,i?L"Sent":L"Inbox",x,56,83,30,14,sent==bool(i)?white:gray,true,true);
        hit(x,55,83,34,i?L"Sent":L"Inbox",[i]{sent=bool(i);row=0;refresh();});
    }
    tool(g,art::Refresh,328,72,18,L"Refresh",[]{pollUntil=GetTickCount64()+120000;run(Action::Check);});
    btn(g,357,54,144,36,L"Send to phone",[]{if(!working)choose(true);},true);
    if(visible.empty()) {
        label(g,sent?L"No files waiting for pickup":L"Your inbox is empty",38,100,462,33,17,white,true,true);
        label(g,L"Drop files here · 250 MiB each · 24 h pickup",38,132,462,25,14,gray,false,true);
    } else {
        row=clamp(row,0,int(visible.size())-1);
        auto f=visible[row];
        auto now=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        auto hours=max(0LL,(f.expires-now+3599999)/3600000);
        art::icon(g,art::File,49,115,24,gray);
        label(g,f.name,72,91,282,27,16,white,true);
        auto size=f.size>=1048576?to_wstring((f.size+1048575)/1048576)+L" MiB":to_wstring((f.size+1023)/1024)+L" KiB";
        label(g,size+L"  ·  "+to_wstring(hours)+L" h left",72,116,280,22,14,gray);
        if(visible.size()>1) {
            btn(g,365,96,36,32,L"‹",[]{row=max(0,row-1);refresh();});
            label(g,to_wstring(row+1)+L"/"+to_wstring(visible.size()),401,96,62,32,13,gray,false,true);
            btn(g,464,96,36,32,L"›",[]{row++;refresh();});
        }
        bool received=!saved.empty() && f.id==savedId;
        btn(g,36,142,173,33,sent?L"Withdraw":received?L"Remove":L"Decline",[id=f.id]{run(Action::Remove,id);});
        if(!sent && !f.damaged) {
            if(received) btn(g,218,142,188,33,L"Show in folder",[]{
                auto args=L"/select,\""+saved+L"\"";
                ShellExecuteW(window,L"open",L"explorer.exe",args.c_str(),nullptr,SW_SHOWNORMAL);
            },true);
            else btn(g,218,142,188,33,L"Save to laptop",[id=f.id]{run(Action::Receive,id);},true);
        }
    }
    art::dot(g,43,190,3,mint);
    label(g,working?L"Refreshing…":message.empty()?L"Phone paired":message,55,178,358,24,13,gray);
    label(g,L"Unpair",417,178,86,24,13,hot()?white:gray,false,true);
    hit(417,178,86,24,L"Unpair phone",[]{if(!working){confirmRevoke=true;schedule();refresh();}});
}
} // namespace

void initApp() {
    testing=GetEnvironmentVariableW(L"PERCH_TEST",nullptr,0)>0;
    background=CreateSolidBrush(RGB(14,14,15));
    auto edit=[](DWORD style) {
        return CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_TABSTOP|ES_LEFT|style,0,0,1,1,window,nullptr,GetModuleHandleW(nullptr),nullptr);
    };
    editor=edit(ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN);
    goal=edit(ES_AUTOHSCROLL);
    SendMessageW(editor,EM_SETLIMITTEXT,16384,0);
    SendMessageW(goal,EM_SETLIMITTEXT,140,0);
    if(!testing) {
        try {SetWindowTextW(editor,note::load().c_str());}
        catch(...) {
            loadFailed=true;noteStatus=L"Could not read note · read-only";
            SendMessageW(editor,EM_SETREADONLY,TRUE,0);
        }
        shelf::init(window,dropped);
    }
}
void closeApp() {
    fonts.clear();
    flush();note::shutdown();
    cancelled=true;
    if(worker.joinable()) worker.join();
    if(!testing) shelf::shutdown();
    DestroyWindow(editor);DestroyWindow(goal);
    if(font) DeleteObject(font);
    DeleteObject(background);
}
bool busy(){return focus.active() || transferring;}
void onOpen(bool quickNote) {
    hoverIndex=keyboard=-1;
    if(quickNote) page=Notes;
    if(page==Transfer) {pollUntil=GetTickCount64()+120000;run(Action::Check);}
}
void onSettled() {
    settled=true;
    static float lastScale{};
    if(lastScale!=scale) {
        lastScale=scale;
        auto old=font;
        font=CreateFontW(-int(round(16*scale)),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        for(auto h:{editor,goal}) SendMessageW(h,WM_SETFONT,WPARAM(font),TRUE);
        if(old) DeleteObject(old);
    }
    place();schedule();
}
void onClose() {
    hoverIndex=-1;settled=false;flush();KillTimer(window,POLL);place();
}

void draw(Graphics& g,bool panel,bool strip) {
    hits.clear();
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    if(!panel) {compact(g,strip);return;}
    art::icon(g,page==Home?art::Mark:icons[page],46,26,23,page==Home?mint:white);
    label(g,page==Home?L"Perch":names[page],67,5,298,39,19,white,true);
    tool(g,art::Pin,419,26,18,pinned?L"Unpin":L"Keep panel open",togglePin,pinned);
    tool(g,art::Settings,457,26,18,L"Settings",showSettings);
    tool(g,art::Down,495,26,20,L"Collapse",collapsePanel);
    switch(page) {
        case Home: home(g);break;
        case Transfer: transferPage(g);break;
        case Focus: focusPage(g);break;
        case Notes:
            box(g,31,55,478,141,15,art::panel);
            art::outline(g,31,55,478,141,15,art::line);
            label(g,L"Quick note",46,62,130,22,14,gray,true);
            label(g,noteStatus,181,62,310,22,13,noteStatus==L"Saved"?mint:gray,false,false,true);
            break;
        case Files: filesPage(g);break;
    }
    divider(g,35,209,470);
    for(int i=0;i<5;i++) {
        int cx=82+i*94;
        bool selected=page==i;
        if(selected || hot()) box(g,cx-26,220,52,36,18,selected?white:button);
        art::icon(g,icons[i],float(cx),238,21,selected?art::ink:hot()?white:Color(186,188,194));
        hit(cx-37,216,74,42,names[i],[i]{navigate(Page(i));});
    }
    if(keyboard>=0 && keyboard<int(hits.size())) {
        auto r=hits[keyboard].bounds;
        art::outline(g,float(r.X),float(r.Y),float(r.Width),float(r.Height),10,mint,1.4f);
    }
}
wstring tip(int x,int y) {
    for(auto& h:hits) if(h.bounds.Contains(x,y)) return h.label;
    return L"";
}
bool appMessage(UINT m,WPARAM w,LPARAM l,LRESULT& result) {
    if(m==WM_CTLCOLOREDIT || (m==WM_CTLCOLORSTATIC && HWND(l)==editor)) {
        SetTextColor(HDC(w),RGB(244,244,245)); SetBkColor(HDC(w),RGB(14,14,15));
        result=LRESULT(background);return true;
    }
    if(m==WM_COMMAND && HWND(l)==editor && HIWORD(w)==EN_CHANGE && !loadFailed) {
        dirty=true;noteStatus=L"Editing";SetTimer(window,SAVE,450,nullptr);refresh();return true;
    }
    if(m==SAVED) {
        if(!dirty) noteStatus=w==0?L"Saved":w==2?L"Over 16 KiB · shorten to save":L"Save failed · check disk";
        if(w && !expanded) alert(L"Note not saved",noteStatus);
        refresh();return true;
    }
    if(m==COMPLETE) {complete();return true;}
    if(m==UPDATE) {refresh();return true;}
    if(m==WM_TIMER && w==SAVE) {flush();return true;}
    if(m==WM_TIMER && w==POLL) {
        KillTimer(window,POLL);
        if(expanded && page==Transfer && !working) run(Action::Check);
        return true;
    }
    if((m==WM_TIMER && w==TICK) || m==WM_POWERBROADCAST) {
        focus.update();refresh();return m==WM_TIMER;
    }
    if(m==WM_MOUSEMOVE || m==WM_MOUSELEAVE) {
        int index=-1;
        if(m==WM_MOUSEMOVE) {
            int x=int(GET_X_LPARAM(l)/scale),y=int(GET_Y_LPARAM(l)/scale);
            for(size_t i=0;i<hits.size();i++) if(hits[i].bounds.Contains(x,y)) {index=int(i);break;}
            if(index>=0) SetCursor(LoadCursorW(nullptr,IDC_HAND));
        }
        if(index!=hoverIndex) {hoverIndex=index;refresh();}
    }
    if(m==WM_COMMAND && HWND(l)==goal && (HIWORD(w)==EN_SETFOCUS || HIWORD(w)==EN_KILLFOCUS)) refresh();
    if(m==WM_LBUTTONDOWN) {
        keyboard=-1;
        int x=int(GET_X_LPARAM(l)/scale),y=int(GET_Y_LPARAM(l)/scale);
        for(auto& h:hits) if(h.bounds.Contains(x,y)) {
            auto fn=h.click;fn();return true;
        }
        return true;
    }
    if(m==WM_KEYDOWN && expanded && !hits.empty()) {
        if(w==VK_TAB) {
            int n=int(hits.size());
            bool back=GetKeyState(VK_SHIFT)<0;
            keyboard=keyboard<0?(back?n-1:0):(keyboard+(back?-1:1)+n)%n;
            SetFocus(window);refresh();return true;
        }
        if((w==VK_RETURN || w==VK_SPACE) && keyboard>=0 && keyboard<int(hits.size())) {
            auto fn=hits[keyboard].click;fn();return true;
        }
    }
    return false;
}
} // namespace perch
