// SPDX-License-Identifier: GPL-3.0-only
// The PS4 host's entry point; replaces Sunshine's main.cpp/entry_handler.cpp as main_ps5.cpp does on the PS5, with less
// around it: the GameStream HTTP(S) and RTSP services, mDNS discovery and the pairing page. No control socket, web page,
// UPnP or rest-mode recovery yet (main_ps5.cpp has them). It runs until the pairing page's "Stop host" (POST /api/quit).
#include "platform/ps4/pbs_session.h"  // ps_pbs_shutdown: release the warm capture daemon on host exit
#include "platform/ps5/mdns_responder.hpp"
#include "sunshine/pin_page_ps4.hpp"
#include "src/config.h"
#include "src/file_handler.h"
#include "src/globals.h"
#include "src/httpcommon.h"
#include "src/input.h"
#include "src/logging.h"
#include "src/network.h"
#include "src/nvhttp.h"
#include "src/platform/common.h"
#include "src/process.h"
#include "src/rtsp.h"
#include "src/stream.h"
#include "src/video.h"
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>
#include <sys/ucontext.h>
#include <boost/log/core.hpp>
#include <boost/log/expressions.hpp>
#include <boost/log/sinks.hpp>
#include <rs.h>
extern "C" {
#include <ps4/kernel.h>
#include <ps4/klog.h>
#include "platform/ps5/diag.h"
int sceKernelSetProcessName(const char *name);
// patch 0003: resume SceRemotePlay if the host crashes while it is held under ptrace, so a crash can't freeze the console.
void pbs_inject_emergency_detach(void);
// On-screen system notification (the payload SDK's hello_world request; the message starts at byte 45). Shown on the
// console's own screen so the operator sees the host is up and where to pair, without a second device.
typedef struct {
    char reserved[45];
    char message[3075];
} ps4_notify_request;
int sceKernelSendNotificationRequest(int, ps4_notify_request *, size_t, int);
}

using namespace std::literals;

namespace {
// Fatal-signal handler. The host drives SceRemotePlay through ptrace; if it dies while the daemon is stopped mid-call, the
// daemon stays frozen and SceShellCore (which depends on it) hangs, locking the whole console. So on any fatal signal we
// first resume the daemon (pbs_inject_emergency_detach, async-signal-safe), write one crash line to host_diag.log, then
// _exit so GoldHEN can recover. Only async-signal-safe calls are used here.
int g_crash_fd = -1;

// Keep an independent startup trail outside the normal config directory.
// A successful payload transfer doesn't prove that C++ main() ever ran.
// Each line is flushed by closing the file so FTP can show the last stage.
void startup_marker(const char *stage, bool first = false) {
    const int flags = O_WRONLY | O_CREAT | (first ? O_TRUNC : O_APPEND);
    const int fd = open("/data/prospero-startup.txt", flags, 0644);
    if (fd < 0) return;
    const ssize_t result = write(fd, stage, std::strlen(stage));
    (void)result;
    const ssize_t newline = write(fd, "\n", 1);
    (void)newline;
    close(fd);
}
void crash_puts(const char *s) {
    if (g_crash_fd >= 0) {
        const ssize_t r = write(g_crash_fd, s, std::strlen(s));
        (void)r;
    }
}
void crash_hex(unsigned long v) {
    char b[16];
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) b[i] = h[(v >> ((15 - i) * 4)) & 15];
    if (g_crash_fd >= 0) {
        const ssize_t r = write(g_crash_fd, b, sizeof b);
        (void)r;
    }
}
void crash_handler(int sig, siginfo_t *info, void *context) {
    pbs_inject_emergency_detach();  // CRITICAL first: never leave SceRemotePlay ptrace-stopped
    static const char h[] = "0123456789abcdef";
    char sg[2] = {h[(sig >> 4) & 15], h[sig & 15]};
    crash_puts("ProsperoSunshine host crash: sig=");
    if (g_crash_fd >= 0) {
        const ssize_t r = write(g_crash_fd, sg, 2);
        (void)r;
    }
    crash_puts(" rip=");
    crash_hex(context ? static_cast<unsigned long>(static_cast<ucontext_t *>(context)->uc_mcontext.mc_rip) : 0);
    crash_puts(" addr=");
    crash_hex(info ? reinterpret_cast<unsigned long>(info->si_addr) : 0);
    crash_puts("\n");
    _exit(128 + sig);
}
// Put one line on the console's screen via the system notification queue.
void ps4_notify(const std::string &text) {
    ps4_notify_request request;
    std::memset(&request, 0, sizeof request);
    std::strncpy(request.message, text.c_str(), sizeof request.message - 1);
    sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
}

// Where to tell the operator to pair. With the pin_lan dev flag the page is on the LAN, so show the console's address;
// by default it is bound to loopback, so pairing is done in the console's own browser.
std::string pairing_notice(uint16_t pin_port, bool pin_lan) {
    if (pin_lan) {
        char ip[INET_ADDRSTRLEN] = {};
        if (const auto lan = prospero::mdns::lan_address(); lan && inet_ntop(AF_INET, &*lan, ip, sizeof ip))
            return "ProsperoSunshine is running. Pair at http://"s + ip + ":" + std::to_string(pin_port);
    }
    return "ProsperoSunshine is running. To pair, open http://127.0.0.1:"s + std::to_string(pin_port) +
           " in the PS4 browser.";
}

// Firmware the host has been tested on. PBS_PS4_DYNAMIC_LAYOUT lets PBS attach on any firmware whose kernel-layout scan
// matches, so the host runs on others too; but it patches the kernel, so an untested one may be unstable and is flagged
// experimental, not blocked. The value is kernel_get_fw_version() masked to major.minor (0x14000000 == 14.00); add one
// here once it has been tested on a console.
bool ps4_firmware_confirmed(uint32_t fw) {
    switch (fw & 0xffff0000u) {
        case 0x14000000u:  // 14.00
        case 0x13520000u:  // 13.52
        case 0x09000000u:  // 9.00
            return true;
        default:
            return false;
    }
}
std::string ps4_firmware_text(uint32_t fw) {
    char t[16];
    std::snprintf(t, sizeof t, "%x.%02x", fw >> 24, (fw >> 16) & 0xff);
    return t;
}

void install_crash_handler() {
    g_crash_fd = open((platf::appdata() / "host_diag.log").string().c_str(), O_WRONLY | O_APPEND | O_CREAT, 0666);
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGSYS, SIGABRT}) sigaction(sig, &sa, nullptr);
}

// Sunshine logs to stdout and a file; on the console the kernel log is what developers watch.
struct klog_backend : boost::log::sinks::basic_formatted_sink_backend<char, boost::log::sinks::synchronized_feeding> {
    void consume(const boost::log::record_view &record, const std::string &) {
        const auto severity = record.attribute_values()["Severity"].extract<int>();
        const auto message = record.attribute_values()["Message"].extract<std::string>();
        klog_printf("ProsperoSunshine: host [%d] %s\n", severity ? severity.get() : 2, message ? message.get().c_str() : "");
    }
};
using klog_sink = boost::log::sinks::synchronous_sink<klog_backend>;

boost::shared_ptr<klog_sink> add_klog_sink() {
    namespace expr = boost::log::expressions;
    auto sink = boost::make_shared<klog_sink>();
    sink->set_formatter(expr::stream << expr::smessage);
    sink->set_filter(expr::attr<int>("Severity") >= 2);  // info and above until the config is read
    boost::log::core::get()->add_sink(sink);
    return sink;
}
}

int main(int argc, char *argv[]) {
    // The ELF loader names every payload "payload.elf"; this is what a process list shows.
    startup_marker("01 main entered", true);
    sceKernelSetProcessName("ProsperoSunshine");
    startup_marker("02 process named");
    const auto klog = add_klog_sink();
    startup_marker("03 log sink created");
    std::error_code ec;
    std::filesystem::create_directories(platf::appdata(), ec);
    startup_marker(ec ? "04 config directory error" : "04 config directory ready");
    const uint32_t fw = kernel_get_fw_version();
    startup_marker("05 firmware read");
    char header[160];
    std::snprintf(header, sizeof header, "ProsperoSunshine: PS4 host version=%s commit=%s firmware=%#x", PROJECT_VERSION,
                  PROJECT_VERSION_COMMIT, fw);
    ps_diag_open((platf::appdata() / "host_diag.log").c_str(), header);
    // The host runs on any firmware PBS's layout scan matches, but it patches the kernel, so only tested ones are safe;
    // record which so a bug report says it plainly.
    ps_diag_log("ProsperoSunshine: firmware %s (%s)\n", ps4_firmware_text(fw).c_str(),
                ps4_firmware_confirmed(fw) ? "confirmed" : "experimental, may be unstable");
    // Catch fatal signals: resume SceRemotePlay (so a crash can't freeze the console) and record the fault, then exit.
    install_crash_handler();
    startup_marker("06 crash handler installed");
    // config::parse copies a template apps.json from Sunshine's assets when none exists; there are no assets on the
    // console, and the app list is fixed in process_ps4.cpp anyway.
    if (const auto apps = platf::appdata() / "apps.json"; !std::filesystem::exists(apps, ec))
        std::ofstream(apps) << R"({"env":{},"apps":[{"name":"PS4 Screen"}]})" << '\n';
    // A dead client is noticed after 2 s instead of upstream's 10 (Moonlight pings every 100 ms); sunshine.conf can override it.
    config::stream.ping_timeout = 2s;
    mail::man = std::make_shared<safe::mail_raw_t>();
    if (const int rc = config::parse(argc, argv)) {
        ps_diag_log("ProsperoSunshine: host config::parse returned %d\n", rc);
        return rc < 0 ? 1 : 0;
    }
    klog->set_filter(boost::log::expressions::attr<int>("Severity") >= config::sunshine.min_log_level);
    auto log_guard = logging::init(config::sunshine.min_log_level, config::sunshine.log_file);
    if (!log_guard) ps_diag_log("ProsperoSunshine: host logging failed to initialize\n");
    BOOST_LOG(info) << "ProsperoSunshine PS4 host "sv << PROJECT_VERSION << " (commit "sv << PROJECT_VERSION_COMMIT
                    << ") starting, data in "sv << platf::appdata().string();
    if (ps4_firmware_confirmed(fw))
        BOOST_LOG(info) << "Firmware "sv << ps4_firmware_text(fw) << " is confirmed"sv;
    else
        BOOST_LOG(warning) << "Firmware "sv << ps4_firmware_text(fw)
                           << " is untested and experimental; the host patches the kernel, so it may be unstable (confirmed: 14.00, 13.52, 9.00)"sv;

    startup_marker("07 configuration and logging ready");
    task_pool.start(1);
    auto shutdown_event = mail::man->event<bool>(mail::shutdown);
    auto platform_guard = platf::init();
    auto proc_guard = proc::init();
    reed_solomon_init();
    auto input_guard = input::init();
    startup_marker("08 platform and input ready; probing capture");
    if (video::probe_encoders()) {
        startup_marker("09 video probe failed");
        BOOST_LOG(fatal) << "Video capture unavailable"sv;
        return 1;
    }
    startup_marker("09 video probe succeeded; starting HTTP");
    if (http::init()) {
        startup_marker("10 HTTP init failed");
        ps_diag_log("ProsperoSunshine: host HTTP interface failed to initialize\n");
        BOOST_LOG(fatal) << "HTTP interface failed to initialize"sv;
        return 1;
    }

    startup_marker("10 HTTP initialized");
    const uint16_t pin_port = net::map_port(nvhttp::PORT_HTTP + 1);
    // The pairing page binds loopback only (console-local pairing and quit) unless the operator drops an empty pin_lan
    // file, which opens it to the LAN for development (ps4_deploy.sh's remote /api/quit), like control_lan on the PS5.
    const bool pin_lan = std::filesystem::exists(platf::appdata() / "pin_lan", ec);
    {
        std::jthread http_thread{nvhttp::start};
        std::jthread rtsp_thread{rtsp_stream::start};
        std::jthread pin_thread([pin_port, pin_lan, shutdown_event](std::stop_token stop) {
            prospero::ps4::run_pin_page(stop, pin_port, pin_lan, [shutdown_event] { shutdown_event->raise(true); });
        });
        // Moonlight discovery; on any socket problem the responder logs and ends, the host runs on.
        std::jthread mdns_thread([name = config::nvhttp.sunshine_name](std::stop_token stop) {
            prospero::mdns::run_responder(stop, name, net::map_port(nvhttp::PORT_HTTP));
        });
        ps_diag_log("ProsperoSunshine: host ready, pairing page on port %u (%s)\n", static_cast<unsigned>(pin_port),
                    pin_lan ? "LAN" : "loopback");
        // Tell the operator, on the console's own screen, that the host is up and where to pair.
        startup_marker("11 host threads started");
        ps4_notify(pairing_notice(pin_port, pin_lan));
        // On an untested firmware, say so on the screen too: the host runs but patches the kernel, so it may be unstable.
        if (!ps4_firmware_confirmed(fw))
            ps4_notify("ProsperoSunshine: firmware "s + ps4_firmware_text(fw) +
                       " is untested and may be unstable. Confirmed on 14.00, 13.52 and 9.00.");
        while (!shutdown_event->view(5s)) {}
        BOOST_LOG(info) << "ProsperoSunshine host shutting down"sv;
        ps_diag_log("ProsperoSunshine: host stopping\n");
        // Allow a bounded but more generous window for native Stop/Close,
        // worker shutdown and input cleanup before the emergency exit.
        // The updater's stop timeout is 40 s.
        std::thread([] {
            std::this_thread::sleep_for(25s);
            ps_diag_log("ProsperoSunshine: host cleanup timed out after 25 s; emergency exit, reboot advised\n");
            pbs_inject_emergency_detach();
            std::_Exit(1);
        }).detach();
        pin_thread.request_stop();
        mdns_thread.request_stop();
        proc::proc.terminate();
    }
    task_pool.stop();
    task_pool.join();
    // _Exit bypasses destructors. Explicitly run Sunshine input and process
    // deinitializers now that service threads and the task pool are stopped.
    ps_diag_log("ProsperoSunshine: releasing input and app resources\n");
    input_guard.reset();
    proc_guard.reset();
    // The stream is down, so release the native capture and worker held warm.
    ps_diag_log("ProsperoSunshine: releasing native capture\n");
    const int capture_rc = ps_pbs_shutdown();
    platform_guard.reset();
    if (capture_rc < 0) {
        ps_diag_log("ProsperoSunshine: native capture cleanup INCOMPLETE; reboot advised before restarting\n");
        BOOST_LOG(error) << "PS4 host: native capture cleanup incomplete; reboot before restarting the host"sv;
        ps4_notify("ProsperoSunshine: capture cleanup incomplete. Reboot before retrying.");
    } else {
        ps_diag_log("ProsperoSunshine: host stopped cleanly\n");
    }
    // Returning from main does not end the payload reliably on PS4.
    std::_Exit(capture_rc < 0 ? 1 : 0);
}

