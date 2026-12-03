#include <libxml/parser.h>

#include <borealis.hpp>
#include <cstdlib>
#include <cstring>

#include "app/activities.hpp"
#include "app/exit_guard.hpp"
#include "app/power_log.hpp"
#include "app/reader_view.hpp"
#include "host/io_gate.hpp"
#include "app/version.hpp"
#include "core/core.hpp"
#include "core/yomi_core_contract.h"
#include "core/threads.hpp"
#include "nxzoo/nxzoo.hpp"

#ifdef __SWITCH__
#include <sys/stat.h>
#include <switch.h>
#elif defined(__PSV__)
#include <sys/stat.h>
extern "C" {
// Extended memory mode (ATTRIBUTE2=12 in CMakeLists): newlib's heap, the default pthread stack and
// the libc heap that the GLES driver allocates from. After wiliwili's PSV build.
unsigned int _newlib_heap_size_user = 220 * 1024 * 1024;
unsigned int _pthread_stack_default_user = 2 * 1024 * 1024;
unsigned int sceLibcHeapSize = 24 * 1024 * 1024;
}
#else
#include <GLFW/glfw3.h>
#endif

// Desktop testing hooks:
//   -d                       debug log
//   --mode paged_rtl|paged_ltr|webtoon
//   --rotate 0|90|270        reader rotation (90 = Switch turned clockwise)
//   --reader <source> <manga url> [chapter index, oldest first]    open the reader straight away
//   --manga <source> <manga url>   open the manga page straight away
//   --source <source id>           open a source's browse screen straight away
int main(int argc, char* argv[]) {
    // Renamed from YomiNX: move its data folder before anything opens files.
    nxzoo::migrateRenamedApp("COMICAT_HOME", "YomiNX", "Comicat", "yomi-nx", "comicat");
    std::string readerSource, readerManga, modeOverride, rotateOverride, mangaSource, mangaUrl, browseSource;
    int readerChapter = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0) brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) modeOverride = argv[++i];
        else if (strcmp(argv[i], "--rotate") == 0 && i + 1 < argc) rotateOverride = argv[++i];
        else if (strcmp(argv[i], "--manga") == 0 && i + 2 < argc) {
            mangaSource = argv[++i];
            mangaUrl = argv[++i];
        } else if (strcmp(argv[i], "--source") == 0 && i + 1 < argc) browseSource = argv[++i];
        else if (strcmp(argv[i], "--reader") == 0 && i + 2 < argc) {
            readerSource = argv[++i];
            readerManga = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') readerChapter = atoi(argv[++i]);
        }
    }

#if defined(__SWITCH__) || defined(__PSV__)
    // No console on the Switch: keep a log on the SD card (flushed per line).
#ifdef __SWITCH__
    mkdir("sdmc:/switch", 0777);
#else
    mkdir("ux0:data", 0777);
#endif
    mkdir(yomi::dataRoot().c_str(), 0777);
    // Keep the previous run's log for crash reports (the user usually relaunches right away).
    remove((yomi::dataRoot() + "/log_prev.txt").c_str());
    rename((yomi::dataRoot() + "/log.txt").c_str(), (yomi::dataRoot() + "/log_prev.txt").c_str());
    if (FILE* lf = fopen((yomi::dataRoot() + "/log.txt").c_str(), "w")) {
        // One write per line: borealis never flushes on the Switch, so a crash used to lose the last
        // few KB (and a short run all of it), which is exactly the part a crash report needs.
        setvbuf(lf, nullptr, _IOLBF, 4096);
        brls::Logger::setLogOutput(lf);
        brls::Logger::setLogLevel(brls::LogLevel::LOG_DEBUG);
    }
#ifdef __SWITCH__
    brls::Logger::info("Comicat {} start, applet type {}", yomi::versionLabel(), (int)appletGetAppletType());
#else
    brls::Logger::info("Comicat {} start (PS Vita)", yomi::versionLabel());
#endif
#endif
    nxzoo::init({"Comicat", "漫猫", YOMI_VERSION, yomi::versionLabel(), yomi::dataRoot(), nxzoo::nroPathFromArgs(argc, argv),
                 {"log_prev.txt"}});

    xmlInitParser();
    yomi::init();
    brls::Logger::info("startup: core initialised");
    if (!modeOverride.empty()) yomi::setSettings({{"reader_mode", modeOverride}});
    if (!rotateOverride.empty()) yomi::setSettings({{"reader_rotation", atoi(rotateOverride.c_str())}});

    brls::Platform::APP_LOCALE_DEFAULT = brls::LOCALE_ZH_HANS;
    if (!brls::Application::init()) {
        brls::Logger::error("Unable to init Borealis application");
        return EXIT_FAILURE;
    }
    brls::Application::createWindow("Comicat");
    exitguard::install(yomi::dataRoot() + "/exit_hang.txt");
#if !defined(__SWITCH__) && !defined(__PSV__)
    // Start with the OS input method off, otherwise a CJK IME swallows the letter keys that
    // stand in for gamepad buttons. borealis turns it on again while its text dialog is open.
    if (GLFWwindow* w = glfwGetCurrentContext()) glfwSetInputMode(w, GLFW_IME, GLFW_FALSE);
#endif
#if defined(__APPLE__)
    // borealis ships no CJK fallback on macOS (the Switch build uses the system shared fonts).
    for (const char* path : {"/System/Library/Fonts/STHeiti Medium.ttc", "/System/Library/Fonts/STHeiti Light.ttc",
                             "/System/Library/Fonts/Hiragino Sans GB.ttc"}) {
        if (brls::Application::loadFontFromFile("yomi-cjk", path)) {
            NVGcontext* vg = brls::Application::getNVGContext();
            nvgAddFallbackFontId(vg, brls::Application::getFont(brls::FONT_REGULAR), brls::Application::getFont("yomi-cjk"));
            break;
        }
    }
#endif
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);
    brls::Application::setGlobalQuit(true);
#ifdef __SWITCH__
    // Draw only when something changes (static pages were redrawn at 60 fps).
    brls::Application::setIdleRendering(true);
    // borealis sets NoSuspend (keep running on HOME / sleep), which kept the console half-awake
    // at ~3 W instead of sleeping (seen with VidFox 2026-12-01). Let the system suspend us.
    appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleep);
#elif defined(__PSV__)
    brls::Application::setIdleRendering(true);
#endif
    powerLogStart([] { return std::string(ReaderView::anyOpen() ? "reading" : "menu"); });
    // The core's async requests are polled once per frame.
    brls::Application::getRunLoopEvent()->subscribe([] { yomi::tick(); });

    brls::Application::pushActivity(new MainActivity());
    brls::Logger::info("startup: main activity pushed");

    if (!mangaSource.empty()) openManga(MangaRef{mangaSource, mangaUrl, "", ""});
    if (!browseSource.empty()) {
        yomi::Result r = yomi::call(yomi::cmd("sources", {}));
        if (r.ok)
            for (auto& s : r.data)
                if (s.value("id", "") == browseSource) openSource(s);
    }
    if (!readerSource.empty()) {
        // Testing: details -> reader, no clicking needed.
        static yomi::Alive testAlive;
        yomi::request(yomi::cmd("details", {{"source", readerSource}, {"url", readerManga}}), testAlive.weak(),
                      [readerSource, readerManga, readerChapter](yomi::Result&& r) {
                          if (!r.ok) {
                              brls::Application::notify("--reader: " + r.error);
                              return;
                          }
                          MangaRef m{readerSource, readerManga, r.data["details"].value("title", ""), r.data["details"].value("cover", "")};
                          auto args = readerArgsFrom(m, r.data, "", 0);
                          if (readerChapter >= 0 && readerChapter < (int)args.chapters.size()) args.chapter = readerChapter;
                          openReader(std::move(args));
                      });
    }

    nxzoo::screenshotScriptFromEnv();
    nxzoo::onWindowReady();
    while (brls::Application::mainLoop())
        ;
    exitguard::mark("stopping update / crash report transfers");
    bool nxzooStopped = nxzoo::shutdown(1500);
    exitguard::mark("stopping HTTP");
    bool networkStopped = yomi_http_shutdown(2000);
    // Workers whose HTTP call was just refused may still read or write the SD card; stop file
    // access before libnx unmounts it, or they crash inside fread.
    exitguard::mark("stopping file access");
    if (!iogate::shutdown(1000)) brls::Logger::warning("quit: file access still running");
    exitguard::finish(networkStopped && nxzooStopped);
}
