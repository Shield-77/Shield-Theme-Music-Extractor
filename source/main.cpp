#include <3ds.h>
#include <citro2d.h>
#include <archive.h>
#include <archive_entry.h>
#include <tremor/ivorbisfile.h>
#include <dirent.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <algorithm>
#include <string>
#include <vector>
#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include "../include/shield_language_choice.h"
#include "../include/shield_copy_safety.h"
#include "../include/shield_ogg_check.h"

static const char *THEMES_DIR = "sdmc:/themes";
static const char *APP_DIR = "sdmc:/3ds/ShieldThemeAudio";

static const char *GUIDE_MARKER = "sdmc:/3ds/ShieldThemeAudio/guide.seen";
static const size_t MAX_TRACKS = 512;
static const size_t MAX_ZIP_ENTRY_BYTES = 1024;
static const unsigned MAX_ZIP_HEADERS = 8192, MAX_SCAN_ENTRIES = 65536;
static const size_t MAX_DEST_DIRS = 128;
static const size_t MAX_SD_PATH_BYTES = 0x300;
static const int MAX_THEME_DEPTH = 8;
static const long MAX_OGG_BYTES = 64L*1024L*1024L;
static const size_t MAX_PREVIEW_RAM_BYTES = 2u*1024u*1024u;
static const size_t AUDIO_SAMPLES = 8192;
static const int AUDIO_BUFFERS = 6;

struct Track {
    std::string title;
    std::string source;
    std::string entry;
    u64 size;
    bool zipped;
};
struct DestDir { std::string name; std::string path; bool hasMp3; };
struct PreviewMemorySource { unsigned char *data; size_t size; size_t offset; };

static std::vector<Track> tracks;
// The SD scan runs on a worker so the loading screen can keep rendering on
// Old 3DS while ZIP archives are inspected.
static std::vector<Track> scanResults;
static Thread scanWorkerThread = nullptr;
static std::atomic<bool> scanFinished{false}, scanCancelled{false};
static std::atomic<u32> scanEntriesVisited{0};
static bool scanTruncated = false;
static bool scanRootMissing = false;
static bool loadingVisible = false;
static bool showGuideAfterScan = false;
static u64 scanStartedAt = 0;
static std::vector<DestDir> destDirs, destScanResults;
static Thread destScanThread=nullptr;
static std::atomic<bool> destScanDone{false}, destScanCancel{false};
static bool destScanBusy=false, destScanFailed=false, destScanTruncated=false;
static std::string destScanPath;
static size_t destFirstVisible=0;
static size_t selected = 0, destSelected = 0, firstVisible = 0;
static bool selectingDestination = false;
static bool choosingFilename = false, confirmOverwrite = false;
enum CopyResultState { COPY_RESULT_NONE, COPY_RESULT_SUCCESS, COPY_RESULT_FAILED, COPY_RESULT_CANCELLED };
static CopyResultState copyResult = COPY_RESULT_NONE;
static std::string copyResultDetail;
static std::string destPath = "sdmc:/";
static std::string pendingOutputPath;
static std::string toast;
static u64 toastUntil = 0;
static C3D_RenderTarget *topTarget = nullptr, *bottomTarget = nullptr;
static C2D_TextBuf textBuf = nullptr;
static C2D_Font uiFont = nullptr;
static bool topTextContext = false;
static bool bottomTextContext = false;
static OggVorbis_File oggFile;
static PreviewMemorySource previewMemorySource = {nullptr,0,0};
static bool oggOpen = false, previewing = false, previewFromTemp = false;
static std::atomic<bool> previewPreparing{false}, previewThreadDone{false};
static Track previewTrack;
static std::string previewTempPath;
static std::atomic<unsigned> previewFailure{0};
// Only the decoder thread accesses buffer offsets; the UI reads published milliseconds.
static std::atomic<u32> previewPositionMs{0}, previewDurationMs{0};
static std::atomic<bool> previewDrained{false};
static std::atomic<bool> previewStopRequested{false}, previewEof{false}, previewDecodeError{false};
static bool audioReady = false, ndspInitialized = false;
static int previewChannels = 2;
static long previewRate = 0;
static ndspWaveBuf audioWaves[AUDIO_BUFFERS];
static s16 *audioMemory[AUDIO_BUFFERS] = {nullptr};
static Thread previewWorkerThread = nullptr;
static bool guideVisible = false;
static int guidePage = 0;
static bool guideSeen = false;
static ShieldLanguageChoice uiLanguage;
static bool languagePromptVisible = false;
static bool languagePromptAfterScan = false;
static bool running = true;
static Thread copyWorkerThread = nullptr;
static std::atomic<bool> copyCancelled{false}, copyFinished{false};
static std::atomic<unsigned> copyPercent{0}, copyPhase{0}; // 0 copy, 1 container/CRC check, 2 decode check, 3 install
static bool copyBusy = false, copyAllowOverwrite = false;
static CopyResultState workerResult = COPY_RESULT_NONE;
static std::string workerDetail;
static Track copyTrack;
static std::string copyOutput;
static std::string recoveryNotice, recoveryPath;
static const char *COPY_JOURNAL="sdmc:/3ds/ShieldThemeAudio/copy.pending";

#define RGBA(r,g,b) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16) | 0xff000000u)
static const u32 C_BG=RGBA(5,13,25), C_PANEL=RGBA(10,24,42), C_PANEL2=RGBA(16,39,62);
static const u32 C_EDGE=RGBA(39,67,93), C_CYAN=RGBA(47,211,242), C_WHITE=RGBA(246,249,255);
static const u32 C_MUTED=RGBA(165,184,205), C_GREEN=RGBA(91,224,171), C_GOLD=RGBA(255,199,91);
static const u32 C_RED=RGBA(245,91,111);

static void setToast(const char *s, u64 ms=2600) { toast=s?s:""; toastUntil=osGetTime()+ms; }
static std::string joinPath(const std::string &a, const std::string &b) {
    if(a.empty() || a=="sdmc:/") return a+b;
    return a+"/"+b;
}
static bool isDir(const std::string &path) { struct stat st; return stat(path.c_str(),&st)==0 && S_ISDIR(st.st_mode); }
static bool endsWithI(const std::string &s,const char *suffix) {
    size_t n=strlen(suffix); return s.size()>=n && strcasecmp(s.c_str()+s.size()-n,suffix)==0;
}
static std::string leafName(const std::string &path) {
    size_t p=path.find_last_of('/'); return p==std::string::npos?path:path.substr(p+1);
}
static std::string themeTitle(std::string name) {
    if(endsWithI(name,".zip")) name.resize(name.size()-4);
    for(char &c:name) if(c=='_' || c=='-') c=' ';
    while(!name.empty() && (name.back()=='.' || name.back()==' ')) name.pop_back();
    if(name.empty()) name="Theme sans nom";
    return name;
}
static std::string fitText(const std::string &s,size_t maxCodepoints) {
    size_t i=0, count=0;
    while(i<s.size() && count<maxCodepoints) {
        unsigned char c=(unsigned char)s[i]; size_t n=(c<0x80)?1:((c&0xE0)==0xC0?2:((c&0xF0)==0xE0?3:((c&0xF8)==0xF0?4:1)));
        if(i+n>s.size()) n=1;
        i+=n; count++;
    }
    if(i>=s.size()) return s;
    return s.substr(0,i)+"...";
}
static std::string translateUiText(const std::string &s) {
    if (uiLanguage.french) return s;
    struct Entry { const char *fr; const char *en; };
    static const Entry entries[] = {
        {"FICHIER DÉJÀ EXISTANT","FILE ALREADY EXISTS"},
        {"A : écraser le fichier","A: replace file"}, {"B : annuler et revenir","B: cancel and go back"},
        {"NOM DU FICHIER","FILE NAME"}, {"A : nom du thème.ogg","A: theme name.ogg"},
        {"X : conserver BGM.ogg","X: keep BGM.ogg"}, {"B : retour au dossier","B: back to folder"},
        {"CHOISIR LE DOSSIER","CHOOSE FOLDER"}, {"Les dossiers contenant des MP3","Folders containing MP3 files"},
        {"apparaissent en premier.","are listed first."}, {"A : ouvrir","A: open"}, {"X : choisir ce dossier","X: choose this folder"},
        {"DEPUIS :","FROM:"}, {"Format :","Format:"}, {"Dossier","Folder"},
        {"Taille :","Size:"}, {"État :","Status:"}, {"En lecture","Playing"}, {"Prête à copier","Ready to copy"},
        {"Y : ARRÊTER L'ÉCOUTE","Y: STOP PREVIEW"}, {"Y : ÉCOUTER AVANT DE COPIER","Y: PREVIEW BEFORE COPYING"},
        {"AUCUN BGM.OGG","NO BGM.OGG FOUND"}, {"Place les thèmes Anemone dans","Put themes in"},
        {"SD:/themes puis appuie sur X.","SD:/themes, then press X."}, {"ZIP et dossiers sont pris en charge.","ZIP files and folders are supported."},
        {"MUSIQUES TROUVÉES","MUSIC FOUND"}, {"COPIER","COPY"}, {"DOSSIER","FOLDER"},
        {"A : Choisir     Y : Écouter     B : Retour","A: Select   Y: Preview   B: Back"},
        {"DOSSIERS DE DESTINATION","DESTINATION FOLDERS"}, {"A : ouvrir   X : choisir   B : retour","A: Open   X: Choose   B: Back"},
        {"CONFIRMATION","CONFIRM"}, {"Le fichier existe déjà.","This file already exists."},
        {"A  Écraser","A  Replace"}, {"B  Annuler","B  Cancel"}, {"NOM DE LA COPIE","COPY NAME"},
        {"A  Nom du thème.ogg","A  Theme name.ogg"}, {"X  BGM.ogg","X  BGM.ogg"},
        {"B  Retour au choix du dossier","B  Back to folder selection"}, {"FICHIER :","FILE:"},
        {"DOSSIER :","FOLDER:"}, {"AUDIO COPIÉ","AUDIO COPIED"}, {"AUCUNE COPIE","NOT COPIED"},
        {"Destination :","Destination:"}, {"Le résultat reste affiché jusqu'à validation.","This result stays until you confirm."},
        {"A ou B : retour à la liste","A or B: return to list"}, {"GUIDE RAPIDE","QUICK GUIDE"},
        {"COMMANDES","CONTROLS"}, {"A  Valider / continuer / copier","A  Confirm / continue / copy"},
        {"B  Retour / annuler","B  Back / cancel"}, {"X  Choisir le dossier sélectionné","X  Choose selected folder"},
        {"SELECT au démarrage : revoir le guide","Hold SELECT at startup to replay the guide"},
        {"A  OK / suivant       B  retour","A  OK / next       B  back"},
        {"PRÉPARATION DE LA BIBLIOTHÈQUE","PREPARING MUSIC LIBRARY"},
        {"Recherche des BGM.ogg sur la carte SD","Searching for BGM.ogg on SD card"},
        {"Les archives ZIP sont vérifiées sans extraction.","ZIP archives are checked without extraction."},
        {"CHARGEMENT","LOADING"}, {"Analyse de SD:/themes et de ses dossiers","Scanning SD:/themes and its folders"},
        {"La liste s'affichera dès que l'analyse sera terminée.","The list appears when scanning is complete."},
        {"Dossier SD:/themes introuvable : créé.","SD:/themes folder was missing and has been created."},
        {"Aucun BGM.ogg trouvé dans SD:/themes.","No BGM.ogg found in SD:/themes."},
        {"COPIE RÉUSSIE","COPY COMPLETE"}, {"COPIE ANNULÉE","COPY CANCELLED"}, {"COPIE ÉCHOUÉE","COPY FAILED"},
        {"RÉSULTAT DE COPIE","COPY RESULT"}, {"À VÉRIFIER","CHECK RESULT"}, {"DÉMARRAGE","STARTUP"},
        {"Audio de la 3DS indisponible.","3DS audio unavailable."}, {"Impossible d'ouvrir ce BGM.ogg.","Cannot open this BGM.ogg."},
        {"Format OGG non pris en charge.","Unsupported OGG format."}, {"Impossible de démarrer le décodage audio.","Cannot start audio decoding."},
        {"Erreur de décodage OGG ou flux chaîné incompatible.","OGG decoding error or incompatible chained stream."}, {"Fin de l'écoute.","Preview ended."},
        {"Impossible d'ouvrir ce dossier SD.","Cannot open SD folder."}, {"Liste limitée pour accélérer l'exploration.","Folder list limit reached."},
        {"Ce dossier n'est plus accessible.","This folder is no longer accessible."}, {"Copie non terminée.","Copy incomplete."},
        {"Espace libre insuffisant sur la carte SD.","Not enough free space on the SD card."},
        {"Les thèmes originaux sont protégés.","Original themes are protected."}, {"Journal de sauvegarde indisponible.","Recovery journal unavailable."},
        {"Journal illisible; aucune modification.","Unreadable journal; no changes made."}, {"Restauration impossible; sauvegarde conservée.","Restore failed; backup preserved."},
        {"Ancien fichier restauré après interruption.","Original restored after interruption."}, {"Deux fichiers conservés; vérifier la sauvegarde.","Both files kept; check backup."},
        {"Copie interrompue; destination conservée.","Interrupted copy; destination preserved."}, {"Récupération incertaine; fichiers conservés.","Uncertain recovery; files preserved."},
        {"Fichier OGG invalide ou copie altérée.","Invalid OGG or altered copy."}, {"Audio Vorbis invalide ou incompatible.","Invalid or incompatible Vorbis audio."},
        {"Copie réussie; journal conservé.","Copy complete; journal retained."},
        {"Destination occupée ou non valide.","Destination exists or is invalid."}, {"Copie réussie; sauvegarde .bak conservée.","Copy succeeded; .bak retained."},
        {"Restauration impossible; ancienne copie conservée en .bak.","Restore failed; original retained as .bak."},
        {"Copie annulée.","Copy cancelled."}, {"Le fichier est prêt dans le dossier indiqué.","File ready in selected folder."},
        {"Impossible de démarrer la copie.","Cannot start copy."}, {"Nom ou chemin trop long pour la carte SD.","SD name or path too long."},
        {"La source est déjà dans ce dossier. Rien n'a été copié.","Source already in this folder. Nothing copied."}
    };
    for (const auto &entry : entries)
        if (s == entry.fr) return entry.en;
    return s;
}
static void drawText(const std::string &s,float x,float y,float scale,u32 color,float rightLimit=0.0f,bool literal=false) {
    const std::string translated = literal?s:translateUiText(s);
    C2D_Text t;
    float renderScale = topTextContext ? scale * 1.14f :
                        (bottomTextContext ? scale * 1.20f : scale);
    const char *parsed = nullptr;
    if (uiFont) {
        // The embedded 40 px font was previously reduced to 40% of the requested
        // size, leaving small labels at only a few screen pixels. Draw it at the
        // intended UI scale and keep a 10 px floor for compact helper labels.
        if (renderScale < 0.25f) renderScale = 0.25f;
        parsed = C2D_TextFontParse(&t,uiFont,textBuf,translated.c_str());
    } else {
        parsed = C2D_TextParse(&t,textBuf,translated.c_str());
    }
    if (parsed) {
        if (topTextContext || bottomTextContext) {
            float width = 0.0f, height = 0.0f;
            C2D_TextGetDimensions(&t,renderScale,renderScale,&width,&height);
            const float screenRight=topTextContext?379.0f:309.0f;
            const float maxWidth=(rightLimit>0.0f?std::min(rightLimit,screenRight):screenRight)-x;
            const float maxHeight = (topTextContext ? 228.0f : 236.0f) - y;
            float fit = 1.0f;
            if (maxWidth > 0.0f && width > maxWidth) fit = maxWidth / width;
            if (maxHeight > 0.0f && height > maxHeight && maxHeight / height < fit)
                fit = maxHeight / height;
            if (fit < 1.0f) renderScale *= fit;
        }
        C2D_DrawText(&t,C2D_WithColor,x,y,0.5f,renderScale,renderScale,color);
    }
}
static void rect(float x,float y,float w,float h,u32 color) { C2D_DrawRectSolid(x,y,0.5f,w,h,color); }
static void circle(float x,float y,float r,u32 color) { C2D_DrawCircleSolid(x,y,0.5f,r,color); }
static void musicNote(float x,float y,float scale,u32 color) {
    circle(x+4*scale,y+17*scale,4*scale,color);
    circle(x+15*scale,y+13*scale,4*scale,color);
    rect(x+7*scale,y+2*scale,2*scale,15*scale,color);
    rect(x+18*scale,y-2*scale,2*scale,15*scale,color);
    rect(x+7*scale,y-2*scale,13*scale,3*scale,color);
}

static bool isBgmName(const char *path) {
    if(!path) return false;
    const char *base=strrchr(path,'/'); base=base?base+1:path;
    return strcasecmp(base,"BGM.ogg")==0;
}
static size_t previewMemoryRead(void *ptr,size_t size,size_t nmemb,void *datasource) {
    PreviewMemorySource *source=(PreviewMemorySource*)datasource;
    if(!source || !source->data || !size || !nmemb || nmemb>(size_t)-1/size) return 0;
    if(source->offset>source->size) return 0;
    size_t remaining=source->size-source->offset;
    size_t bytes=std::min(nmemb,remaining/size)*size;
    memcpy(ptr,source->data+source->offset,bytes);
    source->offset+=bytes;
    return bytes/size;
}
static int previewMemorySeek(void *datasource,ogg_int64_t offset,int whence) {
    PreviewMemorySource *source=(PreviewMemorySource*)datasource;
    if(!source || !source->data) return -1;
    ogg_int64_t base;
    if(whence==SEEK_SET) base=0;
    else if(whence==SEEK_CUR) base=(ogg_int64_t)source->offset;
    else if(whence==SEEK_END) base=(ogg_int64_t)source->size;
    else return -1;
    if(offset < -base || offset > (ogg_int64_t)source->size-base) return -1;
    source->offset=(size_t)(base+offset);
    return 0;
}
static int previewMemoryClose(void *datasource) { (void)datasource; return 0; }
static long previewMemoryTell(void *datasource) {
    PreviewMemorySource *source=(PreviewMemorySource*)datasource;
    return source?(long)source->offset:-1;
}
static ov_callbacks previewMemoryCallbacks={previewMemoryRead,previewMemorySeek,previewMemoryClose,previewMemoryTell};
static void stopPreview();
static void requestPreviewStop() { if(previewWorkerThread) previewStopRequested=true; }
static std::string siblingTemp(const std::string &dest,const char *suffix);
static FILE *openExclusive(const std::string &path);
static bool zipFindBgm(const std::string &zip,std::string &entry,u64 &fileSize) {
    struct archive *a=archive_read_new(); if(!a) return false;
    archive_read_support_filter_none(a); archive_read_support_format_zip(a);
    bool found=false;
    if(archive_read_open_filename(a,zip.c_str(),16384)==ARCHIVE_OK) {
        struct archive_entry *e=nullptr;
        unsigned headers=0;
        while(!scanCancelled.load() && archive_read_next_header(a,&e)==ARCHIVE_OK) {
            if(headers++>=MAX_ZIP_HEADERS) { scanTruncated=true; break; }
            const char *p=archive_entry_pathname(e);
            la_int64_t size=archive_entry_size(e);
            if(p && strnlen(p,MAX_ZIP_ENTRY_BYTES+1)>MAX_ZIP_ENTRY_BYTES) { scanTruncated=true; }
            else if(archive_entry_filetype(e)==AE_IFREG && isBgmName(p) && size>0 && size<=MAX_OGG_BYTES) { entry=p; fileSize=(u64)size; found=true; break; }
            if(archive_read_data_skip(a)<ARCHIVE_OK) break;
        }
        archive_read_close(a);
    }
    archive_read_free(a); return found;
}
static bool loadZipEntryForPreview(const Track &t) {
    if(t.size==0 || t.size>MAX_PREVIEW_RAM_BYTES) return false;
    struct archive *a=archive_read_new(); if(!a) return false;
    archive_read_support_filter_none(a); archive_read_support_format_zip(a);
    bool loaded=false;
    if(archive_read_open_filename(a,t.source.c_str(),16384)==ARCHIVE_OK) {
        struct archive_entry *e=nullptr;
        while(!previewStopRequested.load() && archive_read_next_header(a,&e)==ARCHIVE_OK) {
            const char *p=archive_entry_pathname(e);
            if(p && t.entry==p) {
                la_int64_t length=archive_entry_size(e);
                if(archive_entry_filetype(e)!=AE_IFREG || length<=0 || (u64)length!=t.size) break;
                unsigned char *data=(unsigned char*)malloc((size_t)length);
                if(!data) break;
                size_t offset=0;
                while(!previewStopRequested.load() && offset<(size_t)length) {
                    const size_t wanted=std::min<size_t>(32768,(size_t)length-offset);
                    la_ssize_t n=archive_read_data(a,data+offset,wanted);
                    if(n<=0) break;
                    offset+=(size_t)n;
                }
                char extra;
                if(!previewStopRequested.load() && offset==(size_t)length && archive_read_data(a,&extra,1)==0) {
                    previewMemorySource={data,(size_t)length,0}; loaded=true;
                } else free(data);
                break;
            }
            if(archive_read_data_skip(a)<ARCHIVE_OK) break;
        }
        archive_read_close(a);
    }
    archive_read_free(a);
    return loaded;
}
static bool extractPreviewToDisk(const Track &t) {
    previewTempPath=siblingTemp(std::string(APP_DIR)+"/preview.ogg","tmp");
    if(previewTempPath.empty()) return false;
    struct archive *a=archive_read_new(); if(!a) return false;
    archive_read_support_filter_none(a); archive_read_support_format_zip(a);
    bool ok=false;
    if(archive_read_open_filename(a,t.source.c_str(),16384)==ARCHIVE_OK) {
        struct archive_entry *e=nullptr;
        while(!previewStopRequested.load() && archive_read_next_header(a,&e)==ARCHIVE_OK) {
            const char *p=archive_entry_pathname(e);
            if(p && t.entry==p) {
                la_int64_t size=archive_entry_size(e);
                if(archive_entry_filetype(e)!=AE_IFREG || size<=0 || size>MAX_OGG_BYTES || (u64)size!=t.size) break;
                FILE *out=openExclusive(previewTempPath);
                if(out) {
                    previewFromTemp=true;
                    char *buf=(char*)malloc(32768);
                    if(buf) {
                        la_ssize_t n=0; u64 written=0; ok=true;
                        while(!previewStopRequested.load() && (n=archive_read_data(a,buf,32768))>0) {
                            if((u64)n>t.size-written || fwrite(buf,1,(size_t)n,out)!=(size_t)n) { ok=false; break; }
                            written+=(u64)n;
                        }
                        if(n<0 || written!=t.size || previewStopRequested.load()) ok=false;
                        free(buf);
                    }
                    if(fclose(out)!=0) ok=false;
                }
                break;
            }
            if(archive_read_data_skip(a)<ARCHIVE_OK) break;
        }
        if(archive_read_close(a)!=ARCHIVE_OK) ok=false;
    }
    archive_read_free(a);
    return ok;
}
static void scanThemeFolder(const std::string &folder,int depth,std::vector<Track> &found) {
    if(scanCancelled.load()) return;
    if(depth>MAX_THEME_DEPTH || found.size()>=MAX_TRACKS) { scanTruncated=true; return; }
    DIR *d=opendir(folder.c_str()); if(!d) return;
    struct dirent *it;
    while(!scanCancelled.load() && (it=readdir(d))) {
        if(found.size()>=MAX_TRACKS) { scanTruncated=true; break; }
        if(it->d_name[0]=='.') continue;
        if(scanEntriesVisited.load()>=MAX_SCAN_ENTRIES) { scanTruncated=true; break; }
        scanEntriesVisited++;
        std::string p=joinPath(folder,it->d_name);
        if(p.size()>MAX_SD_PATH_BYTES) { scanTruncated=true; continue; }
        if(isDir(p)) {
            std::string bgm=joinPath(p,"BGM.ogg"); struct stat st;
            if(bgm.size()<=MAX_SD_PATH_BYTES && stat(bgm.c_str(),&st)==0 && S_ISREG(st.st_mode) && st.st_size>0) found.push_back({themeTitle(it->d_name),bgm,"",(u64)st.st_size,false});
            scanThemeFolder(p,depth+1,found);
        } else if(endsWithI(it->d_name,".zip")) {
            std::string entry; u64 fileSize=0;
            if(zipFindBgm(p,entry,fileSize)) found.push_back({themeTitle(it->d_name),p,entry,fileSize,true});
        } else if(strcasecmp(it->d_name,"BGM.ogg")==0 && depth==0) {
            struct stat st; u64 fileSize=(stat(p.c_str(),&st)==0 && S_ISREG(st.st_mode))?(u64)st.st_size:0;
            if(fileSize>0) found.push_back({"Thème sans nom",p,"",fileSize,false});
        }
    }
    closedir(d);
}
static void scanWorker(void *) {
    std::vector<Track> found;
    DIR *d=opendir(THEMES_DIR);
    scanRootMissing=(d==nullptr);
    if(d) {
        closedir(d);
        scanThemeFolder(THEMES_DIR,0,found);
    } else {
        mkdir(THEMES_DIR,0777);
    }
    std::sort(found.begin(),found.end(),[](const Track&a,const Track&b){return strcasecmp(a.title.c_str(),b.title.c_str())<0;});
    scanResults.swap(found);
    scanFinished=true;
}
static void beginThemeScan(bool guideAfter=false) {
    if(scanWorkerThread) return;
    requestPreviewStop();
    scanResults.clear(); scanEntriesVisited=0; scanRootMissing=false; scanFinished=false; scanCancelled=false; scanTruncated=false;
    showGuideAfterScan=guideAfter; loadingVisible=true; scanStartedAt=osGetTime();
    scanWorkerThread=threadCreate(scanWorker,NULL,64*1024,0x3F,-2,false);
    if(!scanWorkerThread) {
        loadingVisible=false;
        setToast(uiLanguage.french?"Impossible de démarrer la recherche.":"Cannot start scan.",3600);
        if(languagePromptAfterScan) { languagePromptVisible=true; languagePromptAfterScan=false; }
        else if(showGuideAfterScan) { guideVisible=true; guidePage=0; showGuideAfterScan=false; }
    }
}
static void finishThemeScan() {
    if(!loadingVisible || !scanFinished || osGetTime()-scanStartedAt<450) return;
    if(scanWorkerThread) {
        threadJoin(scanWorkerThread,U64_MAX);
        threadFree(scanWorkerThread);
        scanWorkerThread=nullptr;
    }
    tracks.swap(scanResults); std::vector<Track>().swap(scanResults); selected=0; firstVisible=0; loadingVisible=false;
    if(scanRootMissing) setToast(uiLanguage.french?"Dossier SD:/themes inaccessible.":"Cannot access SD:/themes.",3600);
    else if(scanTruncated) setToast(uiLanguage.french?"Recherche limitée : certains thèmes peuvent manquer.":"Scan limit reached: some themes may be missing.",4500);
    else if(tracks.empty()) setToast("Aucun BGM.ogg trouvé dans SD:/themes.",3600);
    else setToast((std::to_string(tracks.size())+(uiLanguage.french?" thème(s) trouvé(s).":" theme(s) found.")).c_str());
    if(languagePromptAfterScan) {
        languagePromptVisible=true;
        languagePromptAfterScan=false;
    } else if(showGuideAfterScan) {
        guideVisible=true; guidePage=0; showGuideAfterScan=false;
    }
}

static void stopPreview() {
    previewStopRequested=true;
    if(previewWorkerThread) {
        threadJoin(previewWorkerThread,U64_MAX);
        threadFree(previewWorkerThread);
        previewWorkerThread=nullptr;
    }
    if(ndspInitialized && (previewing || oggOpen)) { ndspChnWaveBufClear(0); ndspChnReset(0); }
    memset(audioWaves,0,sizeof(audioWaves));
    if(oggOpen) { ov_clear(&oggFile); oggOpen=false; }
    if(previewMemorySource.data) free(previewMemorySource.data);
    previewMemorySource={nullptr,0,0};
    previewing=false; previewPreparing=false; previewFailure=0; previewEof=false; previewDecodeError=false;
    if(previewFromTemp) { remove(previewTempPath.c_str()); previewFromTemp=false; }
    previewTempPath.clear();
    previewPositionMs=0; previewDurationMs=0; previewDrained=false; previewThreadDone=false;
}

static size_t decodePreviewBuffer(s16 *output, bool *reachedEof) {
    const size_t bytesPerFrame=(size_t)previewChannels*sizeof(s16);
    const size_t target=AUDIO_SAMPLES*bytesPerFrame;
    size_t used=0;
    unsigned errors=0;
    while(used<target && !previewStopRequested) {
        int bitstream=0;
        long bytes=ov_read(&oggFile,(char*)output+used,(int)(target-used),&bitstream);
        if(bytes>0) {
            vorbis_info *info=ov_info(&oggFile,bitstream);
            if(!info || info->channels!=previewChannels || info->rate!=previewRate) {
                previewDecodeError=true;
                break;
            }
            used+=(size_t)bytes;
            errors=0;
        } else if(bytes==0) {
            *reachedEof=true;
            break;
        } else if(++errors>5) {
            previewDecodeError=true;
            break;
        }
    }
    used-=used%bytesPerFrame;
    return used;
}

static u32 framesToMs(u64 frames,long rate) {
    if(rate<=0) return 0;
    const u64 seconds=frames/(u64)rate;
    if(seconds>0xffffffffULL/1000) return 0xffffffffu;
    return (u32)std::min<u64>(0xffffffffULL,seconds*1000+(frames%(u64)rate)*1000/(u64)rate);
}
static void decodePreviewLoop() {
    u64 bufferStart[AUDIO_BUFFERS]={0};
    u64 nextFrame=0;
    while(!previewStopRequested.load()) {
        // Sample position is relative to the currently playing NDSP wave buffer.
        // Match its sequence number before translating to an absolute position.
        const u16 seq=ndspChnGetWaveBufSeq(0);
        const u32 pos=ndspChnGetSamplePos(0);
        if(seq && seq==ndspChnGetWaveBufSeq(0)) {
            for(int i=0;i<AUDIO_BUFFERS;i++) {
                if(audioWaves[i].sequence_id!=seq || audioWaves[i].status!=NDSP_WBUF_PLAYING) continue;
                u32 ms=framesToMs(bufferStart[i]+std::min<u32>(pos,audioWaves[i].nsamples),previewRate);
                u32 duration=previewDurationMs.load();
                if(duration) ms=std::min(ms,duration);
                if(ms>previewPositionMs.load()) previewPositionMs=ms;
                break;
            }
        }
        if(previewDecodeError.load()) break;
        bool filled=false;
        if(!previewEof.load()) {
            for(int i=0;i<AUDIO_BUFFERS && !previewStopRequested.load();i++) {
                if(audioWaves[i].status!=NDSP_WBUF_DONE && audioWaves[i].status!=NDSP_WBUF_FREE) continue;
                bool reachedEof=false;
                size_t bytes=decodePreviewBuffer(audioMemory[i],&reachedEof);
                if(previewDecodeError.load() || previewStopRequested.load()) break;
                if(bytes) {
                    DSP_FlushDataCache(audioMemory[i],(u32)bytes);
                    memset(&audioWaves[i],0,sizeof(audioWaves[i]));
                    audioWaves[i].data_vaddr=audioMemory[i];
                    audioWaves[i].nsamples=(u32)(bytes/((size_t)previewChannels*sizeof(s16)));
                    bufferStart[i]=nextFrame;
                    nextFrame+=audioWaves[i].nsamples;
                    ndspChnWaveBufAdd(0,&audioWaves[i]);
                    filled=true;
                }
                if(reachedEof) previewEof=true;
                if(bytes || reachedEof) break;
            }
        }
        if(previewEof.load()) {
            bool queued=false;
            for(int i=0;i<AUDIO_BUFFERS;i++)
                if(audioWaves[i].status==NDSP_WBUF_QUEUED || audioWaves[i].status==NDSP_WBUF_PLAYING) queued=true;
            if(!queued) {
                previewPositionMs=framesToMs(nextFrame,previewRate);
                previewDrained=true;
                break;
            }
        }
        if(!filled) svcSleepThread(10000000LL);
    }
}

static void previewWorkerBody() {
    const Track &t=previewTrack;
    bool opened=false;
    if(t.zipped && loadZipEntryForPreview(t)) {
        opened=ov_open_callbacks(&previewMemorySource,&oggFile,nullptr,0,previewMemoryCallbacks)>=0;
    } else if(!previewStopRequested.load()) {
        bool ready=!t.zipped || extractPreviewToDisk(t);
        if(ready && !previewStopRequested.load()) {
            FILE *f=fopen(t.zipped?previewTempPath.c_str():t.source.c_str(),"rb");
            if(f) { opened=ov_open(f,&oggFile,nullptr,0)>=0; if(!opened) fclose(f); }
        }
    }
    if(!opened) { previewFailure=1; previewPreparing=false; return; }
    oggOpen=true;
    if(previewStopRequested.load()) { previewPreparing=false; return; }
    vorbis_info *info=ov_info(&oggFile,0);
    if(!info || (info->channels!=1 && info->channels!=2) || info->rate<8000 || info->rate>96000) {
        previewFailure=2; previewPreparing=false; return;
    }
    previewChannels=info->channels; previewRate=info->rate;
    for(long i=0;i<ov_streams(&oggFile);i++) {
        vorbis_info *link=ov_info(&oggFile,(int)i);
        if(!link || link->channels!=previewChannels || link->rate!=previewRate) { previewFailure=2; previewPreparing=false; return; }
    }
    const ogg_int64_t total=ov_pcm_total(&oggFile,-1);
    previewDurationMs=total>0?framesToMs((u64)total,previewRate):0;
    ndspChnReset(0); ndspChnSetInterp(0,NDSP_INTERP_LINEAR);
    ndspChnSetRate(0,(float)info->rate);
    ndspChnSetFormat(0,previewChannels==1?NDSP_FORMAT_MONO_PCM16:NDSP_FORMAT_STEREO_PCM16);
    float mix[12]={1.0f,1.0f,0,0,0,0,0,0,0,0,0,0}; ndspChnSetMix(0,mix);
    previewPreparing=false;
    decodePreviewLoop();
}
static void previewWorker(void *) { previewWorkerBody(); previewThreadDone=true; }
static bool startPreview(const Track &t) {
    if(previewWorkerThread) { requestPreviewStop(); return false; }
    stopPreview();
    if(!audioReady) { setToast("Audio de la 3DS indisponible."); return false; }
    previewTrack=t;
    previewStopRequested=false; previewPreparing=true; previewFailure=0;
    previewing=true;
    previewWorkerThread=threadCreate(previewWorker,NULL,64*1024,0x28,-2,false);
    if(!previewWorkerThread) {
        stopPreview(); setToast("Impossible de démarrer le décodage audio."); return false;
    }
    return true;
}
static void pumpPreview() {
    if(!previewWorkerThread || !previewThreadDone.load()) return;
    const bool cancelled=previewStopRequested.load();
    const unsigned failure=previewFailure.load();
    const bool decodeError=previewDecodeError.load(), drained=previewDrained.load();
    stopPreview(); // join only after the worker has published completion
    if(cancelled) return;
    if(failure) setToast(failure==1?"Impossible d'ouvrir ce BGM.ogg.":"Format OGG non pris en charge.");
    else if(decodeError) setToast("Erreur de décodage OGG ou flux chaîné incompatible.");
    else if(drained) setToast("Fin de l'écoute.");
}

// Stage data beside the destination; never open the existing destination for writing.
static shieldcopy::State pathState(const std::string &p) {
    struct stat st;
    if(stat(p.c_str(),&st)==0) return S_ISREG(st.st_mode)?shieldcopy::State::Regular:shieldcopy::State::Other;
    return errno==ENOENT?shieldcopy::State::Missing:shieldcopy::State::Error;
}
static FILE *openExclusive(const std::string &p) {
    int fd=open(p.c_str(),O_WRONLY|O_CREAT|O_EXCL,0666);
    if(fd<0) return nullptr;
    FILE *f=fdopen(fd,"wb");
    if(!f) { close(fd); remove(p.c_str()); }
    return f;
}
static std::string siblingTemp(const std::string &dest,const char *suffix) {
    const auto slash=dest.find_last_of('/');
    if(slash==std::string::npos) return "";
    const auto dir=dest.substr(0,slash+1);
    for(unsigned i=0;i<64;i++) {
        char name[64]; snprintf(name,sizeof(name),"SHIELD-%llx-%u.%s",(unsigned long long)osGetTime(),i,suffix);
        auto p=dir+name;
        if(p.size()<=MAX_SD_PATH_BYTES && pathState(p)==shieldcopy::State::Missing) return p;
    }
    return "";
}
static bool writeJournal(const shieldcopy::Record &record) {
    if(!shieldcopy::validRecord(record)) return false;
    FILE *f=openExclusive(COPY_JOURNAL); if(!f) return false;
    bool ok=fprintf(f,"SHIELD-COPY-1\n%s\n%s\n%s\n",record.dest.c_str(),record.temp.c_str(),record.backup.c_str())>0;
    if(fflush(f)!=0) ok=false;
    if(fclose(f)!=0) ok=false;
    if(!ok) remove(COPY_JOURNAL);
    return ok;
}
static bool readJournal(shieldcopy::Record &record) {
    FILE *f=fopen(COPY_JOURNAL,"rb"); if(!f) return false;
    char line[MAX_SD_PATH_BYTES+2];
    auto readLine=[&](std::string &out) {
        if(!fgets(line,sizeof(line),f)) return false;
        size_t n=strlen(line);
        if(!n || line[n-1]!='\n') return false;
        out.assign(line,n-1); return true;
    };
    std::string magic;
    bool ok=readLine(magic) && magic=="SHIELD-COPY-1" && readLine(record.dest) && readLine(record.temp) && readLine(record.backup) && fgetc(f)==EOF && !ferror(f);
    fclose(f); return ok && shieldcopy::validRecord(record);
}
static void recoverCopy() {
    if(pathState(COPY_JOURNAL)==shieldcopy::State::Missing) return;
    shieldcopy::Record record;
    if(!readJournal(record)) { recoveryNotice="Journal illisible; aucune modification."; recoveryPath=COPY_JOURNAL; return; }
    recoveryPath=record.dest;
    const auto action=shieldcopy::recovery(pathState(record.dest),pathState(record.backup));
    if(action==shieldcopy::Recovery::Restore) {
        if(rename(record.backup.c_str(),record.dest.c_str())!=0) { recoveryNotice="Restauration impossible; sauvegarde conservée."; recoveryPath=record.backup; return; }
        recoveryNotice="Ancien fichier restauré après interruption.";
    } else if(action==shieldcopy::Recovery::KeepBoth) {
        recoveryNotice="Deux fichiers conservés; vérifier la sauvegarde.";
        recoveryPath=record.backup;
    } else if(action==shieldcopy::Recovery::Clear) {
        recoveryNotice="Copie interrompue; destination conservée.";
    } else { recoveryNotice="Récupération incertaine; fichiers conservés."; recoveryPath=COPY_JOURNAL; return; }
    // Never delete an original or backup during recovery. Remove only our staged temporary.
    if(pathState(record.temp)==shieldcopy::State::Regular) remove(record.temp.c_str());
    if(remove(COPY_JOURNAL)!=0) recoveryNotice+=" Journal conservé.";
}
static void reportCopyProgress(u64 written,u64 expected) {
    if(expected) copyPercent.store((unsigned)std::min<u64>(99,written*100/expected));
}
static bool writeStaged(const Track &t,FILE *out,u64 &written,uLong &crc) {
    const size_t cap=32*1024;
    char *buf=(char*)malloc(cap); if(!buf) return false;
    bool ok=false; written=0; crc=crc32(0L,Z_NULL,0);
    if(!t.zipped) {
        struct stat st;
        FILE *in=fopen(t.source.c_str(),"rb");
        if(in) {
            if(fstat(fileno(in),&st)==0 && S_ISREG(st.st_mode) && st.st_size>0 && (u64)st.st_size==t.size) {
                size_t n; ok=true;
                while(!copyCancelled.load() && (n=fread(buf,1,cap,in))>0) {
                    if(n>t.size-written || fwrite(buf,1,n,out)!=n) { ok=false; break; }
                    crc=crc32(crc,(const Bytef*)buf,(uInt)n);
                    written+=n; reportCopyProgress(written,t.size);
                }
                struct stat after;
                if(ferror(in) || fstat(fileno(in),&after)!=0 || after.st_size!=st.st_size || after.st_mtime!=st.st_mtime) ok=false;
            }
            fclose(in);
        }
    } else {
        struct archive *a=archive_read_new();
        if(a) {
            archive_read_support_filter_none(a); archive_read_support_format_zip(a);
            if(archive_read_open_filename(a,t.source.c_str(),16384)==ARCHIVE_OK) {
                struct archive_entry *e=nullptr;
                while(!copyCancelled.load() && archive_read_next_header(a,&e)==ARCHIVE_OK) {
                    const char *p=archive_entry_pathname(e);
                    if(p && t.entry==p) {
                        la_int64_t size=archive_entry_size(e);
                        if(archive_entry_filetype(e)!=AE_IFREG || size<=0 || size>MAX_OGG_BYTES || (u64)size!=t.size) break;
                        la_ssize_t n=0; ok=true;
                        while(!copyCancelled.load() && (n=archive_read_data(a,buf,cap))>0) {
                            if((u64)n>t.size-written || fwrite(buf,1,(size_t)n,out)!=(size_t)n) { ok=false; break; }
                            crc=crc32(crc,(const Bytef*)buf,(uInt)n);
                            written+=(u64)n; reportCopyProgress(written,t.size);
                        }
                        if(n<0) ok=false;
                        break;
                    }
                    if(archive_read_data_skip(a)<ARCHIVE_OK) break;
                }
                if(archive_read_close(a)!=ARCHIVE_OK) ok=false;
            }
            archive_read_free(a);
        }
    }
    free(buf);
    return ok && !copyCancelled.load() && written==t.size && written>0;
}
static bool validateStaged(const std::string &p,u64 expected,uLong expectedCrc) {
    struct stat st;
    if(stat(p.c_str(),&st)!=0 || !S_ISREG(st.st_mode) || (u64)st.st_size!=expected) return false;
    FILE *f=fopen(p.c_str(),"rb"); if(!f) return false;
    copyPhase=1; copyPercent=0;
    if(!shieldogg::validate(f,expected,expectedCrc,[](){return copyCancelled.load();},[](uint64_t n,uint64_t total){reportCopyProgress(n,total);}) || fseek(f,0,SEEK_SET)!=0) {
        fclose(f); if(!copyCancelled.load()) workerDetail="Fichier OGG invalide ou copie altérée."; return false;
    }
    copyPhase=2; copyPercent=0;
    OggVorbis_File check;
    if(ov_open(f,&check,nullptr,0)<0) { fclose(f); workerDetail="Audio Vorbis invalide ou incompatible."; return false; }
    vorbis_info *info=ov_info(&check,0);
    bool ok=info && (info->channels==1 || info->channels==2) && info->rate>=8000 && info->rate<=96000;
    const int channels=ok?info->channels:0;
    const long rate=ok?info->rate:0;
    const ogg_int64_t expectedFrames=ok?ov_pcm_total(&check,-1):0;
    u64 frames=0;
    char *pcm=ok?(char*)malloc(8192):nullptr;
    if(!pcm || expectedFrames<=0) ok=false;
    while(ok && !copyCancelled.load()) {
        int stream=0;
        long n=ov_read(&check,pcm,8192,&stream);
        if(n==0) break;
        if(n<0) { ok=false; break; }
        vorbis_info *current=ov_info(&check,stream);
        if(!current || current->channels!=channels || current->rate!=rate || n%(channels*2)!=0) { ok=false; break; }
        frames+=(u64)n/(channels*2);
        if(frames>(u64)expectedFrames) { ok=false; break; }
        reportCopyProgress(frames,(u64)expectedFrames);
    }
    free(pcm); ov_clear(&check);
    const bool valid=ok && !copyCancelled.load() && frames==(u64)expectedFrames;
    if(!valid && !copyCancelled.load()) workerDetail="Audio Vorbis invalide ou incompatible.";
    return valid;
}
struct SdCopyOps {
    shieldcopy::State state(const std::string &p) { return pathState(p); }
    bool move(const std::string &a,const std::string &b) { return rename(a.c_str(),b.c_str())==0; }
    bool erase(const std::string &p) { return remove(p.c_str())==0; }
    bool record(const shieldcopy::Record &r) { return writeJournal(r); }
    bool clear() { return remove(COPY_JOURNAL)==0; }
};
static void copyWorker(void *) {
    workerResult=COPY_RESULT_FAILED;
    workerDetail="Copie non terminée.";
    if(!shieldcopy::allowedOutput(copyOutput)) { workerDetail="Les thèmes originaux sont protégés."; copyFinished=true; return; }
    FS_ArchiveResource resource;
    if(R_SUCCEEDED(FSUSER_GetSdmcArchiveResource(&resource)) && (u64)resource.freeClusters*resource.clusterSize<copyTrack.size) {
        workerDetail="Espace libre insuffisant sur la carte SD.";
        copyFinished=true; return;
    }
    const std::string temp=siblingTemp(copyOutput,"tmp");
    if(!temp.empty()) {
        FILE *out=openExclusive(temp);
        if(out) {
            u64 written=0; uLong crc=0;
            bool ok=writeStaged(copyTrack,out,written,crc);
            if(fclose(out)!=0) ok=false;
            if(ok && !copyCancelled.load()) ok=validateStaged(temp,written,crc);
            if(ok && !copyCancelled.load()) {
                copyPhase=3; copyPercent=99;
                if(!copyCancelled.load()) {
                    SdCopyOps fs;
                    const std::string backup=siblingTemp(copyOutput,"bak");
                    using shieldcopy::Install;
                    const auto result=shieldcopy::install({copyOutput,temp,backup},copyAllowOverwrite,fs);
                    switch(result) {
                        case Install::Success: workerResult=COPY_RESULT_SUCCESS; break;
                        case Install::BackupKept: workerResult=COPY_RESULT_SUCCESS; workerDetail="Copie réussie; sauvegarde .bak conservée."; break;
                        case Install::JournalKept: workerResult=COPY_RESULT_SUCCESS; workerDetail="Copie réussie; journal conservé."; break;
                        case Install::DestinationInvalid: workerDetail="Destination occupée ou non valide."; break;
                        case Install::JournalUnavailable: workerDetail="Journal de sauvegarde indisponible."; break;
                        case Install::RestoreFailed: workerDetail="Restauration impossible; ancienne copie conservée en .bak."; break;
                        case Install::Failed: break;
                    }
                }
            }
            if(workerResult!=COPY_RESULT_SUCCESS) remove(temp.c_str());
        }
    }
    if(workerResult==COPY_RESULT_SUCCESS) {
        copyPercent=100;
        if(workerDetail=="Copie non terminée.") workerDetail="Le fichier est prêt dans le dossier indiqué.";
    } else if(copyCancelled.load() && workerDetail=="Copie non terminée.") {
        workerResult=COPY_RESULT_CANCELLED;
        workerDetail="Copie annulée.";
    }
    copyFinished=true;
}

static std::string safeFilename(std::string s) {
    for(char &c:s) if((unsigned char)c<32 || strchr("\\/:*?\"<>|",c)) c='_';
    while(!s.empty() && (s.back()=='.' || s.back()==' ')) s.pop_back();
    if(s.empty()) s="Theme audio";
    // Leave room for ".ogg" and stay below FAT's per-component filename limit.
    if(s.size()>200) {
        size_t cut=200;
        while(cut>0 && ((unsigned char)s[cut]&0xC0)==0x80) cut--;
        s.resize(cut);
        while(!s.empty() && (s.back()=='.' || s.back()==' ')) s.pop_back();
    }
    if(s.empty()) s="Theme audio";
    const auto dot=s.find('.'); const std::string stem=s.substr(0,dot);
    if(shieldcopy::equalI(stem,"CON") || shieldcopy::equalI(stem,"PRN") || shieldcopy::equalI(stem,"AUX") || shieldcopy::equalI(stem,"NUL") ||
       (stem.size()==4 && (shieldcopy::startsI(stem,"COM") || shieldcopy::startsI(stem,"LPT")) && stem[3]>='1' && stem[3]<='9')) s="_"+s;
    return s;
}

static bool folderHasMp3(const std::string &path) {
    DIR *d=opendir(path.c_str()); if(!d) return false;
    struct dirent *it; bool found=false; unsigned examined=0;
    while(!destScanCancel.load() && (it=readdir(d)) && examined++<256) {
        if(endsWithI(it->d_name,".mp3")) {
            struct stat st; const auto p=joinPath(path,it->d_name);
            if(stat(p.c_str(),&st)==0 && S_ISREG(st.st_mode)) { found=true; break; }
        }
    }
    closedir(d); return found;
}
static void destScanWorker(void *) {
    std::vector<DestDir> result;
    DIR *d=opendir(destScanPath.c_str());
    destScanFailed=!d;
    if(d) {
        struct dirent *it; unsigned examined=0;
        while(!destScanCancel.load() && (it=readdir(d))) {
            if(examined++>=512) { destScanTruncated=true; break; }
            if(it->d_name[0]=='.') continue;
            std::string p=joinPath(destScanPath,it->d_name);
            if(p.size()>MAX_SD_PATH_BYTES) { destScanTruncated=true; continue; }
            if(isDir(p)) {
                if(result.size()>=MAX_DEST_DIRS) { destScanTruncated=true; continue; }
                result.push_back({it->d_name,p,folderHasMp3(p)});
            }
        }
        closedir(d);
        std::sort(result.begin(),result.end(),[](const DestDir&a,const DestDir&b){if(a.hasMp3!=b.hasMp3)return a.hasMp3>b.hasMp3;return strcasecmp(a.name.c_str(),b.name.c_str())<0;});
    }
    destScanResults.swap(result);
    destScanDone=true;
}
static void readDestDirs() {
    if(destScanThread) return;
    destDirs.clear(); destSelected=0; destFirstVisible=0;
    destScanPath=destPath; destScanFailed=false; destScanTruncated=false;
    destScanCancel=false; destScanDone=false; destScanBusy=true;
    destScanThread=threadCreate(destScanWorker,nullptr,64*1024,0x3F,-2,false);
    if(!destScanThread) { destScanBusy=false; setToast("Impossible d'ouvrir ce dossier SD."); }
}
static void pumpDestScan() {
    if(!destScanThread || !destScanDone.load()) return;
    threadJoin(destScanThread,U64_MAX); threadFree(destScanThread); destScanThread=nullptr;
    destScanBusy=false;
    if(destScanCancel.load()) { std::vector<DestDir>().swap(destScanResults); selectingDestination=false; return; }
    destDirs.swap(destScanResults); std::vector<DestDir>().swap(destScanResults);
    if(destScanFailed) setToast("Impossible d'ouvrir ce dossier SD.");
    else if(destScanTruncated) setToast("Liste limitée pour accélérer l'exploration.");
}

static std::string parentPath(const std::string &path) {
    if(path=="sdmc:/" || path=="sdmc:") return "sdmc:/";
    size_t end=path.size(); while(end>6 && path[end-1]=='/') end--;
    size_t slash=path.find_last_of('/',end-1);
    if(slash==std::string::npos || slash<=5) return "sdmc:/";
    return path.substr(0,slash);
}
static void enterDestination() { requestPreviewStop(); selectingDestination=true; choosingFilename=false; confirmOverwrite=false; destPath="sdmc:/"; readDestDirs(); }
static void chooseDestination() {
    if(!isDir(destPath)) { setToast("Ce dossier n'est plus accessible."); return; }
    if(!shieldcopy::allowedOutput(joinPath(destPath,"BGM.ogg"))) { setToast("Les thèmes originaux sont protégés."); return; }
    selectingDestination=false; choosingFilename=true;
}
static void showCopyResult(CopyResultState result,const char *detail) {
    copyResult=result;
    copyResultDetail=detail?detail:"";
    selectingDestination=false;
    choosingFilename=false;
    confirmOverwrite=false;
    toast.clear(); toastUntil=0;
}
static void launchCopy(bool overwrite) {
    requestPreviewStop();
    if(selected>=tracks.size()) return;
    copyTrack=tracks[selected]; copyOutput=pendingOutputPath;
    copyAllowOverwrite=overwrite; copyCancelled=false; copyFinished=false; copyPercent=0; copyPhase=0;
    copyBusy=true; selectingDestination=false; choosingFilename=false; confirmOverwrite=false;
    copyWorkerThread=threadCreate(copyWorker,nullptr,64*1024,0x3F,-2,false);
    if(!copyWorkerThread) {
        copyBusy=false; showCopyResult(COPY_RESULT_FAILED,"Impossible de démarrer la copie.");
    }
}
static void finishCopy() {
    if(!copyBusy || !copyFinished.load()) return;
    if(copyWorkerThread) { threadJoin(copyWorkerThread,U64_MAX); threadFree(copyWorkerThread); copyWorkerThread=nullptr; }
    copyBusy=false; showCopyResult(workerResult,workerDetail.c_str());
}
static void beginCopy(bool useThemeName) {
    if(selected>=tracks.size()) return;
    std::string filename=useThemeName?safeFilename(tracks[selected].title)+".ogg":"BGM.ogg";
    pendingOutputPath=joinPath(destPath,filename);
    if(!isDir(destPath)) { showCopyResult(COPY_RESULT_FAILED,"Ce dossier n'est plus accessible."); return; }
    if(!shieldcopy::allowedOutput(pendingOutputPath)) { showCopyResult(COPY_RESULT_FAILED,"Les thèmes originaux sont protégés."); return; }
    if(filename.size()>255 || pendingOutputPath.size()>MAX_SD_PATH_BYTES) {
        showCopyResult(COPY_RESULT_FAILED,"Nom ou chemin trop long pour la carte SD."); return;
    }
    if(!tracks[selected].zipped && strcasecmp(tracks[selected].source.c_str(),pendingOutputPath.c_str())==0) {
        showCopyResult(COPY_RESULT_CANCELLED,"La source est déjà dans ce dossier. Rien n'a été copié.");
        return;
    }
    const auto state=pathState(pendingOutputPath);
    if(state==shieldcopy::State::Regular) { confirmOverwrite=true; choosingFilename=false; return; }
    if(state!=shieldcopy::State::Missing) { showCopyResult(COPY_RESULT_FAILED,"Destination occupée ou non valide."); return; }
    launchCopy(false);
}
static void overwriteCopy() { launchCopy(true); }


static void drawHeader(const char *title,const char *right) {
    drawText("SHIELD",22,7,0.48f,C_WHITE);
    drawText(title,100,7,0.48f,C_CYAN);
    drawText(right,103,27,0.30f,C_WHITE);
    rect(20,46,360,1,C_CYAN);
}
static void drawTopScreen() {
    topTextContext = true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    const std::string subtitle=(!toast.empty() && osGetTime()<toastUntil)?fitText(translateUiText(toast),54):"EXTRACTOR";
    drawHeader("THEME MUSIC",subtitle.c_str());
    rect(16,52,368,174,C_PANEL); rect(16,52,2,174,C_CYAN); rect(382,52,2,174,C_CYAN);
    if(confirmOverwrite) {
        drawText("FICHIER DÉJÀ EXISTANT",31,65,0.45f,C_GOLD);
        drawText(fitText(leafName(pendingOutputPath),32),31,99,0.48f,C_WHITE);
        drawText("A : écraser le fichier",31,141,0.38f,C_GREEN);
        drawText("B : annuler et revenir",31,168,0.38f,C_MUTED);
    } else if(choosingFilename) {
        drawText("NOM DU FICHIER",31,66,0.45f,C_CYAN);
        drawText(fitText(tracks[selected].title,27),31,97,0.48f,C_WHITE);
        drawText("A : nom du thème.ogg",31,134,0.38f,C_GREEN);
        drawText("X : conserver BGM.ogg",31,161,0.38f,C_WHITE);
        drawText("B : retour au dossier",31,188,0.35f,C_MUTED);
    } else if(selectingDestination) {
        drawText("CHOISIR LE DOSSIER",31,66,0.48f,C_CYAN);
        drawText(fitText(destPath,45),31,95,0.50f,C_WHITE);
        drawText("Les dossiers contenant des MP3",31,130,0.39f,C_MUTED);
        drawText("apparaissent en premier.",31,153,0.39f,C_MUTED);
        drawText("A : ouvrir",31,188,0.36f,C_WHITE);
        drawText("X : choisir ce dossier",217,188,0.36f,C_GREEN);
    } else if(selected<tracks.size()) {
        const Track &t=tracks[selected];
        rect(28,70,64,66,C_PANEL2); rect(28,70,64,1,C_EDGE); rect(28,135,64,1,C_EDGE);
        rect(28,70,1,66,C_EDGE); rect(91,70,1,66,C_EDGE);
        musicNote(45,81,1.35f,C_CYAN);
        drawText("BGM.ogg",105,65,0.55f,C_WHITE); rect(105,91,260,1,C_EDGE);
        drawText("DEPUIS :",105,101,0.30f,C_CYAN,146); drawText(fitText(t.title,27),150,99,0.35f,C_WHITE,365,true);
        drawText("Format :",105,123,0.30f,C_CYAN); drawText(t.zipped?"ZIP":"Dossier",150,121,0.34f,C_WHITE);
        char sizeText[32];
        if(t.size >= 1024u*1024u) snprintf(sizeText,sizeof(sizeText),"%.1f MB",(double)t.size/(1024.0*1024.0));
        else snprintf(sizeText,sizeof(sizeText),"%llu KB",(unsigned long long)((t.size+1023u)/1024u));
        drawText("Taille :",105,145,0.30f,C_CYAN); drawText(sizeText,150,143,0.34f,C_WHITE);
        drawText("État :",105,167,0.30f,C_CYAN);
        drawText(previewing && previewStopRequested.load()?(uiLanguage.french?"Arrêt...":"Stopping..."):(previewPreparing.load()?(uiLanguage.french?"Préparation...":"Preparing..."):(previewing?"En lecture":"Prête à copier")),150,165,0.34f,previewing?C_GREEN:C_WHITE);
        // Reuse the existing separator strip; retain the Y command position.
        const u32 duration=previewDurationMs.load(), position=previewPositionMs.load();
        if(previewing && !previewStopRequested.load() && !previewPreparing.load() && duration) {
            rect(29,192,336,4,C_EDGE);
            rect(29,192,336.0f*(float)std::min(position,duration)/(float)duration,4,C_CYAN);
            char timing[32];
            const unsigned p=position/1000,d=duration/1000;
            snprintf(timing,sizeof(timing),"%u:%02u / %u:%02u",p/60,p%60,d/60,d%60);
            drawText(timing,260,201,0.25f,C_WHITE);
        } else rect(29,194,336,1,C_EDGE);
        drawText(previewing?"Y : ARRÊTER L'ÉCOUTE":"Y : ÉCOUTER AVANT DE COPIER",32,201,0.28f,C_CYAN,previewing&&duration?255.0f:365.0f);
    } else {
        drawText("AUCUN BGM.OGG",31,74,0.55f,C_WHITE);
        drawText("Place les thèmes Anemone dans",31,113,0.39f,C_MUTED);
        drawText("SD:/themes puis appuie sur X.",31,140,0.39f,C_MUTED);
        drawText("ZIP et dossiers sont pris en charge.",31,168,0.36f,C_MUTED);
    }
    topTextContext = false;
}
static void drawMainBottom() {
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    musicNote(14,8,0.55f,C_CYAN); drawText("MUSIQUES TROUVÉES",31,7,0.37f,C_WHITE,216);
    char count[32]; snprintf(count,sizeof(count),"(%u)",(unsigned)tracks.size()); drawText(count,221,8,0.33f,C_CYAN);
    rect(10,28,300,1,C_CYAN);
    const int rows=5; if(selected<firstVisible) firstVisible=selected; if(selected>=firstVisible+rows) firstVisible=selected-rows+1;
    for(int row=0;row<rows;row++) {
        size_t i=firstVisible+(size_t)row; if(i>=tracks.size()) break;
        float y=33+row*27.0f;
        rect(12,y,276,24,i==selected?C_CYAN:C_PANEL);
        rect(12,y,i==selected?2:1,24,i==selected?C_CYAN:C_EDGE);
        musicNote(20,y+3,0.48f,i==selected?C_BG:C_CYAN);
        drawText(fitText(tracks[i].title,23),41,y+3,0.32f,i==selected?C_BG:C_WHITE,253,true);
        drawText(tracks[i].zipped?"ZIP":(uiLanguage.french?"DOS":"DIR"),258,y+5,0.23f,i==selected?C_BG:C_MUTED);
    }
    rect(17,172,136,30,C_PANEL2); rect(17,172,136,1,C_CYAN); rect(17,201,136,1,C_CYAN);
    rect(17,172,1,30,C_CYAN); rect(152,172,1,30,C_CYAN); rect(30,180,10,12,C_CYAN); rect(32,178,10,12,C_CYAN); drawText("COPIER",57,180,0.31f,C_WHITE);
    rect(167,172,136,30,C_PANEL2); rect(167,172,136,1,C_CYAN); rect(167,201,136,1,C_CYAN);
    rect(167,172,1,30,C_CYAN); rect(302,172,1,30,C_CYAN); rect(185,181,18,11,C_CYAN); rect(188,178,12,3,C_CYAN); drawText("DOSSIER",213,180,0.31f,C_WHITE);
    rect(10,211,300,1,C_EDGE);
    drawText("A : Choisir     Y : Écouter     B : Retour",16,218,0.24f,C_WHITE);
    bottomTextContext = false;
}
static void drawDestBottom() {
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    drawText("DOSSIERS DE DESTINATION",12,8,0.34f,C_WHITE);
    rect(10,31,300,1,C_EDGE);
    bool currentSelected=destSelected==0;
    rect(10,36,300,29,currentSelected?C_CYAN:C_PANEL2);
    rect(10,36,currentSelected?3:1,29,currentSelected?C_CYAN:C_EDGE);
    std::string currentLabel=(uiLanguage.french?"DOSSIER ACTUEL : ":"CURRENT FOLDER: ")+(destPath=="sdmc:/"?std::string(uiLanguage.french?"CARTE SD":"SD CARD"):leafName(destPath));
    drawText(fitText(currentLabel,31),20,41,0.31f,currentSelected?C_BG:C_WHITE);
    if(destScanBusy) drawText(destScanCancel.load()?(uiLanguage.french?"Annulation...":"Cancelling..."):(uiLanguage.french?"Recherche des dossiers...":"Scanning folders..."),20,82,0.34f,C_CYAN);
    const int rows=4;
    for(int row=0;row<rows;row++) {
        size_t i=destFirstVisible+(size_t)row; if(i>=destDirs.size()) break;
        float y=69+row*31.0f;
        bool isSelected=destSelected==i+1;
        rect(10,y,300,27,isSelected?C_PANEL2:C_PANEL);
        rect(10,y,isSelected?3:1,27,isSelected?C_CYAN:C_EDGE);
        drawText(fitText(destDirs[i].name,25),20,y+4,0.32f,isSelected?C_WHITE:C_MUTED,destDirs[i].hasMp3?262.0f:304.0f,true);
        if(destDirs[i].hasMp3) drawText("MP3",267,y+6,0.25f,C_GOLD);
    }
    rect(10,211,300,1,C_EDGE);
    drawText("A : ouvrir   X : choisir   B : retour",12,217,0.25f,C_MUTED);
    bottomTextContext = false;
}
static void drawCopyBottom() {
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(10,22,300,190,C_PANEL);
    if(confirmOverwrite) {
        drawText("CONFIRMATION",24,40,0.43f,C_GOLD);
        drawText("Le fichier existe déjà.",24,78,0.34f,C_WHITE);
        drawText("A  Écraser",24,122,0.40f,C_GREEN);
        drawText("B  Annuler",24,157,0.38f,C_MUTED);
    } else {
        drawText("NOM DE LA COPIE",24,40,0.43f,C_CYAN);
        drawText("A  Nom du thème.ogg",24,88,0.36f,C_GREEN);
        drawText("X  BGM.ogg",24,123,0.36f,C_WHITE);
        drawText("B  Retour au choix du dossier",24,166,0.30f,C_MUTED);
    }
    bottomTextContext = false;
}
static void drawCopyResult() {
    const bool success=copyResult==COPY_RESULT_SUCCESS;
    const bool cancelled=copyResult==COPY_RESULT_CANCELLED;
    const u32 accent=success?C_GREEN:(cancelled?C_GOLD:C_RED);
    const char *title=success?"COPIE RÉUSSIE":(cancelled?"COPIE ANNULÉE":"COPIE ÉCHOUÉE");

    topTextContext = true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    drawHeader("RÉSULTAT DE COPIE",success?"OK":"À VÉRIFIER");
    rect(16,52,368,174,C_PANEL); rect(16,52,2,174,accent); rect(382,52,2,174,accent);
    rect(28,65,344,43,accent);
    drawText(title,42,73,0.55f,C_BG);
    drawText("FICHIER :",31,121,0.31f,C_CYAN);
    drawText(fitText(leafName(pendingOutputPath),37),120,119,0.32f,C_WHITE);
    drawText("DOSSIER :",31,148,0.31f,C_CYAN);
    drawText(fitText(destPath,42),120,146,0.30f,C_WHITE);
    drawText(fitText(translateUiText(copyResultDetail),55),31,184,0.29f,success?C_GREEN:(cancelled?C_GOLD:C_WHITE));

    topTextContext = false;
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(10,22,300,190,C_PANEL); rect(10,22,300,3,accent);
    drawText(success?"AUDIO COPIÉ":"AUCUNE COPIE",24,39,0.45f,accent);
    drawText(fitText(leafName(pendingOutputPath),31),24,78,0.33f,C_WHITE);
    drawText("Destination :",24,111,0.30f,C_CYAN);
    drawText(fitText(destPath,34),24,134,0.30f,C_WHITE);
    drawText("Le résultat reste affiché jusqu'à validation.",24,171,0.27f,C_MUTED);
    rect(10,221,300,1,C_EDGE);
    drawText("A ou B : retour à la liste",31,225,0.29f,C_CYAN);
    bottomTextContext = false;
}
static void drawGuide() {
    topTextContext = true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    drawHeader("GUIDE RAPIDE","3 PAGES");
    rect(22,58,356,150,C_PANEL); rect(22,58,4,150,C_CYAN);
    static const char *titlesFr[]={"TROUVE TES MUSIQUES","ECOUTE AVANT DE COPIER","CHOISIS TA DESTINATION"};
    static const char *titlesEn[]={"FIND YOUR MUSIC","PREVIEW BEFORE COPYING","CHOOSE A DESTINATION"};
    static const char *linesFr[3][3]={
        {"Recherche SD:/themes et sous-dossiers", "archives ZIP ou dossiers extraits", "compatibles avec Anemone."},
        {"Choisis un theme dans la liste.", "Y lance ou arrete l'ecoute", "de l’aperçu BGM.ogg."},
        {"Haut/Bas choisit un dossier.", "A l'ouvre; X le selectionne.", "Les dossiers avec MP3 passent avant."}
    };
    static const char *linesEn[3][3]={
        {"Themes are searched in SD:/themes", "and subfolders, as ZIP archives", "or extracted Anemone folders."},
        {"Select a theme from the list.", "Press Y to start or stop the", "BGM.ogg preview."},
        {"Up/Down selects a folder.", "A opens it; X selects it.", "Folders with MP3 files come first."}
    };
    const char *const *titles=uiLanguage.french?titlesFr:titlesEn;
    const char *const (*lines)[3]=uiLanguage.french?linesFr:linesEn;
    drawText(titles[guidePage],39,78,0.43f,C_CYAN);
    for(int i=0;i<3;i++) drawText(lines[guidePage][i],39,111+i*22,0.38f,C_WHITE);
    char page[24]; snprintf(page,sizeof(page),uiLanguage.french?"PAGE %d / 3":"PAGE %d / 3",guidePage+1);
    drawText(page,39,182,0.28f,C_MUTED);
    topTextContext = false;
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(10,18,300,195,C_PANEL);
    drawText(uiLanguage.french?"COMMANDES":"CONTROLS",24,32,0.47f,C_WHITE);
    drawText(uiLanguage.french?"A  Valider / continuer / copier":"A  Confirm / continue / copy",24,72,0.36f,C_GREEN);
    drawText(uiLanguage.french?"B  Retour / annuler":"B  Back / cancel",24,105,0.38f,C_WHITE);
    if(guidePage==2) drawText(uiLanguage.french?"X  Choisir le dossier selectionne":"X  Choose selected folder",24,130,0.33f,C_CYAN);
    drawText(uiLanguage.french?"SELECT au demarrage : revoir le guide":"Hold SELECT at startup to replay guide",24,173,0.31f,C_MUTED);
    drawText(uiLanguage.french?"A  OK / suivant       B  retour":"A  OK / next       B  back",20,222,0.31f,C_CYAN);
    bottomTextContext = false;
}
static void drawLanguagePrompt() {
    topTextContext = true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    drawHeader(uiLanguage.french?"CHOIX DE LANGUE":"LANGUAGE",uiLanguage.french?"PREMIER LANCEMENT":"FIRST START");
    rect(22,58,356,150,C_PANEL); rect(22,58,4,150,C_CYAN);
    drawText(uiLanguage.french?"La langue detectee est le francais ?":"Is English your preferred language?",38,82,0.42f,C_WHITE);
    drawText(uiLanguage.french?"A : Oui":"A: Yes",38,120,0.42f,C_GREEN);
    drawText(uiLanguage.french?"B : Changer la langue":"B: Change language",38,153,0.38f,C_CYAN);
    drawText(uiLanguage.french?"Langues disponibles : francais et English.":"Available languages: English and French.",38,181,0.28f,C_MUTED);
    topTextContext = false;
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(10,18,300,195,C_PANEL);
    drawText(uiLanguage.french?"CHOIX INITIAL":"FIRST START",24,38,0.45f,C_WHITE);
    drawText(uiLanguage.french?"L'application ne change aucun reglage":"The app does not change system settings",24,83,0.30f,C_MUTED);
    drawText(uiLanguage.french?"de la console.":"on your console.",24,103,0.30f,C_MUTED);
    drawText(uiLanguage.french?"Choisis entre francais et English.":"Choose English or French.",24,137,0.30f,C_CYAN);
    drawText(uiLanguage.french?"A : confirmer   B : changer":"A: confirm   B: change",24,171,0.32f,C_WHITE);
    drawText(uiLanguage.french?"L'anglais peut contenir des erreurs.":"My English may contain mistakes.",24,193,0.27f,C_MUTED);
    bottomTextContext = false;
}
static void drawLoading() {
    topTextContext = true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    drawHeader("THEME MUSIC","DÉMARRAGE");
    rect(26,67,348,126,C_PANEL); rect(26,67,3,126,C_CYAN);
    musicNote(53,104,2.0f,C_CYAN);
    drawText("PRÉPARATION DE LA BIBLIOTHÈQUE",105,91,0.37f,C_CYAN);
    drawText("Recherche des BGM.ogg sur la carte SD",105,119,0.36f,C_WHITE);
    drawText("Les archives ZIP sont vérifiées sans extraction.",105,148,0.29f,C_MUTED);
    unsigned dots=(unsigned)((osGetTime()/350)%4);
    for(unsigned i=0;i<4;i++) circle(165+i*18,181,3.2f,i<=dots?C_CYAN:C_EDGE);

    topTextContext = false;
    bottomTextContext = true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(12,22,296,194,C_PANEL); rect(12,22,296,2,C_CYAN);
    drawText("CHARGEMENT",28,41,0.48f,C_WHITE);
    drawText("Analyse de SD:/themes et de ses dossiers",28,82,0.34f,C_MUTED);
    char count[48]; snprintf(count,sizeof(count),uiLanguage.french?"Éléments examinés : %lu":"Entries scanned: %lu",(unsigned long)scanEntriesVisited.load());
    drawText(count,28,111,0.36f,C_CYAN);
    rect(28,151,264,8,C_EDGE);
    unsigned phase=(unsigned)((osGetTime()/80)%24);
    rect(28+(phase<12?phase:23-phase)*11,151,44,8,C_CYAN);
    drawText("La liste s'affichera dès que l'analyse sera terminée.",28,182,0.28f,C_WHITE);
    bottomTextContext = false;
}
static void drawCopyProgress() {
    topTextContext=true;
    C2D_TargetClear(topTarget,C_BG); C2D_SceneBegin(topTarget);
    drawHeader("THEME MUSIC","EXTRACTOR");
    rect(16,52,368,174,C_PANEL);
    const unsigned phase=copyPhase.load();
    const unsigned percent=copyPercent.load();
    const char *phaseLabel=phase==1?(uiLanguage.french?"VÉRIFICATION OGG":"VERIFYING OGG"):phase==2?(uiLanguage.french?"VÉRIFICATION AUDIO":"VERIFYING AUDIO"):phase==3?(uiLanguage.french?"FINALISATION":"FINALIZING"):(uiLanguage.french?"COPIE EN COURS":"COPYING");
    drawText(phaseLabel,31,69,0.45f,C_CYAN);
    drawText(fitText(leafName(copyOutput),36),31,105,0.40f,C_WHITE);
    rect(31,157,338,12,C_EDGE);
    rect(31,157,338.0f*percent/100.0f,12,C_CYAN);
    drawText(std::to_string(percent)+"%",31,178,0.35f,C_WHITE);
    topTextContext=false; bottomTextContext=true;
    C2D_TargetClear(bottomTarget,C_BG); C2D_SceneBegin(bottomTarget);
    rect(10,22,300,190,C_PANEL);
    drawText(phase==3?(uiLanguage.french?"Finalisation en cours":"Finishing copy"):(copyCancelled.load()?(uiLanguage.french?"Annulation...":"Cancelling..."):(uiLanguage.french?"B : annuler":"B: cancel")),24,85,0.40f,C_WHITE);
    drawText(uiLanguage.french?"Copie temporaire sécurisée":"Staged file copy",24,130,0.32f,C_MUTED);
    bottomTextContext=false;
}
static void drawAll() {
    topTextContext = false;
    bottomTextContext = false;
    C2D_TextBufClear(textBuf);
    if(copyBusy) drawCopyProgress();
    else if(loadingVisible) drawLoading();
    else if(languagePromptVisible) drawLanguagePrompt();
    else if(guideVisible) drawGuide();
    else if(copyResult!=COPY_RESULT_NONE) drawCopyResult();
    else { drawTopScreen(); if(choosingFilename || confirmOverwrite) drawCopyBottom(); else if(selectingDestination) drawDestBottom(); else drawMainBottom(); }
}

static void finishGuide() {
    guideVisible=false; FILE *f=fopen(GUIDE_MARKER,"wb"); bool ok=false;
    if(f) { ok=fputc(1,f)!=EOF; if(fclose(f)!=0) ok=false; }
    guideSeen=ok;
    if(!ok) setToast(uiLanguage.french?"Guide non sauvegardé.":"Guide preference not saved.");
}
static void handleGuide(u32 keys) {
    if(keys&KEY_A) { if(guidePage<2) guidePage++; else finishGuide(); }
    if(keys&KEY_B) { if(guidePage>0) guidePage--; else finishGuide(); }
}
static void handleLanguagePrompt(u32 keys) {
    if(keys&KEY_B) shield_language_choice_toggle(&uiLanguage);
    if(keys&KEY_A) {
        uiLanguage.needs_confirmation=false;
        if(!shield_language_choice_save(&uiLanguage)) setToast(uiLanguage.french?"Langue non sauvegardée.":"Language preference not saved.",5000);
        languagePromptVisible=false;
        if(showGuideAfterScan) { guideVisible=true; guidePage=0; showGuideAfterScan=false; }
    }
}
static void handleMain(u32 keys) {
    touchPosition touch={};
    const bool touched=(keys&KEY_TOUCH)!=0;
    if(touched) hidTouchRead(&touch);
    const bool panelTouch=touched && touch.px>=10 && touch.px<310;
    if(copyResult!=COPY_RESULT_NONE) {
        if((keys&(KEY_A|KEY_B)) || (panelTouch && touch.py>=211)) copyResult=COPY_RESULT_NONE;
        return;
    }
    if(confirmOverwrite) {
        if(keys&KEY_A) overwriteCopy();
        else if((keys&KEY_B) || (panelTouch && touch.py>=146 && touch.py<187)) { confirmOverwrite=false; choosingFilename=true; }
        return;
    }
    if(choosingFilename) {
        if((keys&KEY_A) || (panelTouch && touch.py>=78 && touch.py<112)) beginCopy(true);
        else if((keys&KEY_X) || (panelTouch && touch.py>=113 && touch.py<148)) beginCopy(false);
        else if((keys&KEY_B) || (panelTouch && touch.py>=153 && touch.py<199)) { choosingFilename=false; selectingDestination=true; readDestDirs(); }
        return;
    }
    if(selectingDestination) {
        if(destScanBusy) { if(keys&KEY_B) destScanCancel=true; return; }
        if(panelTouch) {
            if(touch.py>=36 && touch.py<65) { if(destSelected==0) chooseDestination(); else { destSelected=0; destFirstVisible=0; } return; }
            if(touch.py>=69 && touch.py<192 && (touch.py-69)%31<27) {
                const size_t i=destFirstVisible+(touch.py-69)/31;
                if(i<destDirs.size()) { if(destSelected==i+1) { destPath=destDirs[i].path; readDestDirs(); } else destSelected=i+1; }
                return;
            }
        }
        if(keys&KEY_B) {
            if(destPath=="sdmc:/") { selectingDestination=false; }
            else { destPath=parentPath(destPath); readDestDirs(); }
            return;
        }
        if(keys&KEY_UP) {
            if(destSelected>0) destSelected--;
            if(destSelected==0) destFirstVisible=0;
            else if(destSelected-1<destFirstVisible) destFirstVisible=destSelected-1;
            return;
        }
        if(keys&KEY_DOWN) {
            if(destSelected<destDirs.size()) destSelected++;
            if(destSelected>0 && destSelected-1>=destFirstVisible+4) destFirstVisible=destSelected-4;
            return;
        }
        if(destSelected>0 && destSelected-1<destFirstVisible) destFirstVisible=destSelected-1;
        if(destSelected>0 && destSelected-1>=destFirstVisible+4) destFirstVisible=destSelected-4;
        if((keys&KEY_A) && destSelected>0 && destSelected-1<destDirs.size()) {
            destPath=destDirs[destSelected-1].path; readDestDirs(); return;
        }
        if(keys&KEY_X) {
            if(destSelected>0 && destSelected-1<destDirs.size()) {
                const std::string candidate=destDirs[destSelected-1].path;
                if(!isDir(candidate)) { setToast("Ce dossier n'est plus accessible."); return; }
                if(!shieldcopy::allowedOutput(joinPath(candidate,"BGM.ogg"))) { setToast("Les thèmes originaux sont protégés."); return; }
                destPath=candidate;
            }
            chooseDestination(); return;
        }
        return;
    }
    if(touched) {
        if(touch.py>=33 && touch.py<168 && (touch.py-33)%27<24 && touch.px>=12 && touch.px<288) {
            size_t row=(touch.py-33)/27, i=firstVisible+row;
            if(i<tracks.size() && i!=selected) { requestPreviewStop(); selected=i; }
        } else if(touch.py>=172 && touch.py<202 && tracks.size()>selected) {
            if((touch.px>=17 && touch.px<153) || (touch.px>=167 && touch.px<303)) { enterDestination(); return; }
        }
    }
    if(keys&KEY_X) { beginThemeScan(false); return; }
    if(keys&KEY_UP && selected>0) { selected--; requestPreviewStop(); }
    if(keys&KEY_DOWN && selected+1<tracks.size()) { selected++; requestPreviewStop(); }
    if(keys&KEY_B) { requestPreviewStop(); return; }
    if((keys&KEY_Y) && selected<tracks.size()) { if(previewing) requestPreviewStop(); else startPreview(tracks[selected]); }
    if((keys&KEY_A) && selected<tracks.size()) enterDestination();
}
int main() {
    gfxInitDefault();
    hidScanInput();
    const bool forceLanguageSelection=(hidKeysHeld()&KEY_X)!=0;
    hidSetRepeatParameters(20,5);
    const bool review=(hidKeysHeld()&KEY_SELECT)!=0;
    // Citro2D renders to both framebuffers. consoleInit(GFX_BOTTOM, ...) changes
    // the bottom screen's pixel format for the debug console and can corrupt
    // subsequent GPU output there, so keep both screens in the default BGR8 mode.
    gfxSetScreenFormat(GFX_TOP,GSP_BGR8_OES);
    gfxSetScreenFormat(GFX_BOTTOM,GSP_BGR8_OES);
    if(!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) { gfxExit(); return 1; }
    if(!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) { C3D_Fini(); gfxExit(); return 1; }
    C2D_Prepare(); topTarget=C2D_CreateScreenTarget(GFX_TOP,GFX_LEFT); bottomTarget=C2D_CreateScreenTarget(GFX_BOTTOM,GFX_LEFT); textBuf=C2D_TextBufNew(8192);
    if(!topTarget || !bottomTarget || !textBuf) { if(textBuf) C2D_TextBufDelete(textBuf); C2D_Fini(); C3D_Fini(); gfxExit(); return 1; }
    uiFont=C2D_FontLoadSystem(CFG_REGION_EUR);
    if(uiFont) C2D_FontSetFilter(uiFont,GPU_LINEAR,GPU_LINEAR);
    mkdir("sdmc:/3ds",0777); mkdir(APP_DIR,0777); mkdir(THEMES_DIR,0777);
    ndspInitialized=R_SUCCEEDED(ndspInit()); audioReady=ndspInitialized; if(audioReady) ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    if(audioReady) for(int i=0;i<AUDIO_BUFFERS;i++) { audioMemory[i]=(s16*)linearAlloc(AUDIO_SAMPLES*2*sizeof(s16)); memset(&audioWaves[i],0,sizeof(audioWaves[i])); if(!audioMemory[i]) { audioReady=false; break; } }
    if(!audioReady) for(int i=0;i<AUDIO_BUFFERS;i++) { if(audioMemory[i]) linearFree(audioMemory[i]); audioMemory[i]=nullptr; }
    FILE *marker=fopen(GUIDE_MARKER,"rb"); guideSeen=marker!=nullptr; if(marker) fclose(marker);
    const bool cfguReady=R_SUCCEEDED(cfguInit());
    shield_language_choice_load(&uiLanguage,"sdmc:/3ds/ShieldThemeAudio/ui-language.dat",cfguReady);
    if(cfguReady) cfguExit();
    showGuideAfterScan=!guideSeen || review || forceLanguageSelection;
    languagePromptAfterScan=forceLanguageSelection || uiLanguage.needs_confirmation;
    recoverCopy();
    beginThemeScan(showGuideAfterScan);
    u64 lastFrame=0;
    while(aptMainLoop() && running) {
        hidScanInput(); u32 keys=hidKeysDown() | (hidKeysDownRepeat() & (KEY_UP|KEY_DOWN));
        if(copyBusy) { if((keys&(KEY_B|KEY_START)) && copyPhase.load()!=3) copyCancelled=true; finishCopy(); }
        else if(keys&KEY_START) running=false;
        else if(loadingVisible) finishThemeScan();
        else if(languagePromptVisible) handleLanguagePrompt(keys);
        else if(guideVisible) handleGuide(keys);
        else handleMain(keys);
        pumpPreview(); pumpDestScan();
        if(!loadingVisible && !guideVisible && !languagePromptVisible && !copyBusy && copyResult==COPY_RESULT_NONE && !recoveryNotice.empty()) {
            pendingOutputPath=recoveryPath; destPath=parentPath(recoveryPath);
            showCopyResult(COPY_RESULT_CANCELLED,recoveryNotice.c_str()); recoveryNotice.clear();
        }
        const u64 now=osGetTime();
        const u64 interval=(loadingVisible || copyBusy || previewing || destScanBusy)?33:100;
        if(keys || !lastFrame || now-lastFrame>=interval) {
            if(C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) { drawAll(); C2D_Flush(); C3D_FrameEnd(0); lastFrame=now; }
        }
        gspWaitForVBlank();
    }
    scanCancelled=true; copyCancelled=true; destScanCancel=true; requestPreviewStop();
    if(destScanThread) { threadJoin(destScanThread,U64_MAX); threadFree(destScanThread); }
    if(scanWorkerThread) { threadJoin(scanWorkerThread,U64_MAX); threadFree(scanWorkerThread); }
    if(copyWorkerThread) { threadJoin(copyWorkerThread,U64_MAX); threadFree(copyWorkerThread); }
    stopPreview(); for(int i=0;i<AUDIO_BUFFERS;i++) if(audioMemory[i]) linearFree(audioMemory[i]);
    if(ndspInitialized) ndspExit();
    C2D_TextBufDelete(textBuf);
    if(uiFont) C2D_FontFree(uiFont);
    C2D_Fini(); C3D_Fini(); gfxExit(); return 0;
}
