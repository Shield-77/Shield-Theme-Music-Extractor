#include "../include/shield_copy_safety.h"
#include <cassert>
#include <iostream>
using namespace shieldcopy;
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
    std::cout<<"copy path guards and 16 recovery state combinations: PASS\n";
}
