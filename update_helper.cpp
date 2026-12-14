// hDesktopUpdateHelper: what hDesktop starts when its VERSION file on GitHub is newer than it is. It looks for that release,
// asks whether to download it, downloads the package for this system with its progress shown, compares its SHA-256 with the
// one GitHub gives for it, installs it with pkgman when the user says so, and then offers to restart hDesktop.
//
//     hDesktopUpdateHelper <new version> <running version>          (v1.4.2 v1.4.1)
//
// A program of its own so that none of this happens inside the one that draws the dock with OpenGL. hDesktop runs a copy of
// it from the cache folder, as the installed one is replaced along with the rest of the package.
#include <Alert.h>
#include <ScrollView.h>
#include <TextView.h>
#include <Url.h>
#include <Font.h>
#include <strings.h>
#include <Application.h>
#include <Button.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Json.h>
#include <LayoutBuilder.h>
#include <Path.h>
#include <Roster.h>
#include <StatusBar.h>
#include <String.h>
#include <StringView.h>
#include <Window.h>

#include <curl/curl.h>

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

#include "update_helper.h"

#ifdef HD_VITRUVIAN
// Here the packages are .deb files that apt installs, and only "Get Themes" comes this way (updates come with Ablyss Package
// Manager). The themes' package has a release of its own.
#define HDESKTOP_UPDATE_INSTALLER "apt"
#define HDESKTOP_UPDATE_PKGMAN "/usr/bin/pkexec /usr/bin/apt-get install -y"
#define HDESKTOP_UPDATE_APP "/system/apps/hdesktop"
#define ICON_THEMES_RELEASE "https://api.github.com/repos/ablyssx74/hdesktop/releases/tags/vitruvian-icon-themes-2"
#define ICON_THEMES_DOWNLOADS "https://github.com/ablyssx74/hdesktop/releases/download/vitruvian-icon-themes-"
#else
#define HDESKTOP_UPDATE_INSTALLER "pkgman"
#endif

// (a test build may point these elsewhere)
#ifndef HDESKTOP_UPDATE_RELEASES
#define HDESKTOP_UPDATE_RELEASES "https://api.github.com/repos/ablyssx74/hdesktop/releases/tags/"
#define HDESKTOP_UPDATE_DOWNLOADS "https://github.com/ablyssx74/hdesktop/releases/download/"
#define HDESKTOP_UPDATE_PROTOCOLS "https"
#endif
#ifndef HDESKTOP_UPDATE_PKGMAN
#define HDESKTOP_UPDATE_PKGMAN "pkgman install -y"
#endif
#ifndef HDESKTOP_UPDATE_APP
#define HDESKTOP_UPDATE_APP "/boot/system/apps/hdesktop"
#endif

static const char* const kDockSignature = "application/x-vnd.hdesktop";

// "Get Themes" in either program (--themes): the icon theme package, from a release of its own in hDesktop's repository.
#ifndef ICON_THEMES_RELEASE
#define ICON_THEMES_RELEASE "https://api.github.com/repos/ablyssx74/hdesktop/releases/tags/icon-themes-1"
#define ICON_THEMES_DOWNLOADS "https://github.com/ablyssx74/hdesktop/releases/download/icon-themes-"
#endif
static bool sThemes = false;

struct Package {
    std::string name, url, hash;
    int64 size = 0;
};

// ---- GitHub ----

static CURL* Request(const char* url) {
    CURL* curl = curl_easy_init();
    if (curl == nullptr) return nullptr;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "hdesktop");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, HDESKTOP_UPDATE_PROTOCOLS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, HDESKTOP_UPDATE_PROTOCOLS);
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
    // (given up when next to nothing arrives for half a minute)
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 10L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    return curl;
}

static size_t ToString(char* data, size_t size, size_t count, void* into) {
    std::string* text = static_cast<std::string*>(into);
    if (text->size() + size * count > 4 * 1024 * 1024) return 0;
    text->append(data, size * count);
    return size * count;
}

// ---- what changed ----

// The notes of the release, as plain text (set by AskForRelease), and the page of the release on GitHub.
static std::string sNotes;
static std::string sReleasePage;

static std::string TrimmedLine(std::string line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
    size_t start = 0;
    while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
    return line.substr(start);
}

// The release's description (markdown) as the window shows it: the notes of this version only (up to the notes of the earlier
// ones, "Tested", "Install" and the like), as plain text with bullets.
static std::string NotesFromBody(const std::string& body) {
    std::vector<std::string> lines;
    for (size_t at = 0; at <= body.size();) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        lines.push_back(TrimmedLine(body.substr(at, end - at)));
        at = end + 1;
    }
    size_t first = 0;
    for (size_t i = 0; i < lines.size(); ++i) {       // (after "What's new", when the notes have that heading)
        if (strncasecmp(lines[i].c_str(), "## what", 7) == 0) { first = i + 1; break; }
    }
    std::string out;
    for (size_t i = first; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (i == first && first == 0 && !line.empty() && line[0] == '#' && line.compare(0, 2, "##") != 0) continue;   // (the title)
        if (strncmp(line.c_str(), "Since ", 6) == 0) break;
        if (strncmp(line.c_str(), "## ", 3) == 0) {
            const char* name = line.c_str() + 3;
            if (strncasecmp(name, "Tested", 6) == 0 || strncasecmp(name, "Install", 7) == 0
                || strncasecmp(name, "Packages", 8) == 0 || strncasecmp(name, "Checksums", 9) == 0) break;
        }
        std::string text = line;
        while (!text.empty() && text[0] == '#') text.erase(0, 1);
        if (!text.empty() && text[0] == ' ' && line[0] == '#') text.erase(0, 1);
        if (text.compare(0, 2, "- ") == 0 || text.compare(0, 2, "* ") == 0) text = std::string("\xE2\x80\xA2 ") + text.substr(2);
        // (plain text: no **bold**, `code` or [text](address))
        std::string plain;
        for (size_t k = 0; k < text.size(); ++k) {
            if (text.compare(k, 2, "**") == 0) { ++k; continue; }
            if (text[k] == '`') continue;
            if (text[k] == '[') {
                const size_t close = text.find("](", k);
                const size_t paren = close == std::string::npos ? close : text.find(')', close);
                if (paren != std::string::npos) {
                    plain += text.substr(k + 1, close - k - 1);
                    k = paren;
                    continue;
                }
            }
            plain += text[k];
        }
        if (plain.empty() && (out.empty() || out.compare(out.size() - 2, 2, "\n\n") == 0)) continue;   // (no blank run)
        out += plain;
        out += '\n';
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    if (out.size() > 8000) {
        out.resize(8000);
        out += "\n\xE2\x80\xA6";
    }
    return out;
}

// "What changed": the question a newer version asks, with the notes of the release in a box. Not now, Download, or the release's
// page on GitHub.
class QuestionWindow : public BWindow {
public:
    QuestionWindow(const char* title, const std::string& headline, const std::string& detail, const std::string& notes,
            const std::string& installs, BMessenger answer, uint32 answerWhat)
        : BWindow(BRect(0, 0, 520, 300), title, B_TITLED_WINDOW,
            B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE | B_ASYNCHRONOUS_CONTROLS),
          fAnswer(answer), fWhat(answer.IsValid() ? answerWhat : 0) {
        BStringView* head = new BStringView("headline", headline.c_str());
        BFont bold(be_bold_font);
        head->SetFont(&bold);
        BStringView* info = new BStringView("detail", detail.c_str());
        info->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
        BTextView* text = new BTextView("notes");
        text->SetText(notes.c_str());
        text->MakeEditable(false);
        text->SetWordWrap(true);
        text->SetStylable(false);
        text->SetViewUIColor(B_DOCUMENT_BACKGROUND_COLOR);
        text->SetFontAndColor(be_plain_font, B_FONT_ALL, nullptr);
        text->SetInsets(8, 6, 8, 6);
        BScrollView* scroll = new BScrollView("notes scroll", text, 0, false, true);
        scroll->SetExplicitMinSize(BSize(480, 150));
        scroll->SetExplicitPreferredSize(BSize(520, 220));
        BStringView* what = new BStringView("what", notes.empty() ? "" : "What changed:");
        BStringView* does = new BStringView("installs", installs.c_str());
        does->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
        does->SetTruncation(B_TRUNCATE_END);
        fPage = new BButton("page", "Show on GitHub", new BMessage(kMsgPage));
        fPage->SetEnabled(!sReleasePage.empty());
        BButton* later = new BButton("later", "Not now", new BMessage(kMsgLater));
        BButton* download = new BButton("download", "Download", new BMessage(kMsgDownload));
        download->MakeDefault(true);
        BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
            .SetInsets(14, 14, 14, 14)
            .Add(head)
            .Add(info)
            .Add(what)
            .Add(scroll, 10.0f)
            .Add(does)
            .AddGroup(B_HORIZONTAL, 8)
                .Add(fPage)
                .AddGlue()
                .Add(later)
                .Add(download)
                .End()
            .End();
        if (notes.empty()) {
            what->Hide();
            scroll->Hide();
        }
        CenterOnScreen();
    }

    void MessageReceived(BMessage* message) override {
        switch (message->what) {
            case kMsgPage: {
                BUrl page(sReleasePage.c_str(), true);
                page.OpenWithPreferredApplication();
                break;
            }
            case kMsgLater:
                PostMessage(B_QUIT_REQUESTED);
                break;
            case kMsgDownload: {
                BMessage answer(fWhat);
                answer.AddInt32("which", 1);
                fAnswered = true;
                fAnswer.SendMessage(&answer);
                Hide();
                Quit();
                break;
            }
            default:
                BWindow::MessageReceived(message);
        }
    }

    bool QuitRequested() override {
        if (!fAnswered) be_app->PostMessage(B_QUIT_REQUESTED);
        return true;
    }

private:
    enum { kMsgPage = 'qwpg', kMsgLater = 'qwlt', kMsgDownload = 'qwdl' };
    BMessenger fAnswer;
    uint32 fWhat;
    bool fAnswered = false;
    BButton* fPage;
};

// The package of that version for this system among the files of a release: its name, address and checksum.
static bool FindPackage(const std::string& answer, const std::string& version, Package& package) {
#if defined(__i386__)
    const char* ending = "-x86_gcc2.hpkg";
#elif defined(__x86_64__)
    const char* ending = "-x86_64.hpkg";
#else
    const char* ending = "-unknown.hpkg";
#endif
    BString start("hdesktop-");
    start << version.c_str() << "-";
    if (sThemes) {
#ifdef HD_VITRUVIAN
        start = "snaketracker-icon-themes_";
        ending = "_all.deb";
#else
        start = "snake_icon_themes-";
        ending = "-any.hpkg";
#endif
    }
    BMessage release, assets, asset;
    if (BPrivate::BJson::Parse(answer.c_str(), release) != B_OK || release.GetBool("draft", false)
        || release.GetBool("prerelease", false) || release.FindMessage("assets", &assets) != B_OK) return false;
    BString body, page;
    release.FindString("body", &body);
    sNotes = NotesFromBody(body.String());
    if (release.FindString("html_url", &page) == B_OK && page.IStartsWith("https://github.com/")) sReleasePage = page.String();
    for (int32 i = 0; assets.FindMessage(std::to_string(i).c_str(), &asset) == B_OK; ++i) {
        BString file, address, digest;
        if (asset.FindString("name", &file) != B_OK || asset.FindString("browser_download_url", &address) != B_OK) continue;
        if (!file.StartsWith(start) || !file.EndsWith(ending) || file.FindFirst('/') >= 0 || file.FindFirst('\'') >= 0) continue;
        // only from hDesktop's own releases (GitHub writes the name there as hDesktop)
        if (!address.IStartsWith(sThemes ? ICON_THEMES_DOWNLOADS : HDESKTOP_UPDATE_DOWNLOADS)) continue;
        asset.FindString("digest", &digest);
        if (digest.StartsWith("sha256:")) digest.Remove(0, 7);
        else digest = "";
        package.name = file.String();
        package.url = address.String();
        package.hash = digest.ToLower().String();
        {
            double size = 0;
            int64 whole = 0;
            if (asset.FindInt64("size", &whole) == B_OK) package.size = whole;
            else if (asset.FindDouble("size", &size) == B_OK) package.size = (int64)size;
        }
        return true;
    }
    return false;
}

// Asks for the release of that version. false: GitHub cannot be reached, or there is no such release (yet), or it holds no
// package for this system.
static bool AskForRelease(const std::string& version, Package& package) {
    std::string answer;
    long code = 0;
    CURL* curl = Request(sThemes ? ICON_THEMES_RELEASE : (std::string(HDESKTOP_UPDATE_RELEASES) + "v" + version).c_str());
    if (curl == nullptr) return false;
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ToString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &answer);
    const CURLcode result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK || code != 200) {
        fprintf(stderr, "[hdesktop update] release v%s: %s, HTTP %ld\n", version.c_str(), curl_easy_strerror(result), code);
        return false;
    }
    if (!FindPackage(answer, version, package)) {
        fprintf(stderr, "[hdesktop update] release v%s holds no package for this system\n", version.c_str());
        return false;
    }
    return true;
}

// ---- the window ----

class UpdateWindow : public BWindow {
    enum {
        kMsgStatus    = 'udst',
        kMsgFile      = 'udfi',
        kMsgProgress  = 'udpr',
        kMsgVerified  = 'udok',
        kMsgMismatch  = 'udbd',
        kMsgFailed    = 'udfl',
        kMsgInstalled = 'uddn',
        kMsgInstall   = 'udin',
        kMsgRetry     = 'udre',
        kMsgRestart   = 'udrs'
    };

public:
    UpdateWindow(const Package& package)
        : BWindow(BRect(0, 0, 520, 200), sThemes ? "Icon Themes" : "hDesktop Update", B_TITLED_WINDOW,
            B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE),
          fPackage(package) {
        fStatus = new BStringView("status", "");
        fFile = new BStringView("file", "");
        fBar = new BStatusBar("progress");
        fBar->SetMaxValue(100.0f);
        BStringView* title = new BStringView("title", "SHA-256 checksum");
        fExpected = new BStringView("expected", "");
        fActual = new BStringView("actual", "");
        fResult = new BStringView("result", " ");
        BFont fixed(be_fixed_font);
        fixed.SetSize(be_plain_font->Size() * 0.9f);
        fExpected->SetFont(&fixed);
        fActual->SetFont(&fixed);
        const float hashWidth = fixed.StringWidth("Downloaded: ") + fixed.StringWidth("0") * 64 + 8;
        fExpected->SetExplicitMinSize(BSize(hashWidth, B_SIZE_UNSET));
        for (BStringView* line : { fStatus, fFile, fResult }) {
            line->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
            line->SetTruncation(B_TRUNCATE_END);     // (a long line of pkgman's does not widen the window)
            line->SetExplicitMinSize(BSize(hashWidth, B_SIZE_UNSET));
        }
        fRetry = new BButton("retry", "Try again", new BMessage(kMsgRetry));
        fInstall = new BButton("install", "Install", new BMessage(kMsgInstall));
        fRestart = new BButton("restart", "Restart hDesktop", new BMessage(kMsgRestart));
        fClose = new BButton("close", "Cancel", new BMessage(B_QUIT_REQUESTED));
        BLayoutBuilder::Group<>(this, B_VERTICAL, 6)
            .SetInsets(14, 12, 14, 12)
            .Add(fStatus)
            .Add(fFile)
            .Add(fBar)
            .AddStrut(4)
            .Add(title)
            .Add(fExpected)
            .Add(fActual)
            .Add(fResult)
            .AddStrut(6)
            .AddGroup(B_HORIZONTAL, 8)
                .AddGlue()
                .Add(fRetry)
                .Add(fInstall)
                .Add(fRestart)
                .Add(fClose)
            .End();
        fRetry->Hide();
        fRestart->Hide();
        CenterOnScreen();
        StartDownload();
    }

    bool QuitRequested() override {
        if (fBusy) return false;      // (pkgman or the restart is at work)
        fCancel = true;
        Wait();
        return true;
    }

    void MessageReceived(BMessage* message) override {
        const char* text = "";
        message->FindString("text", &text);
        switch (message->what) {
            case B_SILENT_RELAUNCH:
                Activate();
                break;
            case kMsgStatus:
                fStatus->SetText(text);
                break;
            case kMsgFile:
                fFile->SetText(text);
                break;
            case kMsgProgress: {
                int64 done = 0, total = 0;
                if (message->FindInt64("done", &done) != B_OK || message->FindInt64("total", &total) != B_OK || total <= 0) break;
                char amount[64];
                snprintf(amount, sizeof(amount), "%.1f of %.1f KiB", done / 1024.0, total / 1024.0);
                fBar->SetTo(done * 100.0f / total, amount);
                break;
            }
            case kMsgVerified:
            case kMsgMismatch: {
                const char* actual = "";
                message->FindString("actual", &actual);
                fExpected->SetText((std::string("Expected:   ") + fPackage.hash).c_str());
                fActual->SetText((std::string("Downloaded: ") + actual).c_str());
                if (message->what == kMsgVerified) {
                    fPath = text;
                    fStatus->SetText("Downloaded. Nothing is installed until you press Install.");
                    fResult->SetHighUIColor(B_SUCCESS_COLOR);
                    fResult->SetText("The checksum matches: the file is the one in the release.");
                    fInstall->SetEnabled(true);
                } else {
                    fStatus->SetText("The download was not accepted.");
                    fResult->SetHighUIColor(B_FAILURE_COLOR);
                    fResult->SetText("The checksum does NOT match. The file was thrown away.");
                    if (fRetry->IsHidden(fRetry)) fRetry->Show();
                }
                fClose->SetLabel("Close");
                break;
            }
            case kMsgFailed:
                fBusy = false;
                fStatus->SetText(text);
                fStatus->SetToolTip(text);
                fClose->SetLabel("Close");
                fClose->SetEnabled(true);
                if (!fRestart->IsHidden(fRestart)) fRestart->SetEnabled(true);
                else if (!fPath.empty()) fInstall->SetEnabled(true);     // the installation failed: it can be tried again
                else if (fRetry->IsHidden(fRetry)) fRetry->Show();
                break;
            case kMsgInstalled:
                fBusy = false;
                if (sThemes) {
                    fStatus->SetText("Installed. Choose a theme under \"Icon theme\" in the settings.");
                    fInstall->Hide();
                    fClose->SetLabel("Close");
                    fClose->SetEnabled(true);
                    // (the programs read the list of themes again)
                    const char* const programs[] = { "application/x-vnd.Be-TRAK", "application/x-vnd.hdesktop" };
                    for (const char* program : programs) {
                        BMessenger messenger(program);
                        BMessage changed('SnIt');
                        if (messenger.IsValid()) messenger.SendMessage(&changed, static_cast<BHandler*>(nullptr), 500000);
                    }
                    break;
                }
                fStatus->SetText("Installed. Restart hDesktop to use the new version.");
                fInstall->Hide();
                fRestart->Show();
                fClose->SetLabel("Later");
                fClose->SetEnabled(true);
                break;
            case kMsgInstall:
                if (fPath.empty()) break;
                Wait();
                fBusy = true;
                fInstall->SetEnabled(false);
                fClose->SetEnabled(false);
                fStatus->SetText("Installing with " HDESKTOP_UPDATE_INSTALLER B_UTF8_ELLIPSIS);
                Start(_Install);
                break;
            case kMsgRestart:
                Wait();
                fBusy = true;
                fRestart->SetEnabled(false);
                fClose->SetEnabled(false);
                fStatus->SetText("Restarting hDesktop" B_UTF8_ELLIPSIS);
                Start(_Restart);
                break;
            case kMsgRetry:
                Wait();
                StartDownload();
                break;
            default:
                BWindow::MessageReceived(message);
        }
    }

private:
    void StartDownload() {
        fPath.clear();
        fCancel = false;
        fInstall->SetEnabled(false);
        if (!fRetry->IsHidden(fRetry)) fRetry->Hide();
        fClose->SetLabel("Cancel");
        fBar->Reset();
        fBar->SetMaxValue(100.0f);
        fStatus->SetText("Downloading" B_UTF8_ELLIPSIS);
        fFile->SetText(fPackage.name.c_str());
        fResult->SetText(" ");
        fExpected->SetText((std::string("Expected:   ") + (fPackage.hash.empty() ? "-" : fPackage.hash)).c_str());
        fActual->SetText("Downloaded: -");
        Start(_Download);
    }

    void Start(thread_func function) {
        fThread = spawn_thread(function, "hdesktop update", B_NORMAL_PRIORITY, this);
        if (fThread >= 0) resume_thread(fThread);
    }

    void Wait() {
        if (fThread >= 0) {
            status_t result;
            wait_for_thread(fThread, &result);
            fThread = -1;
        }
    }

    // ---- what the threads do (they speak to the window only through messages) ----
    void Say(uint32 what, const char* text) {
        BMessage message(what);
        message.AddString("text", text);
        BMessenger(this).SendMessage(&message, static_cast<BHandler*>(nullptr), 500000);
    }

    static size_t _ToFile(char* data, size_t size, size_t count, void* into) {
        return fwrite(data, size, count, static_cast<FILE*>(into));
    }

    static int _Progress(void* data, curl_off_t total, curl_off_t done, curl_off_t, curl_off_t) {
        UpdateWindow* window = static_cast<UpdateWindow*>(data);
        const bigtime_t now = system_time();
        if (done > 0 && total > 0 && (now - window->fLastProgress > 100000 || done == total)) {
            window->fLastProgress = now;
            BMessage message(kMsgProgress);
            message.AddInt64("done", done);
            message.AddInt64("total", total);
            BMessenger(window).SendMessage(&message, static_cast<BHandler*>(nullptr), 100000);
        }
        return window->fCancel ? 1 : 0;
    }

    static std::string Sha256(const std::string& path) {
        // (the path is made here, from a name that holds no quote)
        const std::string command = "sha256sum '" + path + "' 2>/dev/null";
        char line[256] = "";
        FILE* pipe = popen(command.c_str(), "r");
        if (pipe == nullptr) return "";
        if (fgets(line, sizeof(line), pipe) == nullptr) line[0] = '\0';
        pclose(pipe);
        const std::string text(line);
        return text.size() > 64 && text[64] == ' ' ? text.substr(0, 64) : "";
    }

    static int32 _Download(void* data) {
        static_cast<UpdateWindow*>(data)->Download();
        return 0;
    }

    void Download() {
        if (fPackage.hash.size() != 64) {
            Say(kMsgFailed, "GitHub gives no checksum for the package: it was not downloaded.");
            return;
        }
        BPath folder;
        if (find_directory(B_USER_CACHE_DIRECTORY, &folder) != B_OK || folder.Append("hdesktop") != B_OK
            || create_directory(folder.Path(), 0755) != B_OK || strchr(folder.Path(), '\'') != nullptr) {
            Say(kMsgFailed, "There is no folder to download into.");
            return;
        }
        const std::string path = std::string(folder.Path()) + "/" + fPackage.name;
        const std::string part = path + ".part";
        FILE* file = fopen(part.c_str(), "wb");
        if (file == nullptr) {
            Say(kMsgFailed, "The file could not be made.");
            return;
        }
        CURL* curl = Request(fPackage.url.c_str());
        CURLcode result = CURLE_FAILED_INIT;
        long code = 0;
        if (curl != nullptr) {
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _ToFile);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
            curl_easy_setopt(curl, CURLOPT_MAXFILESIZE, 64L * 1024 * 1024);
            curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _Progress);
            curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
            result = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            curl_easy_cleanup(curl);
        }
        const bool written = fclose(file) == 0;
        if (fCancel || result != CURLE_OK || code != 200 || !written) {
            unlink(part.c_str());
            if (!fCancel) {
                const std::string text = std::string("The download failed: ")
                    + (result != CURLE_OK ? curl_easy_strerror(result) : "the file could not be fetched or written");
                Say(kMsgFailed, text.c_str());
            }
            return;
        }

        Say(kMsgStatus, "Checking the checksum" B_UTF8_ELLIPSIS);
        const std::string actual = Sha256(part);
        const bool good = actual == fPackage.hash && rename(part.c_str(), path.c_str()) == 0;
        if (!good) unlink(part.c_str());
        BMessage done(good ? kMsgVerified : kMsgMismatch);
        done.AddString("text", path.c_str());
        done.AddString("actual", actual.empty() ? "(could not be worked out)" : actual.c_str());
        BMessenger(this).SendMessage(&done, static_cast<BHandler*>(nullptr), 500000);
    }

    static int32 _Install(void* data) {
        static_cast<UpdateWindow*>(data)->Install();
        return 0;
    }

    void Install() {
        const std::string path = fPath;
        // (it may have lain there a while)
        if (Sha256(path) != fPackage.hash) {
            Say(kMsgFailed, "The file has changed since it was checked: it was not installed.");
            return;
        }
        // (nothing to read from: should pkgman have a question, it fails instead of waiting for an answer)
        const std::string command = std::string(HDESKTOP_UPDATE_PKGMAN) + " '" + path + "' 2>&1 </dev/null";
        FILE* pipe = popen(command.c_str(), "r");
        if (pipe == nullptr) {
            Say(kMsgFailed, HDESKTOP_UPDATE_INSTALLER " could not be started.");
            return;
        }
        char line[512];
        std::string last;
        while (fgets(line, sizeof(line), pipe) != nullptr) {
            BString text(line);
            text.RemoveSet("\r\n");
            text.Trim();
            if (text.Length() > 0) {
                last = text.String();
                Say(kMsgFile, text.String());
            }
        }
        const int status = pclose(pipe);
        if (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            unlink(path.c_str());        // (pkgman has its own copy)
            Say(kMsgInstalled, "");
        } else {
            const std::string text = HDESKTOP_UPDATE_INSTALLER " could not install it: " + last;
            Say(kMsgFailed, text.c_str());
        }
    }

    static int32 _Restart(void* data) {
        static_cast<UpdateWindow*>(data)->Restart();
        return 0;
    }

    // Asks the running hDesktop to quit (it puts the Deskbar back on its way out), waits for it and starts the new one.
    void Restart() {
        const team_id running = be_roster->TeamFor(kDockSignature);
        if (running >= 0) {
            status_t error = B_OK;
            BMessenger dock(kDockSignature, running, &error);
            if (error == B_OK) dock.SendMessage(B_QUIT_REQUESTED);
            team_info info;
            const bigtime_t until = system_time() + 15000000;
            while (get_team_info(running, &info) == B_OK) {
                if (system_time() > until) {
                    Say(kMsgFailed, "hDesktop did not quit. Quit it and start it again to use the new version.");
                    return;
                }
                snooze(200000);
            }
            snooze(500000);
        }
        entry_ref ref;
        if (get_ref_for_path(HDESKTOP_UPDATE_APP, &ref) != B_OK || be_roster->Launch(&ref) != B_OK) {
            Say(kMsgFailed, "hDesktop could not be started. Start it from the Applications menu.");
            return;
        }
        fBusy = false;
        PostMessage(B_QUIT_REQUESTED);
    }

    BStringView *fStatus, *fFile, *fExpected, *fActual, *fResult;
    BStatusBar* fBar;
    BButton *fRetry, *fInstall, *fRestart, *fClose;
    const Package fPackage;
    std::string fPath;               // of the package that has been checked
    std::atomic<bool> fCancel { false };
    std::atomic<bool> fBusy { false };
    bigtime_t fLastProgress = 0;
    thread_id fThread = -1;
};

// ---- the application ----

class UpdateApp : public BApplication {
    enum { kMsgAnswer = 'udan' };

public:
    UpdateApp(const std::string& version, const std::string& running, const Package& package)
        : BApplication(HDESKTOP_UPDATE_HELPER_SIGNATURE), fVersion(version), fRunning(running), fPackage(package) {}

    void ReadyToRun() override {
        if (!sThemes) {
        const std::string title = "hDesktop Update";
        std::string detail = "hDesktop " + fVersion;
        if (!fRunning.empty()) detail += " is ready. You have " + fRunning + ".";
        else detail += " is ready.";
        int64 total = fPackage.size;
        char size[48] = "";
        if (total > 0) snprintf(size, sizeof(size), " (%.1f MiB)", total / 1048576.0);
        std::string installs = std::string("Downloads the package for this system") + size + "; the checksum is checked, and it is installed only when you say so.";
        QuestionWindow* question = new QuestionWindow(title.c_str(), "A newer version of hDesktop is available",
            detail, sNotes, installs, BMessenger(this), kMsgAnswer);
        question->Show();
            return;
        }
        BString question;
        if (sThemes) {
            question << "Download the icon themes (Nuvola, Crystal, IcOsX, Gartoon, McClintock, zuMi and Kids) from hDesktop's releases on GitHub?\n\n"
                "The checksum is checked, and the package is installed only when you say so.";
        } else {
        question << "A newer version of hDesktop is available: " << fVersion.c_str();
        if (!fRunning.empty()) question << " (this is " << fRunning.c_str() << ")";
        question << ".\n\nDownload it from hDesktop's releases on GitHub? Its checksum is checked, and it is installed only "
            "when you say so.";
        }
        BAlert* alert = new BAlert(sThemes ? "Icon Themes" : "hDesktop Update", question.String(), "Not now", "Download", nullptr, B_WIDTH_AS_USUAL,
            B_INFO_ALERT);
        alert->SetShortcut(0, B_ESCAPE);
        alert->Go(new BInvoker(new BMessage(kMsgAnswer), this));
    }

    void MessageReceived(BMessage* message) override {
        if (message->what != kMsgAnswer) {
            BApplication::MessageReceived(message);
            return;
        }
        int32 which = 0;
        if (message->FindInt32("which", &which) != B_OK || which != 1) {
            PostMessage(B_QUIT_REQUESTED);
            return;
        }
        fWindow = new UpdateWindow(fPackage);
        fWindow->Show();
    }

private:
    const std::string fVersion, fRunning;
    const Package fPackage;
    UpdateWindow* fWindow = nullptr;
};

// "v1.4.2" and "1.4.2" give "1.4.2"; anything that is not of that form gives nothing.
static std::string Version(const char* text) {
    if (*text == 'v') ++text;
    int major = 0, minor = 0, revision = 0, length = 0;
    if (sscanf(text, "%d.%d.%d%n", &major, &minor, &revision, &length) != 3 || text[length] != '\0' || length > 20
        || strspn(text, "0123456789.") != strlen(text)) return std::string();
    return text;
}

int main(int argc, char** argv) {
    sThemes = argc > 1 && strcmp(argv[1], "--themes") == 0;
    const std::string version = sThemes ? std::string("1.0.0") : argc > 1 ? Version(argv[1]) : std::string();
    if (version.empty()) {
        fprintf(stderr, "usage: %s <new version> [<running version>]\n", argv[0]);
        return 1;
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    int result = 0;
    {
        // The question is asked only when there is something to download: the VERSION file may be ahead of the release.
        Package package;
        if (AskForRelease(version, package)) {
            UpdateApp app(version, argc > 2 ? Version(argv[2]) : std::string(), package);
            app.Run();
        } else {
            result = 2;
            if (sThemes) {
                // (the button was pressed: say why nothing comes)
                BApplication app("application/x-vnd.hdesktop-themes");
                (new BAlert("Icon Themes", "The icon themes could not be fetched from GitHub. Check the connection and try "
                    "again later.", "OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT))->Go();
            }
        }
    }
    curl_global_cleanup();
    return result;
}
