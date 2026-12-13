// First-time setup: Wi-Fi → server → sign-in → speaker → done. Saves server_url, token and
// setup_done. Each step reports its own errors (wrong password, server not found, token rejected).
// Also recovery after setup: no Music Assistant for 20 s at start (2 min after a drop) → Lost, or
// the Wi-Fi list when Wi-Fi is down. Lost keeps retrying the old address, looks on the network
// and tries what it finds (the session refuses another server, so only the same one sticks), and
// takes a typed address. The saved address only changes once a new one has answered.
#include <algorithm>
#include <cstdio>

#include "app/log.hpp"
#include "features/features.hpp"

namespace app {
namespace {

constexpr uint32_t kServerTimeoutMs = 8000;
constexpr uint32_t kLostAtStartMs = 20'000;   // never connected since start
constexpr uint32_t kLostAfterDropMs = 120'000;  // was connected: a server restart takes a while
constexpr uint32_t kSearchEveryMs = 30'000;
constexpr uint32_t kWifiLostMs = 45'000;      // no Wi-Fi at all since start

// "192.168.1.20", "host:8095" or a full ws:// URL → ws://host:port/ws (MA's default port 8095).
std::string to_url(std::string a) {
    while (!a.empty() && a.back() == ' ') a.pop_back();
    while (!a.empty() && a.front() == ' ') a.erase(0, 1);
    if (a.rfind("ws://", 0) == 0) return a;
    if (a.rfind("http://", 0) == 0) a = a.substr(7);
    a = a.substr(0, a.find('/'));
    if (a.find(':') == std::string::npos) a += ":8095";
    return "ws://" + a + "/ws";
}

class Setup : public Feature {
public:
    explicit Setup(Context& ctx) : ctx_(ctx) {
        view_.step = ctx.settings.get("setup_done") == "1" ? SetupStep::Finished : SetupStep::Welcome;
    }

    void on_connection(backend::Connection c) override {
        using backend::Connection;
        bool was = connected_;
        connected_ = c == Connection::Connected;
        if (connected_ || was) ok_at_ = ctx_.now_ms;  // the lost timer runs from the drop
        if (connected_) ever_ok_ = true;
        if (view_.step == SetupStep::Lost) return lost_connection(c);
        if (connected_ && view_.recovering && (view_.step == SetupStep::Wifi || view_.step == SetupStep::WifiPassword))
            return go(SetupStep::Finished);  // Wi-Fi list shown, but the old network came back by itself
        if (!view_.checking) return;
        if (view_.step == SetupStep::Server && c == Connection::IncompatibleServer) {
            view_.checking = false;
            view_.server_error = view_.server_too_old = true;
            return publish();
        }
        if (view_.step == SetupStep::Server && (c == Connection::AuthRequired || c == Connection::Connected)) {
            // The server answered. Remember it, then sign in (or skip if it needs no token).
            ctx_.settings.set("server_url", to_url(view_.address));
            view_.checking = false;
            view_.server_error = false;
            go(c == Connection::Connected ? SetupStep::Speaker : SetupStep::SignIn);
        } else if (view_.step == SetupStep::SignIn && c != Connection::Connecting && c != Connection::Disconnected) {
            // Disconnected also comes from configure() restarting the socket: a real drop ends in the timeout.
            view_.checking = false;
            view_.token_error = c == Connection::AuthFailed;
            view_.token_no_answer = c != Connection::Connected && c != Connection::AuthFailed;
            if (c == Connection::Connected) {
                ctx_.settings.set("token", pending_token_);
                ctx_.platform.pairing_stop();
                go(SetupStep::Speaker);
            } else {
                publish();
            }
        }
    }

    void tick() override {
        if (view_.step == SetupStep::Finished) return watch();
        if (view_.step == SetupStep::Lost) lost_tick();
        if (!view_.checking || ctx_.now_ms - check_started_ <= kServerTimeoutMs) return;
        view_.checking = false;
        if (view_.step == SetupStep::Lost) {
            view_.server_error = true;
            restore();
        }
        if (view_.step == SetupStep::Server) view_.server_error = true;  // "Nothing answered at that address"
        else if (view_.step == SetupStep::SignIn) view_.token_no_answer = true;
        publish();
    }

    void on_command(const Command& c) override {
        if (auto* g = std::get_if<cmd::SetupGo>(&c)) {
            go(g->step);
        } else if (std::holds_alternative<cmd::SetupScanWifi>(c)) {
            scan();
        } else if (auto* j = std::get_if<cmd::SetupJoinWifi>(&c)) {
            view_.ssid = j->ssid;
            view_.joining = true;
            view_.wifi_error.reset();
            publish();
            ctx_.platform.wifi_join(j->ssid, j->password, [this](WifiResult r) {
                view_.joining = false;
                if (r == WifiResult::Ok && view_.recovering) {
                    ok_at_ = ctx_.now_ms;  // give the server its 20 s on the new network
                    ever_ok_ = false;
                    return go(SetupStep::Finished);
                }
                if (r == WifiResult::Ok) return go(SetupStep::Server);
                view_.wifi_error = r;
                publish();
            });
        } else if (std::holds_alternative<cmd::SetupFindServers>(c)) {
            find_servers();
        } else if (auto* u = std::get_if<cmd::SetupUseServer>(&c); u && view_.step == SetupStep::Lost) {
            probing_.clear();
            candidates_.clear();
            view_.address = u->address;
            view_.checking = true;
            view_.server_error = view_.server_too_old = view_.other_server = false;
            check_started_ = ctx_.now_ms;
            publish();
            ctx_.backend.configure(to_url(u->address), ctx_.settings.get("token"));
        } else if (std::holds_alternative<cmd::SetupUseOtherServer>(c)) {
            // A different server: forget the old one's id and sign in there (setup from Sign in on).
            ctx_.settings.set("server_id", "");
            ctx_.backend.set_expected_server("");
            ctx_.settings.set("server_url", to_url(view_.address));
            view_.other_server = false;
            ctx_.backend.configure(to_url(view_.address), "");
            go(SetupStep::SignIn);
        } else if (auto* u = std::get_if<cmd::SetupUseServer>(&c)) {
            view_.address = u->address;
            view_.checking = true;
            view_.server_error = view_.server_too_old = false;
            check_started_ = ctx_.now_ms;
            publish();
            ctx_.backend.configure(to_url(u->address), "");
        } else if (auto* t = std::get_if<cmd::SetupToken>(&c)) {
            pending_token_ = t->token;
            view_.checking = true;
            view_.token_error = view_.token_no_answer = false;
            check_started_ = ctx_.now_ms;
            publish();
            ctx_.backend.configure(ctx_.settings.get("server_url"), t->token);
        } else if (std::holds_alternative<cmd::SetupFinish>(c)) {
            ctx_.settings.set("setup_done", "1");
            go(SetupStep::Finished);
        } else if (std::holds_alternative<cmd::Reconnect>(c) && view_.step == SetupStep::Lost) {
            next_search_ = ctx_.now_ms;  // "Try again now": look on the network again too
        } else if (std::holds_alternative<cmd::SignInAgain>(c)) {
            go(SetupStep::SignIn);  // from Settings › Music Assistant
        }
    }

    // Publish once at start so the UI knows whether to show setup.
    void on_start() { publish(); }

private:
    void go(SetupStep step) {
        if (step == SetupStep::Finished) view_.recovering = false;
        if (view_.step == SetupStep::Lost && step != SetupStep::Lost) {
            if (!probing_.empty()) restore();
            candidates_.clear();
            view_.checking = view_.other_server = view_.server_error = false;
        }
        view_.step = step;
        if (step == SetupStep::Lost) {
            view_.server_error = view_.server_too_old = view_.other_server = view_.checking = false;
            view_.servers.clear();
            next_search_ = ctx_.now_ms;
        }
        if (step == SetupStep::Wifi && view_.networks.empty()) return scan();
        if (step == SetupStep::Server && view_.servers.empty()) return find_servers();
        if (step == SetupStep::SignIn && view_.pairing_url.empty()) {
            view_.pairing_url = ctx_.platform.pairing_start(view_.address, [this](std::string token) {
                ctx_.dispatch(cmd::SetupToken{std::move(token)});  // the phone sent it
            });
        }
        publish();
    }

    void scan() {
        view_.scanning = true;
        publish();
        ctx_.platform.wifi_scan([this](std::vector<WifiNetwork> n) {
            view_.networks = std::move(n);
            view_.scanning = false;
            publish();
        });
    }

    void find_servers() {
        view_.searching = true;
        publish();
        ctx_.platform.discover_servers([this](std::vector<ServerCandidate> s) {
            view_.servers = std::move(s);
            view_.searching = false;
            if (view_.step == SetupStep::Lost && !view_.checking) {
                candidates_.clear();
                for (const auto& c : view_.servers)
                    if (c.address != view_.known_address) candidates_.push_back(c.address);
                try_next();
            }
            publish();
        });
    }

    // After setup: has the server (or Wi-Fi) been gone long enough to show the recovery screens?
    void watch() {
        if (connected_ || ctx_.now_ms - wifi_checked_ < 1000) return;
        wifi_checked_ = ctx_.now_ms;
        // The server only gets its 20 s once Wi-Fi is up (joining can take 30 s at start); Wi-Fi itself 45 s.
        bool wifi = ctx_.platform.wifi_status().connected;
        if (!wifi) wifi_up_at_ = ctx_.now_ms;
        uint32_t waited = ctx_.now_ms - std::max(ok_at_, wifi ? wifi_up_at_ : 0u);
        uint32_t limit = ever_ok_ ? kLostAfterDropMs : wifi ? kLostAtStartMs : kWifiLostMs;
        if (waited < limit) return;
        std::string url = ctx_.settings.get("server_url");
        view_.known_address = url.size() > 8 ? url.substr(5, url.size() - 8) : url;  // ws://host:port/ws → host:port
        view_.address = view_.known_address;
        view_.recovering = true;
        ok_at_ = ctx_.now_ms;  // back on Finished (Wi-Fi joined) → another full wait
        log::printf("recovery: no server at %s\n", view_.known_address.c_str());
        go(wifi ? SetupStep::Lost : SetupStep::Wifi);
    }

    void lost_tick() {
        if (!probing_.empty() && ctx_.now_ms - probe_started_ > kServerTimeoutMs) {
            restore();
            try_next();
        }
        if (view_.checking || view_.searching || !probing_.empty() || ctx_.now_ms < next_search_) return;
        next_search_ = ctx_.now_ms + kSearchEveryMs;
        find_servers();
    }

    void lost_connection(backend::Connection c) {
        using backend::Connection;
        if (c == Connection::Connected) {
            // The old address came back, or a new one answered as the same server: keep that one.
            std::string address = view_.checking ? view_.address : probing_.empty() ? view_.known_address : probing_;
            ctx_.settings.set("server_url", to_url(address));
            log::printf("recovery: connected at %s\n", address.c_str());
            if (address != view_.known_address)
                ctx_.publish(Toast{i18n::tr(i18n::Str::lost_moved, address), std::nullopt, {}, false});
            probing_.clear();
            return go(SetupStep::Finished);
        }
        if (!probing_.empty()) {  // a found server that isn't ours (or won't talk to us): back to the old address
            if (c == Connection::Connecting || c == Connection::Disconnected) return;
            restore();
            return try_next();
        }
        if (!view_.checking || c == Connection::Connecting || c == Connection::Disconnected) return;
        view_.checking = false;
        if (c == Connection::WrongServer) {
            view_.other_server = true;
        } else if (c == Connection::AuthRequired || c == Connection::AuthFailed) {
            ctx_.settings.set("server_url", to_url(view_.address));  // same server, but the token is gone
            return go(SetupStep::SignIn);
        } else {
            view_.server_error = true;
            view_.server_too_old = c == Connection::IncompatibleServer;
        }
        restore();
        publish();
    }

    void try_next() {
        if (candidates_.empty()) return;
        probing_ = candidates_.front();
        candidates_.erase(candidates_.begin());
        probe_started_ = ctx_.now_ms;
        log::printf("recovery: trying %s\n", probing_.c_str());
        ctx_.backend.configure(to_url(probing_), ctx_.settings.get("token"));
    }

    // Back to the saved address (it keeps retrying there).
    void restore() {
        probing_.clear();
        ctx_.backend.configure(ctx_.settings.get("server_url"), ctx_.settings.get("token"));
    }

    void publish() { ctx_.publish(std::make_shared<const SetupView>(view_)); }

    Context& ctx_;
    SetupView view_;
    uint32_t check_started_ = 0;
    std::string pending_token_;
    bool connected_ = false, ever_ok_ = false;
    uint32_t ok_at_ = 0;          // last time connected (or start, or Wi-Fi joined)
    uint32_t wifi_up_at_ = 0;     // Wi-Fi up since (updated while it is down)
    uint32_t wifi_checked_ = 0;
    uint32_t next_search_ = 0;
    std::string probing_;         // Lost: a found address being tried
    uint32_t probe_started_ = 0;
    std::vector<std::string> candidates_;
};

}  // namespace

std::unique_ptr<Feature> make_setup(Context& ctx) {
    auto f = std::make_unique<Setup>(ctx);
    f->on_start();
    return f;
}

}  // namespace app
