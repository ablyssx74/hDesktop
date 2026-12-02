// hDesktopDecorHelper: the window that fetches the window decorators made to go with hDesktop's QNX themes ("qnx" and
// "qnx-dark" in the xfwm_decorators package) when they are not there. It asks GitHub what the releases hold, downloads the
// package for this system with its progress shown, compares its SHA-256 with the one GitHub gives for it, and installs it
// with pkgman when the user says so. hDesktop starts it with the name of the chosen theme's decorator.
//
// A program of its own so that none of this happens inside the one that draws the dock with OpenGL.
#include <Application.h>
#include <Button.h>
#include <DecoratorPrivate.h>
#include <Directory.h>
#include <Json.h>
#include <LayoutBuilder.h>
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
#include <vector>

#include "shell/qnx_decor.h"

// (a test build may point these elsewhere)
#ifndef QNX_DECOR_RELEASES
#define QNX_DECOR_RELEASES "https://api.github.com/repos/ablyssx74/haiku/releases?per_page=100"
#define QNX_DECOR_DOWNLOADS "https://github.com/ablyssx74/haiku/releases/download/"
#define QNX_DECOR_PROTOCOLS "https"
#endif

class QnxDecorWindow : public BWindow {
    enum {
        kMsgStatus   = 'qdst',
        kMsgFile     = 'qdfi',
        kMsgProgress = 'qdpr',
        kMsgVerified = 'qdok',
        kMsgMismatch = 'qdbd',
        kMsgFailed   = 'qdfl',
        kMsgInstalled = 'qddn',
        kMsgInstall  = 'qdin',
        kMsgRetry    = 'qdre',
        kMsgUse      = 'qdus'
    };

public:
    QnxDecorWindow(const std::string& decorator)
        : BWindow(BRect(0, 0, 520, 200), "Window Frames", B_TITLED_WINDOW,
            B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE | B_NOT_RESIZABLE | B_ASYNCHRONOUS_CONTROLS | B_QUIT_ON_WINDOW_CLOSE),
          fDecorator(decorator), fFirstVersion(decorator.find("-qnx") != std::string::npos ? 1000017 : 1000018) {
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
        for (BStringView* line : { fStatus, fFile, fResult }) line->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
        fRetry = new BButton("retry", "Try again", new BMessage(kMsgRetry));
        fInstall = new BButton("install", "Install", new BMessage(kMsgInstall));
        fUse = new BButton("use", "Use it now", new BMessage(kMsgUse));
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
                .Add(fUse)
                .Add(fClose)
            .End();
        fRetry->Hide();
        fUse->Hide();
        CenterOnScreen();
        StartDownload();
    }

    bool QuitRequested() override {
        if (fInstalling) return false;      // (pkgman is at work)
        fCancel = true;
        Wait();
        return true;
    }

    void MessageReceived(BMessage* message) override {
        const char* text = "";
        message->FindString("text", &text);
        switch (message->what) {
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
                snprintf(amount, sizeof(amount), "%.1f of %.1f MiB", done / 1048576.0, total / 1048576.0);
                fBar->SetTo(done * 100.0f / total, amount);
                break;
            }
            case kMsgVerified:
            case kMsgMismatch: {
                const char* expected = "";
                const char* actual = "";
                message->FindString("expected", &expected);
                message->FindString("actual", &actual);
                fExpected->SetText((std::string("Expected:   ") + expected).c_str());
                fActual->SetText((std::string("Downloaded: ") + actual).c_str());
                if (message->what == kMsgVerified) {
                    fPath = text;
                    fHash = expected;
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
                fInstalling = false;
                fStatus->SetText(text);
                fClose->SetLabel("Close");
                fClose->SetEnabled(true);
                if (!fPath.empty()) fInstall->SetEnabled(true);      // the installation failed: it can be tried again
                else if (fRetry->IsHidden(fRetry)) fRetry->Show();
                break;
            case kMsgInstalled:
                fInstalling = false;
                fStatus->SetText("Installed. Use it now, or choose it later in Appearance > Decorator.");
                fInstall->Hide();
                fUse->Show();
                fClose->SetLabel("Close");
                fClose->SetEnabled(true);
                break;
            case kMsgInstall:
                if (fPath.empty()) break;
                Wait();
                fInstalling = true;
                fInstall->SetEnabled(false);
                fClose->SetEnabled(false);
                fStatus->SetText("Installing with pkgman" B_UTF8_ELLIPSIS);
                Start(_Install);
                break;
            case kMsgUse: {
                const std::string path = FindDecorator(fDecorator.c_str());
                if (!path.empty() && BPrivate::set_decorator(BString(path.c_str())) == B_OK) PostMessage(B_QUIT_REQUESTED);
                else fStatus->SetText("The decorator could not be switched on. Choose it in Appearance > Decorator.");
                break;
            }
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
        fStatus->SetText("Asking GitHub for the release" B_UTF8_ELLIPSIS);
        fFile->SetText("");
        fResult->SetText(" ");
        fExpected->SetText("Expected:   -");
        fActual->SetText("Downloaded: -");
        Start(_Download);
    }

    void Start(thread_func function) {
        fThread = spawn_thread(function, "qnx decorator", B_NORMAL_PRIORITY, this);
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

    static size_t _ToString(char* data, size_t size, size_t count, void* into) {
        std::string* text = static_cast<std::string*>(into);
        if (text->size() + size * count > 16 * 1024 * 1024) return 0;   // (a hundred releases and their notes)
        text->append(data, size * count);
        return size * count;
    }

    static size_t _ToFile(char* data, size_t size, size_t count, void* into) {
        return fwrite(data, size, count, static_cast<FILE*>(into));
    }

    static int _Progress(void* data, curl_off_t total, curl_off_t done, curl_off_t, curl_off_t) {
        QnxDecorWindow* window = static_cast<QnxDecorWindow*>(data);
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

    CURL* Request(const char* url) {
        CURL* curl = curl_easy_init();
        if (curl == nullptr) return nullptr;
        curl_easy_setopt(curl, CURLOPT_URL, url);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "hdesktop");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, QNX_DECOR_PROTOCOLS);
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, QNX_DECOR_PROTOCOLS);
#else
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
        // (given up when next to nothing arrives for half a minute)
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 10L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, _Progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, this);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        return curl;
    }

    // The newest xfwm_decorators package for this system among the releases that has the QNX themes: its name, address
    // and checksum. (The releases of other programs are in the same list.)
    static bool FindPackage(const std::string& answer, int firstVersion, std::string& name, std::string& url, std::string& hash) {
#if defined(__i386__)
        const BString ending("-x86_gcc2.hpkg");
#elif defined(__x86_64__)
        const BString ending("-x86_64.hpkg");
#else
        const BString ending("-unknown.hpkg");
#endif
        BMessage releases;
        if (BPrivate::BJson::Parse(answer.c_str(), releases) != B_OK) return false;
        int best = 0;
        BMessage release;
        for (int32 r = 0; releases.FindMessage(std::to_string(r).c_str(), &release) == B_OK; ++r) {
            BMessage assets, asset;
            if (release.GetBool("draft", false) || release.GetBool("prerelease", false)
                || release.FindMessage("assets", &assets) != B_OK) continue;
            for (int32 i = 0; assets.FindMessage(std::to_string(i).c_str(), &asset) == B_OK; ++i) {
                BString file, address, digest;
                if (asset.FindString("name", &file) != B_OK || asset.FindString("browser_download_url", &address) != B_OK)
                    continue;
                int major = 0, minor = 0, revision = 0;
                if (!file.StartsWith("xfwm_decorators-") || !file.EndsWith(ending)
                    || file.FindFirst('/') >= 0 || file.FindFirst('\'') >= 0
                    || sscanf(file.String(), "xfwm_decorators-%d.%d.%d-", &major, &minor, &revision) != 3) continue;
                const int version = major * 1000000 + minor * 1000 + revision;
                if (version < firstVersion || version <= best) continue;
                // only from these releases
                if (!address.StartsWith(QNX_DECOR_DOWNLOADS)) continue;
                asset.FindString("digest", &digest);
                if (digest.StartsWith("sha256:")) digest.Remove(0, 7);
                else digest = "";
                best = version;
                name = file.String();
                url = address.String();
                hash = digest.ToLower().String();
            }
        }
        return best > 0;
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
        static_cast<QnxDecorWindow*>(data)->Download();
        return 0;
    }

    void Download() {
        std::string answer, name, url, hash;
        long code = 0;
        CURL* curl = Request(QNX_DECOR_RELEASES);
        CURLcode result = CURLE_FAILED_INIT;
        if (curl != nullptr) {
            curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);
            curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _ToString);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, &answer);
            result = curl_easy_perform(curl);
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
            curl_easy_cleanup(curl);
        }
        if (fCancel) return;
        if (result != CURLE_OK || code != 200) {
            char text[160];
            if (result != CURLE_OK) snprintf(text, sizeof(text), "GitHub could not be reached: %s", curl_easy_strerror(result));
            else snprintf(text, sizeof(text), "GitHub answered with error %ld.", code);
            Say(kMsgFailed, text);
            return;
        }
        if (!FindPackage(answer, fFirstVersion, name, url, hash)) {
            char text[120];
            snprintf(text, sizeof(text), "No release holds xfwm_decorators 1.0.%d or newer for this system.", fFirstVersion % 1000);
            Say(kMsgFailed, text);
            return;
        }
        if (hash.size() != 64) {
            Say(kMsgFailed, "GitHub gives no checksum for the package: it was not downloaded.");
            return;
        }
        Say(kMsgFile, name.c_str());
        Say(kMsgStatus, "Downloading" B_UTF8_ELLIPSIS);

        BPath folder;
        if (find_directory(B_USER_CACHE_DIRECTORY, &folder) != B_OK || folder.Append("hdesktop") != B_OK
            || create_directory(folder.Path(), 0755) != B_OK || strchr(folder.Path(), '\'') != nullptr) {
            Say(kMsgFailed, "There is no folder to download into.");
            return;
        }
        const std::string path = std::string(folder.Path()) + "/" + name;
        const std::string part = path + ".part";
        FILE* file = fopen(part.c_str(), "wb");
        if (file == nullptr) {
            Say(kMsgFailed, "The file could not be made.");
            return;
        }
        curl = Request(url.c_str());
        result = CURLE_FAILED_INIT;
        code = 0;
        if (curl != nullptr) {
            curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, _ToFile);
            curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
            curl_easy_setopt(curl, CURLOPT_MAXFILESIZE, 64L * 1024 * 1024);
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
        const bool good = actual == hash && rename(part.c_str(), path.c_str()) == 0;
        if (!good) unlink(part.c_str());
        BMessage done(good ? kMsgVerified : kMsgMismatch);
        done.AddString("text", path.c_str());
        done.AddString("expected", hash.c_str());
        done.AddString("actual", actual.empty() ? "(could not be worked out)" : actual.c_str());
        BMessenger(this).SendMessage(&done, static_cast<BHandler*>(nullptr), 500000);
    }

    static int32 _Install(void* data) {
        static_cast<QnxDecorWindow*>(data)->Install();
        return 0;
    }

    void Install() {
        const std::string path = fPath;
        // (it may have lain there a while)
        if (Sha256(path) != fHash) {
            Say(kMsgFailed, "The file has changed since it was checked: it was not installed.");
            return;
        }
        const std::string command = "pkgman install -y '" + path + "' 2>&1";
        FILE* pipe = popen(command.c_str(), "r");
        if (pipe == nullptr) {
            Say(kMsgFailed, "pkgman could not be started.");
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
        if (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !FindDecorator(fDecorator.c_str()).empty()) {
            Say(kMsgInstalled, "");
        } else {
            const std::string text = "pkgman could not install it: " + last;
            Say(kMsgFailed, text.c_str());
        }
    }

    BStringView *fStatus, *fFile, *fExpected, *fActual, *fResult;
    BStatusBar* fBar;
    BButton *fRetry, *fInstall, *fUse, *fClose;
    std::string fPath, fHash;        // of the package that has been checked
    const std::string fDecorator;    // the one that goes with the theme chosen when this was opened
    const int fFirstVersion;         // the first package that has it
    std::atomic<bool> fCancel { false };
    bool fInstalling = false;
    bigtime_t fLastProgress = 0;
    thread_id fThread = -1;
};

class QnxDecorApp : public BApplication {
public:
    QnxDecorApp() : BApplication(HDESKTOP_DECOR_HELPER_SIGNATURE) {}

    void ArgvReceived(int32 argc, char** argv) override {
        for (int32 i = 1; i < argc; ++i)
            if (IsThemeDecorator(argv[i])) fDecorator = argv[i];
    }

    void ReadyToRun() override {
        (new QnxDecorWindow(fDecorator))->Show();
    }

private:
    std::string fDecorator = "Xfwm-qnx";
};

int main() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    {
        QnxDecorApp app;
        app.Run();
    }
    curl_global_cleanup();
    return 0;
}
