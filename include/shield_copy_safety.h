#ifndef SHIELD_COPY_SAFETY_H
#define SHIELD_COPY_SAFETY_H
#include <string>
namespace shieldcopy {
enum class State { Missing, Regular, Other, Error };
enum class Recovery { Restore, KeepBoth, Clear, Hold };
struct Record { std::string dest, temp, backup; };
inline char lower(char c) { return c>='A'&&c<='Z' ? (char)(c-'A'+'a') : c; }
inline bool equalI(const std::string &a,const std::string &b) {
    if(a.size()!=b.size()) return false;
    for(size_t i=0;i<a.size();i++) if(lower(a[i])!=lower(b[i])) return false;
    return true;
}
inline bool startsI(const std::string &a,const std::string &b) {
    return a.size()>=b.size() && equalI(a.substr(0,b.size()),b);
}
inline bool endsI(const std::string &a,const std::string &b) {
    return a.size()>=b.size() && equalI(a.substr(a.size()-b.size()),b);
}
inline bool safePath(const std::string &p) {
    if(p.size()>0x300 || !startsI(p,"sdmc:/")) return false;
    if(p.size()==6) return true;
    size_t start=6;
    for(size_t i=6;i<=p.size();i++) {
        if(i==p.size() || p[i]=='/') {
            std::string part=p.substr(start,i-start);
            if(part.empty() || part=="." || part==".." || part.back()=='.' || part.back()==' ') return false;
            start=i+1;
        } else {
            const unsigned char c=(unsigned char)p[i];
            if(c<32 || c==127 || c=='\\' || c==':' || c=='*' || c=='?' || c=='"' || c=='<' || c=='>' || c=='|') return false;
        }
    }
    return true;
}
inline bool allowedOutput(const std::string &p) {
    return safePath(p) && endsI(p,".ogg") && !equalI(p,"sdmc:/themes") && !startsI(p,"sdmc:/themes/");
}
inline std::string parent(const std::string &p) {
    const auto at=p.find_last_of('/');
    return at==std::string::npos?std::string():p.substr(0,at+1);
}
inline bool generated(const std::string &p,const std::string &suffix) {
    const auto at=p.find_last_of('/');
    if(at==std::string::npos) return false;
    const auto leaf=p.substr(at+1);
    if(!startsI(leaf,"SHIELD-") || !endsI(leaf,suffix)) return false;
    size_t end=leaf.size()-suffix.size();
    if(end<=7) return false;
    for(size_t i=7;i<end;i++) {
        char c=lower(leaf[i]);
        if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||c=='-')) return false;
    }
    return true;
}
inline bool validRecord(const Record &r) {
    return allowedOutput(r.dest) && safePath(r.temp) && safePath(r.backup)
        && equalI(parent(r.dest),parent(r.temp)) && equalI(parent(r.dest),parent(r.backup))
        && generated(r.temp,".tmp") && generated(r.backup,".bak")
        && !equalI(r.dest,r.temp) && !equalI(r.dest,r.backup) && !equalI(r.temp,r.backup);
}
inline Recovery recovery(State dest,State backup) {
    if(dest==State::Missing && backup==State::Regular) return Recovery::Restore;
    if(dest==State::Regular && backup==State::Regular) return Recovery::KeepBoth;
    if(dest==State::Regular && backup==State::Missing) return Recovery::Clear;
    return Recovery::Hold;
}
enum class Install { Success, BackupKept, JournalKept, Failed, DestinationInvalid, JournalUnavailable, RestoreFailed };
template<class Ops>
Install install(const Record &r,bool overwrite,Ops &fs) {
    if(!validRecord(r) || fs.state(r.temp)!=State::Regular) return Install::DestinationInvalid;
    const auto dest=fs.state(r.dest);
    if(dest==State::Missing)
        return fs.move(r.temp,r.dest)?Install::Success:Install::Failed;
    if(dest!=State::Regular || !overwrite) return Install::DestinationInvalid;
    if(fs.state(r.backup)!=State::Missing || !fs.record(r)) return Install::JournalUnavailable;
    if(!fs.move(r.dest,r.backup)) {
        if(fs.state(r.dest)==State::Regular && fs.state(r.backup)==State::Missing) {
            fs.clear(); return Install::Failed;
        }
        return Install::RestoreFailed;
    }
    if(!fs.move(r.temp,r.dest)) {
        if(fs.state(r.dest)==State::Missing && fs.state(r.backup)==State::Regular && fs.move(r.backup,r.dest)) {
            fs.clear(); return Install::Failed;
        }
        return Install::RestoreFailed;
    }
    if(!fs.erase(r.backup)) return Install::BackupKept;
    return fs.clear()?Install::Success:Install::JournalKept;
}
}
#endif
