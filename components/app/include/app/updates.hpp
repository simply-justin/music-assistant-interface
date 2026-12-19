#pragma once
// Everything core sends to the UI. Views are immutable snapshots, so the UI task can read them
// without locks.
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "app/commands.hpp"
#include "app/platform.hpp"
#include "backend/backend.hpp"
#include "core/model.hpp"
#include "core/search.hpp"
#include "core/text.hpp"

namespace app {

struct ConnectionView {
    backend::Connection state = backend::Connection::Disconnected;
    backend::ServerInfo server;
};

struct PlayersView {
    std::vector<core::PlayerState> players;
    std::string selected_id;
};

struct Toast {
    std::string text;
    std::optional<Command> action;  // e.g. "Add again"
    std::string action_label;
    bool error = false;  // shown with a warning icon instead of a check
};

struct LanguageChanged { i18n::Lang lang; };

// A favourite change the server refused: the UI drops its optimistic heart for this item.
struct FavouriteFailed { std::string uri; };

// The playing song's position, every second: apart from QueueState so the whole queue is not
// copied (and compared by the UI) just because the clock moved.
struct QueueTime {
    std::string queue_id;
    uint32_t elapsed_s = 0;
};

struct SleepTimerView { int minutes_left = 0; };  // 0 = off

// Search history, Spotify-style: what was opened or played from the results, and typed searches.
struct RecentSearch {
    std::string query;                   // a typed search, or
    std::optional<core::MediaItem> item; // something opened or played from the results
    std::string key() const { return item ? "i:" + item->uri : "q:" + query; }
};
struct RecentSearches { std::vector<RecentSearch> entries; };  // newest first

enum class UpdateState : uint8_t { Idle, Checking, UpToDate, Available, Installing, Failed, NoNetwork };
struct UpdateView {
    UpdateState state = UpdateState::Idle;
    std::string version;  // the newer version, when Available
    int percent = 0;      // while Installing
};

struct BrowseView {
    cmd::BrowseKind kind;
    std::string of_uri;  // which album/artist/playlist, empty for library lists
    bool loading = true, failed = false;
    std::vector<core::MediaItem> items;
};

struct SetupView {
    SetupStep step = SetupStep::Welcome;
    std::vector<WifiNetwork> networks;
    bool scanning = false;
    std::string ssid;                    // network being joined
    bool joining = false;
    std::optional<WifiResult> wifi_error;
    std::vector<ServerCandidate> servers;
    bool searching = false;
    std::string address;                 // server being checked / chosen
    bool checking = false, server_error = false;
    bool server_too_old = false;         // it answered, but its API is older than this panel needs
    std::string pairing_url;
    bool token_error = false;
    bool token_no_answer = false;        // the check got no answer (timeout or connection lost)
    bool recovering = false;             // set up before; Wi-Fi or server lost: no setup rail, no Back to Welcome
    std::string known_address;           // host:port that stopped answering (Lost)
    bool other_server = false;           // Lost: a different Music Assistant answered at `address`
};

struct Provider {
    std::string instance_id, domain, name;
    bool available = true, streaming = false;
};

struct PanelView {
    DisplaySettings display;
    Diagnostics diagnostics;
    Appearance appearance;
    bool night_now = false, dimmed = false;
    WifiStatus wifi;
    SystemInfo system;
    std::string server_address;
    std::string token_hint;              // last 4 characters only
    std::vector<Provider> providers;     // music services from the server
    std::vector<std::string> source_order;
    bool just_updated = false;           // first start on a new firmware version
};

struct LyricsView {
    std::string uri;  // the song they belong to
    bool loading = true, failed = false;
    core::Lyrics lyrics;  // empty when the server has none
};

struct PlaylistsView {
    std::vector<core::MediaItem> playlists;  // library playlists; `editable` ones go in the picker
};

using Update = std::variant<ConnectionView, std::shared_ptr<const core::SearchView>, std::shared_ptr<const PlayersView>,
                            std::shared_ptr<const core::QueueState>, std::shared_ptr<const PlaylistsView>,
                            std::shared_ptr<const BrowseView>, std::shared_ptr<const SetupView>,
                            std::shared_ptr<const PanelView>, Toast,
                            LanguageChanged, FavouriteFailed, QueueTime, SleepTimerView, RecentSearches, UpdateView,
                            std::shared_ptr<const LyricsView>>;

}  // namespace app
