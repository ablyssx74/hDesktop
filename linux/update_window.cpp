// The Linux update window: what a program starts when its VERSION file on GitHub is newer than it is. It looks for that
// release, shows what changed, downloads the package with its progress shown, compares its SHA-256 with the one GitHub gives
// for it, installs it with pacman when the user says so (the password is asked by the desktop), and offers to restart the
// program. The same file is in each of the repositories that has a Linux version; what differs is given on the command line.
//
//     <program>-update --name <title> --repo <owner/repository> --package <package name> --tag <release tag>
//                      --version <new version> [--running <running version>] [--pid <the program's process>]
//
// A program of its own, so that none of this happens inside the one being replaced. (No Q_OBJECT: one file, no moc.)
#include <QApplication>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <signal.h>

#include <cstdio>

// (a test build may point these elsewhere)
#ifndef UPDATE_API
#define UPDATE_API "https://api.github.com/repos/"
#define UPDATE_SITE "https://github.com/"
#endif
#ifndef UPDATE_INSTALL
#define UPDATE_INSTALL "pkexec", "pacman", "-U", "--noconfirm", "--"
#endif

namespace {

struct Options {
    QString name, repo, package, tag, version, running;
    qint64 pid = 0;
};

struct Release {
    QString notes, page;
    QString file, address, hash;        // of the package for this system; empty when the release holds none
    qint64 size = 0;
};

// The release's description (markdown) as the window shows it: the notes of this version only (up to the notes of the earlier
// ones, "Tested", "Install" and the like), as plain text with bullets.
QString notesFromBody(const QString& body)
{
    QStringList lines = body.split('\n');
    for (QString& line : lines)
        line = line.trimmed();
    int first = 0;
    for (int i = 0; i < lines.size(); ++i) {        // (after "What's new", when the notes have that heading)
        if (lines[i].startsWith("## what", Qt::CaseInsensitive)) {
            first = i + 1;
            break;
        }
    }
    static const QRegularExpression stop("^## (Tested|Install|Packages|Checksums)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression link("\\[([^\\]]*)\\]\\([^)]*\\)");
    QStringList out;
    for (int i = first; i < lines.size(); ++i) {
        QString text = lines[i];
        if (text.startsWith("Since ") || stop.match(text).hasMatch())
            break;
        if (i == 0 && text.startsWith("# "))        // (the title)
            continue;
        if (text.startsWith('#')) {
            while (text.startsWith('#'))
                text.remove(0, 1);
            text = text.trimmed();
        }
        if (text.startsWith("- ") || text.startsWith("* "))
            text = QString::fromUtf8("• ") + text.mid(2);
        text.remove("**").remove('`').replace(link, "\\1");
        if (text.isEmpty() && (out.isEmpty() || out.last().isEmpty()))
            continue;
        out << text;
    }
    while (!out.isEmpty() && out.last().isEmpty())
        out.removeLast();
    QString notes = out.join('\n');
    if (notes.size() > 8000)
        notes = notes.left(8000) + QString::fromUtf8("\n…");
    return notes;
}

bool parseRelease(const QByteArray& answer, const Options& o, Release& release)
{
    const QJsonObject j = QJsonDocument::fromJson(answer).object();
    if (j.isEmpty() || j.value("draft").toBool() || j.value("prerelease").toBool() || !j.value("assets").isArray())
        return false;
    release.notes = notesFromBody(j.value("body").toString());
    const QString page = j.value("html_url").toString();
    if (page.startsWith(UPDATE_SITE, Qt::CaseInsensitive))
        release.page = page;
    // <package>-<version>...-<this machine>.pkg.tar.zst, from the program's own releases
    QString machine = QSysInfo::currentCpuArchitecture();
    if (machine == "arm64")     // (Qt's name for it; pacman's is aarch64)
        machine = "aarch64";
    const QRegularExpression wanted("^" + QRegularExpression::escape(o.package + "-" + o.version) + "[-.][A-Za-z0-9._+-]*-("
        + QRegularExpression::escape(machine) + "|any)\\.pkg\\.tar\\.zst$");
    const QString from = QString(UPDATE_SITE) + o.repo + "/releases/download/";
    for (const auto& value : j.value("assets").toArray()) {
        const QJsonObject asset = value.toObject();
        const QString file = asset.value("name").toString(), address = asset.value("browser_download_url").toString();
        if (!wanted.match(file).hasMatch() || !address.startsWith(from, Qt::CaseInsensitive))
            continue;
        release.file = file;
        release.address = address;
        const QString digest = asset.value("digest").toString();
        if (digest.startsWith("sha256:"))
            release.hash = digest.mid(7).toLower();
        release.size = static_cast<qint64>(asset.value("size").toDouble());
        break;
    }
    return true;
}

QString sha256(const QString& path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        return QString();
    return QString::fromLatin1(hash.result().toHex());
}

QNetworkRequest request(const QString& address)
{
    QNetworkRequest r{QUrl(address)};
    r.setHeader(QNetworkRequest::UserAgentHeader, "update-window");
    r.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    r.setTransferTimeout(30000);
    return r;
}

class UpdateWindow : public QWidget {
public:
    UpdateWindow(const Options& options, const Release& release, QNetworkAccessManager* network)
        : o(options), fRelease(release), fNetwork(network)
    {
        setWindowTitle(o.name + " Update");
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        fPages = new QStackedWidget;
        outer->addWidget(fPages);
        fPages->addWidget(questionPage());
        fPages->addWidget(downloadPage());
        resize(560, release.notes.isEmpty() ? 220 : 420);
    }

private:
    static QLabel* line(const QString& text)
    {
        auto* label = new QLabel(text);
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        return label;
    }

    QWidget* questionPage()
    {
        auto* page = new QWidget;
        auto* v = new QVBoxLayout(page);
        auto* head = line("A newer version of " + o.name + " is available");
        QFont bold = head->font();
        bold.setBold(true);
        head->setFont(bold);
        v->addWidget(head);
        v->addWidget(line(o.name + " " + o.version + " is ready." + (o.running.isEmpty() ? QString() : " You have " + o.running + ".")));
        if (!fRelease.notes.isEmpty()) {
            v->addWidget(line("What changed:"));
            auto* notes = new QPlainTextEdit;
            notes->setReadOnly(true);
            notes->setPlainText(fRelease.notes);
            v->addWidget(notes, 1);
        } else
            v->addStretch();
        const bool pacman = !QStandardPaths::findExecutable("pacman").isEmpty();
        QString does;
        if (!pacman)
            does = "The packages are for Arch Linux and CachyOS; for this system, see the release on GitHub.";
        else if (fRelease.file.isEmpty())
            does = "This release holds no Linux package for this system.";
        else if (fRelease.hash.size() != 64)
            does = "GitHub gives no checksum for the package, so it is not downloaded here.";
        else
            does = "Downloads the package" + (fRelease.size > 0 ? QString(" (%1 MiB)").arg(fRelease.size / 1048576.0, 0, 'f', 1) : QString())
                + "; the checksum is checked, and it is installed only when you say so.";
        v->addWidget(line(does));
        auto* buttons = new QHBoxLayout;
        auto* github = new QPushButton("Show on GitHub");
        github->setEnabled(!fRelease.page.isEmpty());
        connect(github, &QPushButton::clicked, this, [this]() { QDesktopServices::openUrl(QUrl(fRelease.page)); });
        auto* later = new QPushButton("Not now");
        connect(later, &QPushButton::clicked, this, &QWidget::close);
        auto* download = new QPushButton("Download");
        download->setEnabled(pacman && !fRelease.file.isEmpty() && fRelease.hash.size() == 64);
        download->setDefault(true);
        connect(download, &QPushButton::clicked, this, [this]() { fPages->setCurrentIndex(1); startDownload(); });
        buttons->addWidget(github);
        buttons->addStretch();
        buttons->addWidget(later);
        buttons->addWidget(download);
        v->addLayout(buttons);
        return page;
    }

    QWidget* downloadPage()
    {
        auto* page = new QWidget;
        auto* v = new QVBoxLayout(page);
        fStatus = line("");
        fFile = line("");
        fBar = new QProgressBar;
        const QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        fExpected = line("");
        fActual = line("");
        for (QLabel* hash : {fExpected, fActual}) {
            QFont f = fixed;
            f.setPointSizeF(f.pointSizeF() * 0.85);
            hash->setFont(f);
            hash->setWordWrap(false);
            hash->setTextInteractionFlags(Qt::TextSelectableByMouse);
        }
        fResult = line(" ");
        v->addWidget(fStatus);
        v->addWidget(fFile);
        v->addWidget(fBar);
        v->addWidget(line("SHA-256 checksum"));
        v->addWidget(fExpected);
        v->addWidget(fActual);
        v->addWidget(fResult);
        v->addStretch();
        auto* buttons = new QHBoxLayout;
        fRetry = new QPushButton("Try again");
        fInstall = new QPushButton("Install");
        fRestart = new QPushButton("Restart " + o.name);
        fClose = new QPushButton("Cancel");
        buttons->addStretch();
        for (QPushButton* b : {fRetry, fInstall, fRestart, fClose})
            buttons->addWidget(b);
        connect(fRetry, &QPushButton::clicked, this, [this]() { startDownload(); });
        connect(fInstall, &QPushButton::clicked, this, [this]() { install(); });
        connect(fRestart, &QPushButton::clicked, this, [this]() { restart(); });
        connect(fClose, &QPushButton::clicked, this, &QWidget::close);
        v->addLayout(buttons);
        return page;
    }

    void failed(const QString& why)
    {
        fStatus->setText(why);
        fClose->setText("Close");
        fClose->setEnabled(true);
    }

    void result(const QString& text, bool good)
    {
        fResult->setStyleSheet(good ? "color: #27ae60;" : "color: #da4453;");
        fResult->setText(text);
    }

    void startDownload()
    {
        fRetry->hide();
        fRestart->hide();
        fInstall->show();
        fInstall->setEnabled(false);
        fClose->setText("Cancel");
        fBar->setRange(0, 100);
        fBar->setValue(0);
        fStatus->setText(QString::fromUtf8("Downloading…"));
        fFile->setText(fRelease.file);
        fResult->setText(" ");
        fExpected->setText("Expected:   " + fRelease.hash);
        fActual->setText("Downloaded: -");
        const QString folder = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/" + o.package + "-update";
        fPath = folder + "/" + fRelease.file;
        if (!QDir().mkpath(folder)) {
            failed("There is no folder to download into.");
            return;
        }
        auto* file = new QFile(fPath + ".part");
        if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            delete file;
            failed("The file could not be made.");
            return;
        }
        QNetworkReply* reply = fNetwork->get(request(fRelease.address));
        file->setParent(reply);
        fReply = reply;
        connect(reply, &QNetworkReply::readyRead, this, [reply, file]() {
            file->write(reply->readAll());
            if (file->size() > 512 * 1024 * 1024)
                reply->abort();
        });
        connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 done, qint64 total) {
            if (total > 0) {
                fBar->setValue(static_cast<int>(done * 100 / total));
                fBar->setFormat(QString("%1 of %2 MiB").arg(done / 1048576.0, 0, 'f', 1).arg(total / 1048576.0, 0, 'f', 1));
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, file]() {
            file->write(reply->readAll());
            const bool written = file->flush();
            file->close();
            fReply = nullptr;
            reply->deleteLater();
            const QString part = fPath + ".part";
            if (reply->error() != QNetworkReply::NoError || !written) {
                QFile::remove(part);
                failed("The download failed: " + reply->errorString());
                fRetry->show();
                return;
            }
            const QString actual = sha256(part);
            QFile::remove(fPath);
            const bool good = actual == fRelease.hash && QFile::rename(part, fPath);
            fActual->setText("Downloaded: " + (actual.isEmpty() ? QString("(could not be worked out)") : actual));
            fClose->setText("Close");
            if (good) {
                fStatus->setText("Downloaded. Nothing is installed until you press Install.");
                result("The checksum matches: the file is the one in the release.", true);
                fInstall->setEnabled(true);
            } else {
                QFile::remove(part);
                fStatus->setText("The download was not accepted.");
                result("The checksum does NOT match. The file was thrown away.", false);
                fRetry->show();
            }
        });
    }

    void install()
    {
        // (it may have lain there a while)
        if (sha256(fPath) != fRelease.hash) {
            failed("The file has changed since it was checked: it was not installed.");
            fInstall->setEnabled(false);
            fRetry->show();
            return;
        }
        QStringList command{UPDATE_INSTALL};
        command << fPath;
        if (QStandardPaths::findExecutable(command.first()).isEmpty()) {
            failed("pkexec is not here. In a terminal: sudo pacman -U " + fPath);
            return;
        }
        fBusy = true;
        fInstall->setEnabled(false);
        fClose->setEnabled(false);
        fStatus->setText(QString::fromUtf8("Installing with pacman…"));
        auto* process = new QProcess(this);
        process->setProcessChannelMode(QProcess::MergedChannels);
        auto* last = new QString;
        connect(process, &QProcess::readyReadStandardOutput, this, [this, process, last]() {
            for (const QByteArray& text : process->readAllStandardOutput().split('\n')) {
                if (!text.trimmed().isEmpty()) {
                    *last = QString::fromLocal8Bit(text.trimmed());
                    fFile->setText(*last);
                }
            }
        });
        connect(process, &QProcess::finished, this, [this, process, last](int code, QProcess::ExitStatus status) {
            fBusy = false;
            fClose->setEnabled(true);
            if (status == QProcess::NormalExit && code == 0) {
                QFile::remove(fPath);
                fStatus->setText("Installed. Restart " + o.name + " to use the new version.");
                fInstall->hide();
                fRestart->setVisible(o.pid > 0);
                fClose->setText("Later");
            } else {
                // (126 and 127: pkexec's own, the password question was closed or refused)
                failed(code == 126 || code == 127 ? QString("Not installed: the permission was not given.")
                    : "pacman could not install it: " + *last);
                fInstall->setEnabled(true);
            }
            delete last;
            process->deleteLater();
        });
        process->start(command.first(), command.mid(1));
        process->closeWriteChannel();
    }

    // Asks the running program to end, waits for it, and starts the new one the way the old one was started.
    void restart()
    {
        QFile cmdline(QString("/proc/%1/cmdline").arg(o.pid));
        QStringList arguments;
        if (cmdline.open(QIODevice::ReadOnly)) {
            for (const QByteArray& a : cmdline.readAll().split('\0'))
                arguments << QString::fromLocal8Bit(a);
            if (!arguments.isEmpty() && arguments.last().isEmpty())
                arguments.removeLast();
        }
        QString cwd = QFileInfo(QString("/proc/%1/cwd").arg(o.pid)).symLinkTarget();
        if (arguments.isEmpty()) {
            failed(o.name + " is not running any more. Start it from the applications menu.");
            return;
        }
        fBusy = true;
        fRestart->setEnabled(false);
        fClose->setEnabled(false);
        fStatus->setText("Restarting " + o.name + QString::fromUtf8("…"));
        ::kill(static_cast<pid_t>(o.pid), SIGTERM);
        auto* wait = new QTimer(this);
        auto* tries = new int(0);
        connect(wait, &QTimer::timeout, this, [this, wait, tries, arguments, cwd]() {
            // (gone, or a zombie its parent has not collected yet)
            QFile stat(QString("/proc/%1/stat").arg(o.pid));
            const bool running = stat.open(QIODevice::ReadOnly) && !stat.readAll().contains(") Z ");
            if (running && ++*tries < 75)
                return;
            wait->stop();
            delete tries;
            fBusy = false;
            if (running || !QProcess::startDetached(arguments.first(), arguments.mid(1), cwd)) {
                failed(running ? o.name + " did not quit. Quit it and start it again to use the new version."
                    : o.name + " could not be started. Start it from the applications menu.");
                return;
            }
            close();
        });
        wait->start(200);
    }

    void closeEvent(QCloseEvent* e) override
    {
        if (fBusy) {        // (pacman or the restart is at work)
            e->ignore();
            return;
        }
        if (fReply) {
            fReply->disconnect(this);
            fReply->abort();
            QFile::remove(fPath + ".part");
        }
        QWidget::closeEvent(e);
    }

    const Options o;
    const Release fRelease;
    QNetworkAccessManager* fNetwork;
    QNetworkReply* fReply = nullptr;
    QStackedWidget* fPages = nullptr;
    QLabel *fStatus = nullptr, *fFile = nullptr, *fExpected = nullptr, *fActual = nullptr, *fResult = nullptr;
    QProgressBar* fBar = nullptr;
    QPushButton *fRetry = nullptr, *fInstall = nullptr, *fRestart = nullptr, *fClose = nullptr;
    QString fPath;
    bool fBusy = false;
};

}   // namespace

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser parser;
    const QStringList names = {"name", "repo", "package", "tag", "version", "running", "pid"};
    for (const QString& name : names)
        parser.addOption(QCommandLineOption(name, name, name));
    parser.addHelpOption();
    parser.process(app);
    Options o;
    o.name = parser.value("name");
    o.repo = parser.value("repo");
    o.package = parser.value("package");
    o.tag = parser.value("tag");
    o.version = parser.value("version");
    o.running = parser.value("running");
    o.pid = parser.value("pid").toLongLong();
    static const QRegularExpression plain("^[A-Za-z0-9._+-]+$"), repository("^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$");
    if (o.name.isEmpty() || !repository.match(o.repo).hasMatch() || !plain.match(o.package).hasMatch()
        || !plain.match(o.tag).hasMatch() || !plain.match(o.version).hasMatch()) {
        std::fputs("usage: --name N --repo owner/name --package P --tag T --version V [--running V] [--pid P]\n", stderr);
        return 1;
    }
    app.setApplicationName(o.package + "-update");
    app.setApplicationDisplayName(QString());
    QGuiApplication::setDesktopFileName(o.package);

    // one window at a time for a program
    QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtime.isEmpty())
        runtime = QDir::tempPath();
    QLockFile lock(runtime + "/" + o.package + "-update.lock");
    if (!lock.tryLock(0))
        return 0;

    // where the release cannot be had (no network, or not published yet) only a notification says that there is a new version
    auto notify = [&o]() {
        QProcess::execute("notify-send", {"-a", o.name, o.name + " " + o.version + " is available",
            QString(UPDATE_SITE) + o.repo + "/releases"});
    };
    QNetworkAccessManager network;
    QNetworkReply* reply = network.get(request(QString(UPDATE_API) + o.repo + "/releases/tags/" + o.tag));
    QObject::connect(reply, &QNetworkReply::finished, &app, [&]() {
        Release release;
        if (reply->error() != QNetworkReply::NoError || !parseRelease(reply->read(4 * 1024 * 1024), o, release)) {
            std::fprintf(stderr, "update: release %s: %s\n", qPrintable(o.tag), qPrintable(reply->errorString()));
            notify();
            app.exit(2);
            return;
        }
        auto* window = new UpdateWindow(o, release, &network);
        window->setAttribute(Qt::WA_DeleteOnClose);
        window->show();
    });
    return app.exec();
}
