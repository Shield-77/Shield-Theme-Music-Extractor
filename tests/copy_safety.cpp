#include "../include/shield_copy_safety.h"
#include <cassert>
#include <iostream>
#include <map>
#include <set>
using namespace shieldcopy;
struct FakeFs {
    std::map<std::string,std::string> files;
    std::set<int> failMoves;
    bool journal=false, failRecord=false, failErase=false, failClear=false;
    int moves=0;
    State state(const std::string &p) { return files.count(p)?State::Regular:State::Missing; }
    bool move(const std::string &a,const std::string &b) {
        if(failMoves.count(++moves) || !files.count(a) || files.count(b)) return false;
        files[b]=files[a]; files.erase(a); return true;
    }
    bool erase(const std::string &p) { return !failErase && files.erase(p)==1; }
    bool record(const Record &) { if(failRecord || journal) return false; journal=true; return true; }
    bool clear() { if(failClear) return false; journal=false; return true; }
};
static void testInstall(const Record &r) {
    auto existing=[&](){FakeFs f;f.files[r.dest]="original";f.files[r.temp]="new";return f;};
    {
        FakeFs f; f.files[r.temp]="new";
        assert(install(r,false,f)==Install::Success && f.files[r.dest]=="new" && !f.journal);
    }
    {
        auto f=existing(); assert(install(r,false,f)==Install::DestinationInvalid && f.files[r.dest]=="original");
    }
    {
        auto f=existing(); assert(install(r,true,f)==Install::Success && f.files[r.dest]=="new" && !f.files.count(r.backup) && !f.journal);
    }
    {
        auto f=existing(); f.failRecord=true; assert(install(r,true,f)==Install::JournalUnavailable && f.files[r.dest]=="original" && f.moves==0);
    }
    {
        auto f=existing(); f.failMoves={1}; assert(install(r,true,f)==Install::Failed && f.files[r.dest]=="original" && !f.journal);
    }
    {
        auto f=existing(); f.failMoves={2}; assert(install(r,true,f)==Install::Failed && f.files[r.dest]=="original" && !f.journal);
    }
    {
        auto f=existing(); f.failMoves={2,3}; assert(install(r,true,f)==Install::RestoreFailed && f.files[r.backup]=="original" && f.journal);
    }
    {
        auto f=existing(); f.failErase=true; assert(install(r,true,f)==Install::BackupKept && f.files[r.dest]=="new" && f.files[r.backup]=="original" && f.journal);
    }
    {
        auto f=existing(); f.failClear=true; assert(install(r,true,f)==Install::JournalKept && f.files[r.dest]=="new" && f.journal);
    }
    {
        auto f=existing(); f.files[r.backup]="other"; assert(install(r,true,f)==Install::JournalUnavailable && f.files[r.backup]=="other" && f.files[r.dest]=="original");
    }
}
int main() {
    assert(allowedOutput("sdmc:/Music/Track.ogg"));
    assert(allowedOutput("sdmc:/track.OGG"));
    assert(!allowedOutput("sdmc:/themes/Theme/BGM.ogg"));
    assert(!allowedOutput("SDMC:/THEMES/Theme/BGM.ogg"));
    assert(!allowedOutput("sdmc:/Music/../themes/BGM.ogg"));
    assert(!allowedOutput("sdmc:/Music//BGM.ogg"));
    assert(!allowedOutput("sdmc:/Music/./BGM.ogg"));
    assert(!allowedOutput("sdmc:/themes /BGM.ogg"));
    assert(!allowedOutput("sdmc:/Music\\..\\themes/BGM.ogg"));
    assert(!allowedOutput("sdmc:/Music/evil.mp3"));
    assert(!allowedOutput("sdmc:/Music/evil\n.ogg"));
    assert(!allowedOutput("sdmc:/"+std::string(800,'x')+".ogg"));
    Record r{"sdmc:/Music/a.ogg","sdmc:/Music/SHIELD-abc-0.tmp","sdmc:/Music/SHIELD-abc-1.bak"};
    assert(validRecord(r));
    testInstall(r);
    auto bad=r; bad.backup="sdmc:/themes/SHIELD-abc-1.bak"; assert(!validRecord(bad));
    bad=r; bad.temp="sdmc:/Music/unrelated.tmp"; assert(!validRecord(bad));
    bad=r; bad.temp="sdmc:/Elsewhere/SHIELD-abc-0.tmp"; assert(!validRecord(bad));
    bad=r; bad.dest="sdmc:/themes/a.ogg"; assert(!validRecord(bad));
    const State states[]={State::Missing,State::Regular,State::Other,State::Error};
    for(State d:states) for(State b:states) {
        Recovery expected=Recovery::Hold;
        if(d==State::Missing && b==State::Regular) expected=Recovery::Restore;
        if(d==State::Regular && b==State::Regular) expected=Recovery::KeepBoth;
        if(d==State::Regular && b==State::Missing) expected=Recovery::Clear;
        assert(recovery(d,b)==expected);
    }
    std::cout<<"copy path guards, 16 recovery states and 10 install/failure scenarios: PASS\n";
}
