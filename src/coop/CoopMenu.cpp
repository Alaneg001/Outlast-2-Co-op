#include "CoopMenu.hpp"
#include "KeyBinding.hpp"
#include "Lang.hpp"
#include "Version.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>

namespace o2coop {

using ui::Align;
using ui::Color;
using ui::Rect;

namespace {

constexpr Color kPanel{ 6, 8, 7, 236 };
constexpr Color kPopup{ 9, 12, 10, 250 };
constexpr Color kEdge{ 62, 74, 66, 150 };
constexpr Color kCorner{ 222, 230, 224, 255 };
constexpr Color kTitle{ 172, 206, 182, 255 };
constexpr Color kText{ 216, 223, 217, 255 };
constexpr Color kDim{ 128, 138, 131, 255 };
constexpr Color kOff{ 78, 86, 80, 255 };
constexpr Color kAccent{ 124, 214, 138, 255 };
constexpr Color kStripe{ 255, 255, 255, 9 };
constexpr Color kFocusBack{ 34, 72, 45, 175 };
constexpr Color kBox{ 0, 0, 0, 120 };
constexpr Color kBoxEdge{ 72, 82, 75, 210 };

constexpr float kPad     = 30.0f;
constexpr float kRowH    = 42.0f;
constexpr float kFont    = 21.0f;
constexpr float kSmall   = 19.0f;
constexpr float kButtonH = 42.0f;

// Stale numery elementow. Dzieki nim zaznaczenie nie skacze, gdy zmienia sie lista na ekranie.
enum Id : int {
    kTabFirst = 10,
    kRefresh = 20, kRemove, kByAddress, kHostGame, kOverlay, kClose, kConnect, kBack,
    kPlayers = 40, kAddress, kGoTo, kSummon, kStage, kGiveBattery, kGiveBandage, kInvite, kSettings, kLeave,
    kNick = 60, kMicMode, kVolume, kRange, kShareStage, kRespawn, kShareWorld, kLanguage,
    kHostVia = 80, kHostNick, kHostPort, kHostStart, kHostClose,
    kJoinIp = 90, kJoinPort, kJoinStart, kJoinClose,
    kLeaveYes = 100, kLeaveNo,
    kLineFirst = 1000
};

std::string HostKey(const std::string& ip, uint16_t port) { return ip + ":" + std::to_string(port); }

std::string GameCount(size_t n) {
    if (!IsPolish()) return std::to_string(n) + (n == 1 ? " game" : " games");
    const size_t tens = n % 100, ones = n % 10;
    const char* word = n == 1 ? " gra" : (ones >= 2 && ones <= 4 && (tens < 12 || tens > 14) ? " gry" : " gier");
    return std::to_string(n) + word;
}

std::string Stage(const std::string& checkpoint) { return checkpoint.empty() ? Tr("Menu główne", "Main menu") : checkpoint; }

std::string OnOff(bool on) { return on ? Tr("Włączone", "On") : Tr("Wyłączone", "Off"); }

const char* MicMode(int mode) { return mode == 1 ? Tr("Otwarty mikrofon", "Open mic") : (mode == 2 ? Tr("Wyciszony", "Muted") : Tr("Przytrzymaj V", "Hold V")); }

Rect Inset(const Rect& r, float x, float y) { return { r.x + x, r.y + y, r.w - 2.0f * x, r.h - 2.0f * y }; }

} // namespace

void CoopMenu::Open(const HudSnapshot& snap) {
    m_open          = true;
    m_session       = snap.isRunning || snap.steamInLobby;
    m_showAddress   = false;
    m_hostSteam     = snap.steamReady;
    m_lastRefreshMs = 0;
    GoTo(m_session ? Page::Session : Page::Browser);
}

void CoopMenu::Close() {
    m_open   = false;
    m_editId = 0;
    m_picture.reset();
}

void CoopMenu::GoTo(Page page) {
    m_page   = page;
    m_popup  = Popup::None;
    m_focus  = 0;
    m_scroll = 0;
    m_editId = 0;
    m_selected.clear();
    Consume();
}

void CoopMenu::ShowPopup(Popup popup) {
    m_popup  = popup;
    m_focus  = 0;
    m_editId = 0;
    Consume();
}

void CoopMenu::Frame(const MenuInput& in, float screenW, CoopConfig& cfg, const HudMenuCallbacks& cb, const HudSnapshot& snap) {
    if (!m_open) return;
    m_in   = in;
    m_cfg  = &cfg;
    m_cb   = &cb;
    m_snap = &snap;

    const bool session = snap.isRunning || snap.steamInLobby;
    if (session != m_session) {
        m_session = session;
        GoTo(session ? Page::Session : Page::Browser);
    }
    // Klikniecie obok pola konczy pisanie tak samo jak Enter
    if (IsEditing() && m_in.edit == MenuInput::Edit::Typing && m_in.click) m_in.edit = MenuInput::Edit::Accept;
    m_commitId = 0;
    if (IsEditing() && m_in.edit == MenuInput::Edit::Accept && !m_editBuf.empty()) {
        m_commitId  = m_editId;
        m_commitBuf = m_editBuf;
    }
    if (m_in.edit == MenuInput::Edit::Accept || m_in.edit == MenuInput::Edit::Cancel) m_editId = 0;

    if (m_in.back) {
        if (m_popup != Popup::None) {
            ShowPopup(Popup::None);
        } else if (m_page == Page::Browser || m_page == Page::Session) {
            Close();
            return;
        } else {
            GoTo(Page::Session);
        }
    }

    const float w = std::min(1560.0f, screenW - 90.0f);
    const Rect  panel{ std::round((screenW - w) * 0.5f), 112.0f, w, 872.0f };
    m_draw      = {};
    m_draw.area = panel;
    m_widgets.clear();
    m_help.clear();

    m_live = m_popup == Popup::None;
    switch (m_page) {
        case Page::Browser:  DrawBrowser(panel);  break;
        case Page::Session:  DrawSession(panel);  break;
        case Page::Players:  DrawPlayers(panel);  break;
        case Page::Friends:  DrawFriends(panel);  break;
        case Page::Settings: DrawFrame(panel, Tr("USTAWIENIA", "SETTINGS"), {}, false); DrawSettings(panel, panel.y + 82.0f); break;
    }
    if (m_page == Page::Settings && Button(kBack, { panel.x + kPad, panel.y + panel.h - 72.0f, 130.0f, kButtonH }, Tr("Wróć", "Back")))
        GoTo(Page::Session);

    if (m_popup != Popup::None && m_open) {
        m_draw.Fill(panel, { 0, 0, 0, 165 });
        // Okienko otwarte w tej klatce nie moze zareagowac na klikniecie, ktore je otworzylo (Consume)
        m_widgets.clear();
        m_help.clear();
        m_live = true;
        const float pw = std::min(980.0f, w - 40.0f), ph = m_popup == Popup::Leave ? 260.0f : 400.0f;
        const Rect box{ std::round(panel.x + (w - pw) * 0.5f), std::round(panel.y + (panel.h - ph) * 0.42f), pw, ph };
        switch (m_popup) {
            case Popup::Host:    DrawHostPopup(box);    break;
            case Popup::Address: DrawAddressPopup(box); break;
            default:             DrawLeavePopup(box);   break;
        }
    }
    if (!m_open) return;
    Navigate();

    // Pole, ktorego nie ma juz na ekranie, nie moze dalej zabierac klawiatury
    if (IsEditing() && std::none_of(m_widgets.begin(), m_widgets.end(), [&](const Widget& v) { return v.id == m_editId; })) m_editId = 0;
    if (!m_picture || !(*m_picture == m_draw)) m_picture = std::make_shared<const ui::Canvas>(m_draw);
}

// Strzalki przechodza do najblizszego elementu w danym kierunku. Lewo i prawo zuzywa wczesniej Choice().
void CoopMenu::Navigate() {
    const auto current = std::find_if(m_widgets.begin(), m_widgets.end(), [&](const Widget& w) { return w.id == m_focus; });
    if (current == m_widgets.end()) {
        const auto first = std::find_if(m_widgets.begin(), m_widgets.end(),
                                        [](const Widget& w) { return w.id < kTabFirst || w.id >= kRefresh; });
        m_focus = first != m_widgets.end() ? first->id : (m_widgets.empty() ? 0 : m_widgets.front().id);
        return;
    }
    if (IsEditing() || !(m_in.up || m_in.down || m_in.left || m_in.right)) return;

    const Rect  from   = current->rect;
    const float fromCy = from.y + from.h * 0.5f;
    const Widget* best = nullptr;
    const Widget* wrap = nullptr;
    float bestCost = 0.0f, wrapCost = 0.0f;
    for (const auto& w : m_widgets) {
        if (w.id == m_focus) continue;
        const float dy = w.rect.y + w.rect.h * 0.5f - fromCy;
        const float dx = w.rect.x - from.x;
        float cost = 0.0f;
        if (m_in.up || m_in.down) {
            const float ahead = m_in.down ? dy : -dy;
            // Za ostatnim elementem wracamy na drugi koniec ekranu
            const float wrapDistance = ahead * 10.0f + std::fabs(dx) * 0.1f;
            if (ahead < -4.0f && (!wrap || wrapDistance < wrapCost)) { wrap = &w; wrapCost = wrapDistance; }
            if (ahead <= 4.0f) continue;
            cost = ahead * 10.0f + std::fabs(dx) * 0.1f;
        } else {
            const float ahead = m_in.right ? dx : -dx;
            if (ahead <= 4.0f || std::fabs(dy) > 12.0f) continue;
            cost = ahead;
        }
        if (!best || cost < bestCost) { best = &w; bestCost = cost; }
    }
    if (best)      m_focus = best->id;
    else if (wrap) m_focus = wrap->id;
}

// --- Klocki ---

bool CoopMenu::Focus(int id, const Rect& r, bool onHover) {
    if (!m_live) return false;
    m_widgets.push_back({ id, r });
    if (onHover && m_in.mouseMoved && !IsEditing() && r.Contains(m_in.mouseX, m_in.mouseY)) m_focus = id;
    return m_focus == id;
}

bool CoopMenu::Activated(int id, const Rect& r, bool focused) {
    if (!m_live) return false;
    if (m_in.click && r.Contains(m_in.mouseX, m_in.mouseY)) {
        m_focus = id;
        Consume();
        return true;
    }
    if (!focused || !m_in.enter) return false;
    Consume();
    return true;
}

bool CoopMenu::Button(int id, const Rect& r, const std::string& label, bool enabled) {
    const bool focused = enabled && Focus(id, r);
    m_draw.Fill(r, focused ? kFocusBack : kBox, focused ? kAccent : (enabled ? kBoxEdge : Color{ 46, 52, 48, 200 }));
    m_draw.Text(Inset(r, 6.0f, 0.0f), label, enabled ? kText : kOff, kSmall, Align::Center);
    return enabled && Activated(id, r, focused);
}

void CoopMenu::RowBack(const Rect& r, bool focused) {
    if (focused) {
        m_draw.Fill(r, kFocusBack);
        m_draw.Fill({ r.x, r.y, 3.0f, r.h }, kAccent);
    } else if (static_cast<int>(std::lround(r.y / kRowH)) % 2) {
        m_draw.Fill(r, kStripe);
    }
}

bool CoopMenu::Row(int id, const Rect& r, const std::string& label, const std::string& value, const std::string& help, bool enabled) {
    const bool focused = Focus(id, r);
    RowBack(r, focused);
    m_draw.Text(Inset(r, 14.0f, 0.0f), label, enabled ? kText : kOff, kFont);
    m_draw.Text(Inset(r, 14.0f, 0.0f), value, enabled ? kDim : kOff, kSmall, Align::Right);
    if (focused) m_help = help;
    return Activated(id, r, focused) && enabled;
}

int CoopMenu::Choice(int id, const Rect& r, const std::string& label, const std::string& value, const std::string& help) {
    const bool focused = Focus(id, r);
    RowBack(r, focused);
    const float split = std::round(r.w * 0.40f);
    const Rect  box{ r.x + split, r.y + 2.0f, r.w - split - 4.0f, r.h - 4.0f };
    m_draw.Text({ r.x + 14.0f, r.y, split - 20.0f, r.h }, label, kText, kFont);
    m_draw.Fill(box, kBox, focused ? kAccent : kBoxEdge);
    m_draw.Text({ box.x + 14.0f, box.y, 24.0f, box.h }, "<", focused ? kAccent : kDim, kFont);
    m_draw.Text({ box.x + box.w - 38.0f, box.y, 24.0f, box.h }, ">", focused ? kAccent : kDim, kFont, Align::Right);
    m_draw.Text(Inset(box, 44.0f, 0.0f), value, kText, kFont, Align::Center);
    if (focused) m_help = help;
    if (!m_live) return 0;

    // Lewy przycisk idzie dalej, prawy cofa. Klikniecie w "<" tez cofa.
    if (r.Contains(m_in.mouseX, m_in.mouseY) && (m_in.click || m_in.rightClick)) {
        const bool lower = m_in.rightClick || Rect{ box.x, box.y, 48.0f, box.h }.Contains(m_in.mouseX, m_in.mouseY);
        m_focus = id;
        Consume();
        return lower ? -1 : 1;
    }
    if (!focused) return 0;
    const int step = m_in.left ? -1 : ((m_in.right || m_in.enter) ? 1 : 0);
    m_in.left = m_in.right = m_in.enter = false;
    return step;
}

bool CoopMenu::TextRow(int id, const Rect& r, const std::string& label, const std::string& value, const std::string& help,
                       Field field, size_t limit) {
    const bool focused = Focus(id, r);
    const bool accepted = m_live && m_commitId == id;
    const bool editing  = m_editId == id;
    RowBack(r, focused);
    const float split = std::round(r.w * 0.40f);
    const Rect  box{ r.x + split, r.y + 2.0f, r.w - split - 4.0f, r.h - 4.0f };
    m_draw.Text({ r.x + 14.0f, r.y, split - 20.0f, r.h }, label, kText, kFont);
    m_draw.Fill(box, editing ? Color{ 18, 40, 25, 220 } : kBox, focused ? kAccent : kBoxEdge);
    m_draw.Text(Inset(box, 14.0f, 0.0f), editing ? m_editBuf + "_" : (accepted ? m_commitBuf : value), kText, kFont);
    if (focused) m_help = editing ? Tr("Enter zapisuje, Esc anuluje.", "Enter saves, Esc cancels.") : help;
    if (accepted || editing) return accepted;

    if (Activated(id, r, focused)) {
        m_editId    = id;
        m_editField = field;
        m_editLimit = limit;
        m_editBuf   = value;
    }
    return false;
}

std::string CoopMenu::Table(const Rect& r, const std::vector<Column>& columns, const std::vector<Line>& lines, const std::string& empty) {
    constexpr float kHead = 36.0f, kLine = 38.0f;
    const float inner = r.w - 18.0f; // miejsce na pasek przewijania
    m_draw.Fill({ r.x, r.y, r.w, kHead }, { 255, 255, 255, 13 });
    m_draw.Fill({ r.x, r.y + kHead - 1.0f, r.w, 1.0f }, kEdge);
    float x = r.x;
    for (const auto& c : columns) {
        m_draw.Text({ x + 12.0f, r.y, inner * c.width - 24.0f, kHead }, c.title, kDim, kSmall, c.align);
        x += inner * c.width;
        if (&c != &columns.back()) m_draw.Fill({ x, r.y + 7.0f, 1.0f, kHead - 14.0f }, kEdge);
    }

    const int count = static_cast<int>(lines.size());
    if (count == 0) {
        m_draw.Text({ r.x, r.y + kHead + 60.0f, r.w, 40.0f }, empty, kDim, kFont, Align::Center);
        m_selected.clear();
        return {};
    }
    const int visible = std::max(1, static_cast<int>((r.h - kHead) / kLine));
    int index = -1;
    for (int i = 0; i < count; ++i) if (lines[static_cast<size_t>(i)].key == m_selected) index = i;

    // Strzalki chodza po calej liscie, takze poza widoczna czescia
    const bool listFocused = m_live && m_focus >= kLineFirst;
    bool moved = false;
    if (listFocused && index >= 0 && ((m_in.down && index + 1 < count) || (m_in.up && index > 0))) {
        index += m_in.down ? 1 : -1;
        m_in.down = m_in.up = false;
        moved = true;
    } else if (listFocused && index < 0) {
        index = std::min(count - 1, m_scroll);
        moved = true;
    }
    if (moved) m_scroll = std::clamp(m_scroll, index - visible + 1, index);
    if (m_live && m_in.wheel && r.Contains(m_in.mouseX, m_in.mouseY)) m_scroll -= m_in.wheel;
    m_scroll = std::clamp(m_scroll, 0, std::max(0, count - visible));
    if (index >= 0) m_selected = lines[static_cast<size_t>(index)].key;
    // Caly wykaz jest jednym elementem nawigacji: w gore i w dol z jego krancow wychodzi sie do przyciskow
    if (m_live) {
        const int   shown = index >= 0 ? std::clamp(index - m_scroll, 0, visible - 1) : 0;
        const Rect  where{ r.x, r.y + kHead + shown * kLine, r.w, kLine };
        m_widgets.push_back({ kLineFirst, where });
        if (listFocused) m_focus = kLineFirst;
    }

    std::string activated;
    for (int i = m_scroll; i < std::min(count, m_scroll + visible); ++i) {
        const auto& line = lines[static_cast<size_t>(i)];
        const Rect  row{ r.x, r.y + kHead + (i - m_scroll) * kLine, inner, kLine };
        const bool  hover = m_live && row.Contains(m_in.mouseX, m_in.mouseY);
        if (hover && m_in.click) {
            const bool twice = m_lastClickKey == line.key && m_in.nowMs - m_lastClickMs < 450;
            m_lastClickKey = twice ? std::string() : line.key;
            m_lastClickMs  = m_in.nowMs;
            m_selected     = line.key;
            m_focus        = kLineFirst;
            if (twice) activated = line.key;
            Consume();
        }
        const bool chosen = m_selected == line.key;
        if (chosen) {
            m_draw.Fill(row, m_focus == kLineFirst || !m_live ? kFocusBack : Color{ 34, 72, 45, 90 });
            m_draw.Fill({ row.x, row.y, 3.0f, row.h }, kAccent);
        } else if (hover) {
            m_draw.Fill(row, { 255, 255, 255, 18 });
        } else if (i % 2) {
            m_draw.Fill(row, kStripe);
        }
        x = row.x;
        for (size_t c = 0; c < columns.size() && c < line.cells.size(); ++c) {
            const float cw = inner * columns[c].width;
            const bool  last = c + 1 == columns.size();
            m_draw.Text({ x + 12.0f, row.y, cw - 24.0f, row.h }, line.cells[c],
                        last && line.tint.a ? line.tint : (c == 0 ? kText : kDim), kSmall, columns[c].align);
            x += cw;
        }
    }
    if (count > visible) {
        const float track = r.h - kHead - 4.0f;
        const float size  = std::max(30.0f, track * static_cast<float>(visible) / static_cast<float>(count));
        const float at    = (track - size) * static_cast<float>(m_scroll) / static_cast<float>(count - visible);
        m_draw.Fill({ r.x + r.w - 9.0f, r.y + kHead + 2.0f, 7.0f, track }, { 255, 255, 255, 14 });
        m_draw.Fill({ r.x + r.w - 9.0f, r.y + kHead + 2.0f + at, 7.0f, size }, { 150, 160, 153, 220 });
    }
    if (m_live && m_focus == kLineFirst && m_in.enter && !m_selected.empty()) {
        Consume();
        activated = m_selected;
    }
    return activated;
}

void CoopMenu::DrawFrame(const Rect& r, const std::string& title, const std::string& note, bool popup) {
    m_draw.Fill(r, popup ? kPopup : kPanel, kEdge);
    m_draw.Corners(r, kCorner, popup ? 24.0f : 40.0f, 3.0f);
    m_draw.Fill({ r.x + kPad, r.y + 34.0f, 11.0f, 11.0f }, popup ? kAccent : kTitle);
    m_draw.Text({ r.x + kPad + 22.0f, r.y + 18.0f, r.w * 0.6f, 44.0f }, title, popup ? kText : kTitle, popup ? 25.0f : 30.0f);
    m_draw.Text({ r.x + r.w * 0.5f, r.y + 18.0f, r.w * 0.5f - kPad, 44.0f }, note, kDim, kSmall, Align::Right);
}

void CoopMenu::Help(const Rect& panel, const std::string& fallback) {
    m_draw.Text({ panel.x + kPad + 6.0f, panel.y + panel.h - 124.0f, panel.w - 2.0f * kPad, 32.0f },
                m_help.empty() ? fallback : m_help, m_help.empty() ? kDim : kText, kSmall);
}

// --- Dane list ---

const net::LanHost* CoopMenu::FindHost(const std::string& key) const {
    for (const auto& h : m_snap->lanHosts) {
        if (HostKey(h.ip, h.port) == key) return &h;
        for (const auto& other : h.also) if (HostKey(other.ip, other.port) == key) return &h;
    }
    return nullptr;
}

std::vector<CoopMenu::Line> CoopMenu::LanLines() const {
    std::vector<Line> out;
    for (const auto& h : m_snap->lanHosts) {
        out.push_back({ HostKey(h.ip, h.port),
                        { Tr("Gra gracza ", "Game by ") + h.playerName, h.busy ? "2/2" : "1/2", Stage(h.checkpointName), std::to_string(h.pingMs) + " ms" },
                        h.pingMs < 80 ? kAccent : Color{ 226, 190, 98, 255 } });
    }
    return out;
}

std::vector<CoopMenu::Line> CoopMenu::RecentLines() const {
    std::vector<Line> out;
    for (const auto& r : m_cfg->recentHosts) {
        const std::string key  = HostKey(r.ip, r.port);
        const auto*       live = FindHost(key);
        out.push_back({ key,
                        { r.name.empty() ? r.ip : r.name, key, live ? Stage(live->checkpointName) : "-",
                          live ? (live->busy ? Tr("Zajęta", "Full") : std::to_string(live->pingMs) + " ms") : "Offline" },
                        live ? (live->busy ? Color{ 226, 190, 98, 255 } : kAccent) : kOff });
    }
    return out;
}

std::vector<CoopMenu::Line> CoopMenu::FriendLines() const {
    std::vector<Line> out;
    for (int group = 2; group >= 0; --group) { // najpierw ci, do ktorych da sie dolaczyc
        for (const auto& f : m_snap->steamFriends) {
            if ((f.lobbyId ? 2 : (f.inOutlast2 ? 1 : 0)) != group) continue;
            out.push_back({ std::to_string(f.steamId),
                            { f.name, group == 2 ? Tr("Czeka w lobby", "Waiting in a lobby") : (group == 1 ? Tr("Gra w Outlast 2", "Playing Outlast 2") : Tr("Dostępny", "Online")),
                              group == 2 ? Tr("Dołącz", "Join") : Tr("Zaproś", "Invite") },
                            group == 2 ? kAccent : (group == 1 ? kText : kDim) });
        }
    }
    return out;
}

void CoopMenu::Connect(const std::string& key) {
    const auto colon = key.rfind(':');
    if (colon == std::string::npos) return;
    m_cfg->hostIp = key.substr(0, colon);
    m_cfg->port   = static_cast<uint16_t>(std::stoi(key.substr(colon + 1)));
    if (m_cb->onSaveConfig) m_cb->onSaveConfig();
    if (m_cb->onJoinHost)   m_cb->onJoinHost();
}

void CoopMenu::ConnectFriend(const std::string& key) {
    for (const auto& f : m_snap->steamFriends) {
        if (std::to_string(f.steamId) != key) continue;
        if (f.lobbyId) { if (m_cb->onSteamJoinLobby)    m_cb->onSteamJoinLobby(f.lobbyId); }
        else           { if (m_cb->onSteamInviteFriend) m_cb->onSteamInviteFriend(f.steamId); }
        return;
    }
}

void CoopMenu::Refresh(bool force) {
    const bool steam = m_page == Page::Friends || (m_page == Page::Browser && m_tab == Tab::Steam);
    const bool lan   = m_page == Page::Browser && (m_tab == Tab::Lan || m_tab == Tab::Recent);
    if ((!steam && !lan) || (!force && m_lastRefreshMs && m_in.nowMs - m_lastRefreshMs < (steam ? 10000u : 5000u))) return;
    if (lan && m_snap->lanSearching) return;
    m_lastRefreshMs = m_in.nowMs;
    if (steam && m_cb->onSteamRefreshFriends) m_cb->onSteamRefreshFriends();
    if (lan && m_cb->onSearchLan)             m_cb->onSearchLan();
}

// --- Strony ---

void CoopMenu::DrawBrowser(const Rect& r) {
    const char* const kTabs[] = { Tr("Gry w sieci", "LAN games"), Tr("Ostatnie", "Recent"), Tr("Znajomi Steam", "Steam friends"), Tr("Ustawienia", "Settings") };
    const Tab before = m_tab;
    if (m_live && m_in.tab) m_tab = static_cast<Tab>((static_cast<int>(m_tab) + 1) % static_cast<int>(Tab::Count));

    const auto lines = m_tab == Tab::Lan ? LanLines() : (m_tab == Tab::Recent ? RecentLines()
                     : (m_tab == Tab::Steam ? FriendLines() : std::vector<Line>{}));
    std::string note;
    if (m_tab == Tab::Lan)   note = lines.empty() && m_snap->lanSearching ? Tr("Szukam...", "Searching...") : GameCount(lines.size());
    if (m_tab == Tab::Settings) note = "v" O2COOP_VERSION;
    if (m_tab == Tab::Steam) note = Tr("Dostępni znajomi: ", "Friends online: ") + std::to_string(lines.size());
    DrawFrame(r, Tr("CO-OP: ZNAJDŹ GRĘ", "CO-OP: FIND A GAME"), note, false);

    float x = r.x + kPad;
    const float tabY = r.y + 78.0f;
    m_draw.Fill({ x, tabY + 41.0f, r.w - 2.0f * kPad, 1.0f }, kEdge);
    for (int i = 0; i < static_cast<int>(Tab::Count); ++i) {
        const Rect tab{ x, tabY, ui::Canvas::TextWidth(kTabs[i], kSmall) + 44.0f, 41.0f };
        const bool active  = static_cast<int>(before) == i;
        const bool focused = Focus(kTabFirst + i, tab);
        if (active)       m_draw.Fill(tab, { 255, 255, 255, 20 });
        else if (focused) m_draw.Fill(tab, { 34, 72, 45, 120 });
        if (active || focused) m_draw.Fill({ tab.x, tab.y + 39.0f, tab.w, 2.0f }, focused ? kAccent : kTitle);
        m_draw.Text(tab, kTabs[i], active || focused ? kText : kDim, kSmall, Align::Center);
        if (Activated(kTabFirst + i, tab, focused)) m_tab = static_cast<Tab>(i);
        x += tab.w + 6.0f;
    }

    const Rect  table{ r.x + kPad, tabY + 56.0f, r.w - 2.0f * kPad, r.h - 78.0f - 56.0f - 140.0f };
    const float by = r.y + r.h - 72.0f;
    float left = r.x + kPad, right = r.x + r.w - kPad;
    const auto leftButton = [&](int id, const char* label, float w, bool enabled = true) {
        const bool hit = Button(id, { left, by, w, kButtonH }, label, enabled);
        left += w + 12.0f;
        return hit;
    };
    const auto rightButton = [&](int id, const char* label, float w, bool enabled = true) {
        right -= w;
        const bool hit = Button(id, { right, by, w, kButtonH }, label, enabled);
        right -= 12.0f;
        return hit;
    };

    std::string run;
    if (before == Tab::Lan || before == Tab::Recent) {
        const bool lan = before == Tab::Lan;
        const std::vector<Column> columns = lan
            ? std::vector<Column>{ { Tr("Nazwa gry", "Game"), 0.50f, Align::Left }, { Tr("Gracze", "Players"), 0.10f, Align::Left }, { Tr("Etap", "Chapter"), 0.28f, Align::Left }, { "Ping", 0.12f, Align::Left } }
            : std::vector<Column>{ { Tr("Gracz", "Player"), 0.32f, Align::Left }, { Tr("Adres", "Address"), 0.28f, Align::Left }, { Tr("Etap", "Chapter"), 0.26f, Align::Left }, { Tr("Stan", "Status"), 0.14f, Align::Left } };
        run = Table(table, columns, lines, !lan ? Tr("Tu pojawią się gry, do których dołączysz po sieci.", "Network games you join will show up here.")
                                         : (m_snap->lanSearching ? Tr("Szukam gier w sieci...", "Looking for games...") : Tr("Nie widać żadnej gry w tej sieci.", "No games found on this network.")));
        const auto* host = FindHost(m_selected);
        const bool  joinable = !m_selected.empty() && !(host && host->busy);
        std::string about = lan ? Tr("Gry w domowej sieci i w Radmin VPN. Wybierz grę i kliknij Połącz albo kliknij ją dwa razy.", "Games on your home network and Radmin VPN. Select a game and click Connect, or double-click it.")
                                : Tr("Gry, z którymi udało się połączyć. Stan pokazuje, czy Host jest teraz dostępny.", "Games you have connected to. Status shows whether the host is available now.");
        if (host) about = host->playerName + " (" + m_selected + ")" + (host->busy ? Tr(" gra już z kimś innym.", " is already playing with someone else.") : Tr(" czeka na drugiego gracza.", " is waiting for a second player."));
        Help(r, about);

        if (leftButton(kRefresh, Tr("Odśwież", "Refresh"), 130.0f) || (m_live && m_in.refresh)) Refresh(true);
        if (!lan && leftButton(kRemove, Tr("Usuń", "Remove"), 110.0f, !m_selected.empty())) {
            std::erase_if(m_cfg->recentHosts, [&](const RecentHost& h) { return HostKey(h.ip, h.port) == m_selected; });
            m_selected.clear();
            if (m_cb->onSaveConfig) m_cb->onSaveConfig();
        }
        if (leftButton(kByAddress, Tr("Dołącz po adresie", "Join by address"), 246.0f)) ShowPopup(Popup::Address);
        if (leftButton(kHostGame, Tr("Hostuj grę", "Host game"), 170.0f)) ShowPopup(Popup::Host);
        if (rightButton(kConnect, Tr("Połącz", "Connect"), 150.0f, joinable)) run = m_selected;
        if (!run.empty() && joinable) Connect(run);
    } else if (before == Tab::Steam) {
        run = Table(table, { { Tr("Znajomy", "Friend"), 0.52f, Align::Left }, { Tr("Stan", "Status"), 0.30f, Align::Left }, { Tr("Akcja", "Action"), 0.18f, Align::Left } }, lines,
                    m_snap->steamReady ? Tr("Żaden znajomy nie jest teraz dostępny.", "No friends are online right now.") : Tr("Steam nie działa. Uruchom grę przez Steam.", "Steam is not available. Start the game through Steam."));
        bool lobby = false;
        for (const auto& f : m_snap->steamFriends) lobby |= f.lobbyId && std::to_string(f.steamId) == m_selected;
        Help(r, Tr("Zaproszenie zakłada lobby i wysyła znajomemu wiadomość na Steamie.", "An invite creates a lobby and sends your friend a message on Steam."));
        if (leftButton(kRefresh, Tr("Odśwież", "Refresh"), 130.0f) || (m_live && m_in.refresh)) Refresh(true);
        if (leftButton(kOverlay, Tr("Nakładka Steam", "Steam overlay"), 210.0f, m_snap->steamReady) && m_cb->onSteamInviteOverlay) m_cb->onSteamInviteOverlay();
        if (leftButton(kHostGame, Tr("Hostuj grę", "Host game"), 170.0f)) ShowPopup(Popup::Host);
        if (rightButton(kConnect, lobby ? Tr("Dołącz", "Join") : Tr("Zaproś", "Invite"), 150.0f, !m_selected.empty())) run = m_selected;
        if (!run.empty()) ConnectFriend(run);
    } else {
        DrawSettings(r, table.y);
    }
    if (rightButton(kClose, Tr("Zamknij", "Close"), 130.0f)) Close();

    if (m_tab != before) {
        m_selected.clear();
        m_scroll        = 0;
        m_editId        = 0;
        m_lastRefreshMs = 0;
        m_focus         = kTabFirst + static_cast<int>(m_tab);
    }
    if (m_open && m_live) Refresh(false);
}

void CoopMenu::DrawSession(const Rect& r) {
    const auto& s = *m_snap;
    std::string note = s.isConnected ? Tr("Połączono", "Connected") : Tr("Czekam na gracza", "Waiting for a player");
    if (!s.isConnected && !s.isHost && !s.steamIsLobbyHost) note = Tr("Łączenie...", "Connecting...");
    if (s.isConnected && s.rttMs >= 0) note += ", " + std::to_string(s.rttMs) + " ms";
    if (s.isConnected && s.lossPercent >= 3) note += Tr(", straty ", ", loss ") + std::to_string(s.lossPercent) + "%";
    const bool host = s.steamInLobby ? s.steamIsLobbyHost : s.isHost;
    DrawFrame(r, host ? Tr("HOSTUJESZ GRĘ", "HOSTED SESSION") : Tr("GRASZ W CO-OP", "CO-OP SESSION"), note, false);

    Rect row{ r.x + kPad, r.y + 82.0f, r.w - 2.0f * kPad, kRowH };
    const auto next = [&] { const Rect at = row; row.y += kRowH; return at; };
    const std::string alone = Tr("Najpierw musi dołączyć drugi gracz.", "A second player has to join first.");
    const auto need = [&](const char* help) { return s.isConnected ? std::string(help) : alone; };

    if (Row(kPlayers, next(), Tr("Gracze (", "Players (") + std::string(s.isConnected ? "2" : "1") + "/2)", s.isConnected ? s.partnerName : "", Tr("Kto gra i co się z nim dzieje.", "Who is playing and how they are doing.")))
        GoTo(Page::Players);
    if (s.isRunning && s.isHost && !s.isSteamP2P) {
        std::string address;
        for (const auto& ip : s.localAddresses) address += (address.empty() ? "" : "   ") + ip;
        if (address.empty()) address = Tr("brak sieci", "no network");
        if (Row(kAddress, next(), Tr("Adres: ", "Address: ") + (m_showAddress ? address : std::string("********")), "port " + std::to_string(m_cfg->port),
                m_showAddress ? Tr("Podaj znajomemu adres z waszej wspólnej sieci. W Radmin VPN zaczyna się od 26.", "Give your friend the address of the network you share. In Radmin VPN it starts with 26.")
                              : Tr("Naciśnij, żeby pokazać adres dla znajomego. Ukryty, żeby nie było go widać na streamie.", "Press to show the address for your friend. Hidden so it does not leak on stream.")))
            m_showAddress = !m_showAddress;
    }
    if (Row(kGoTo, next(), Tr("Idź do partnera", "Go to partner"), "F6", need(Tr("Stawia Cię tuż obok partnera.", "Puts you right next to your partner.")), s.isConnected) && m_cb->onTeleportToPartner) m_cb->onTeleportToPartner();
    if (Row(kSummon, next(), Tr("Przywołaj partnera", "Summon partner"), "F8", need(Tr("Stawia partnera tuż obok Ciebie.", "Puts your partner right next to you.")), s.isConnected) && m_cb->onSummonPartner) m_cb->onSummonPartner();
    if (Row(kStage, next(), Tr("Wyrównaj etap", "Sync chapter"), "F7", need(Tr("Klient wczytuje ten sam etap co Host. Pomaga, gdy coś się rozjechało.", "The client loads the same chapter as the host. Helps when something is out of sync.")), s.isConnected) && m_cb->onForceSyncMap) m_cb->onForceSyncMap();
    const auto item = [](int count, int key) {
        std::string text = count >= 0 ? Tr("masz ", "you have ") + std::to_string(count) : std::string();
        if (key) text += (text.empty() ? "" : ", ") + std::string(Tr("klawisz ", "key ")) + keys::Name(key);
        return text;
    };
    if (Row(kGiveBattery, next(), Tr("Daj baterię", "Give a battery"), item(s.numBatteries, m_cfg->giveBatteryKey), need(Tr("Oddaje partnerowi jedną baterię.", "Gives your partner one battery.")), s.isConnected) && m_cb->onGiveItem) m_cb->onGiveItem(0);
    if (Row(kGiveBandage, next(), Tr("Daj bandaż", "Give a bandage"), item(s.numBandages, m_cfg->giveBandageKey), need(Tr("Oddaje partnerowi jeden bandaż.", "Gives your partner one bandage.")), s.isConnected) && m_cb->onGiveItem) m_cb->onGiveItem(1);
    if (s.steamInLobby && !s.isConnected &&
        Row(kInvite, next(), Tr("Zaproś znajomego Steam", "Invite a Steam friend"), "", Tr("Lista znajomych, którym można wysłać zaproszenie.", "Friends you can send an invite to."))) {
        m_lastRefreshMs = 0;
        GoTo(Page::Friends);
    }
    if (Row(kSettings, next(), Tr("Ustawienia", "Settings"), "", Tr("Nick, rozmowy głosowe i zasady wspólnej gry.", "Name, voice chat and co-op rules."))) GoTo(Page::Settings);
    if (Row(kLeave, next(), Tr("Zakończ sesję", "End session"), "", Tr("Rozłącza was. Każdy gra dalej sam od miejsca, w którym stoi.", "Disconnects you. Each of you keeps playing alone from where you stand."))) ShowPopup(Popup::Leave);

    Help(r);
    if (Button(kClose, { r.x + kPad, r.y + r.h - 72.0f, 130.0f, kButtonH }, Tr("Zamknij", "Close"))) Close();
}

void CoopMenu::DrawPlayers(const Rect& r) {
    const auto& s = *m_snap;
    DrawFrame(r, Tr("GRACZE", "PLAYERS"), s.isConnected ? "2/2" : "1/2", false);
    const bool host = s.steamInLobby ? s.steamIsLobbyHost : s.isHost;
    std::vector<Line> lines;
    lines.push_back({ "me", { m_cfg->playerName + Tr(" (Ty)", " (You)"), host ? "Host" : Tr("Klient", "Client"), Stage(s.checkpointName), s.localSpeaking ? Tr("Mówi", "Talking") : "", "-" }, kDim });
    if (s.isConnected) {
        std::string state;
        if (s.hasRemoteState) {
            const auto flags = s.remoteState.moveFlags;
            if (flags & net::MF_Dead)        state = Tr("Nie żyje", "Dead");
            else if (flags & net::MF_Hiding) state = Tr("W kryjówce", "Hiding");
            else state = Tr("Zdrowie ", "Health ") + std::to_string(std::clamp(static_cast<int>(s.remoteState.health), 0, 100)) +
                         Tr("%, bateria ", "%, battery ") + std::to_string(static_cast<int>(s.remoteState.batteryPercent)) + "%";
        }
        lines.push_back({ "partner", { s.partnerName, host ? Tr("Klient", "Client") : "Host", Stage(s.partnerCheckpoint), s.remoteSpeaking ? Tr("Mówi", "Talking") : state,
                                       s.rttMs >= 0 ? std::to_string(s.rttMs) + " ms" : "-" }, kAccent });
    }
    Table({ r.x + kPad, r.y + 82.0f, r.w - 2.0f * kPad, r.h - 230.0f },
          { { Tr("Gracz", "Player"), 0.30f, Align::Left }, { Tr("Rola", "Role"), 0.10f, Align::Left }, { Tr("Etap", "Chapter"), 0.24f, Align::Left }, { Tr("Stan", "Status"), 0.26f, Align::Left }, { "Ping", 0.10f, Align::Left } },
          lines, {});
    if (Button(kBack, { r.x + kPad, r.y + r.h - 72.0f, 130.0f, kButtonH }, Tr("Wróć", "Back"))) GoTo(Page::Session);
}

void CoopMenu::DrawFriends(const Rect& r) {
    const auto lines = FriendLines();
    DrawFrame(r, Tr("ZAPROŚ ZNAJOMEGO", "INVITE A FRIEND"), Tr("Dostępni znajomi: ", "Friends online: ") + std::to_string(lines.size()), false);
    std::string run = Table({ r.x + kPad, r.y + 82.0f, r.w - 2.0f * kPad, r.h - 230.0f },
                            { { Tr("Znajomy", "Friend"), 0.52f, Align::Left }, { Tr("Stan", "Status"), 0.30f, Align::Left }, { Tr("Akcja", "Action"), 0.18f, Align::Left } }, lines,
                            m_snap->steamReady ? Tr("Żaden znajomy nie jest teraz dostępny.", "No friends are online right now.") : Tr("Steam nie działa. Uruchom grę przez Steam.", "Steam is not available. Start the game through Steam."));
    Help(r, Tr("Zaznacz znajomego i kliknij Zaproś albo kliknij go dwa razy.", "Select a friend and click Invite, or double-click them."));
    const float by = r.y + r.h - 72.0f;
    if (Button(kRefresh, { r.x + kPad + 142.0f, by, 130.0f, kButtonH }, Tr("Odśwież", "Refresh")) || (m_live && m_in.refresh)) Refresh(true);
    if (Button(kOverlay, { r.x + kPad + 284.0f, by, 210.0f, kButtonH }, Tr("Nakładka Steam", "Steam overlay"), m_snap->steamReady) && m_cb->onSteamInviteOverlay) m_cb->onSteamInviteOverlay();
    if (Button(kConnect, { r.x + r.w - kPad - 150.0f, by, 150.0f, kButtonH }, Tr("Zaproś", "Invite"), !m_selected.empty())) run = m_selected;
    if (!run.empty()) ConnectFriend(run);
    if (Button(kBack, { r.x + kPad, by, 130.0f, kButtonH }, Tr("Wróć", "Back"))) { GoTo(Page::Session); return; }
    Refresh(false);
}

void CoopMenu::DrawSettings(const Rect& r, float top) {
    auto& cfg = *m_cfg;
    bool  save = false;
    Rect  row{ r.x + kPad, top, r.w - 2.0f * kPad, kRowH };
    const auto next = [&] { const Rect at = row; row.y += kRowH; return at; };

    if (TextRow(kNick, next(), Tr("Nick", "Name"), cfg.playerName, Tr("Tak zobaczy Cię partner. Zmiana działa od następnego połączenia.", "This is how your partner sees you. Applies from the next connection."), Field::Text, 23)) {
        cfg.playerName = m_commitBuf;
        save = true;
    }
    if (const int d = Choice(kMicMode, next(), Tr("Mikrofon", "Microphone"), MicMode(cfg.voiceMode), Tr("Kiedy partner Cię słyszy.", "When your partner can hear you."))) {
        cfg.voiceMode = (cfg.voiceMode + d + 3) % 3;
        save = true;
    }
    if (const int d = Choice(kVolume, next(), Tr("Głośność partnera", "Partner volume"), std::to_string(std::lround(cfg.voiceVolume * 100.0f)) + "%", Tr("Jak głośno słyszysz partnera.", "How loud your partner sounds to you."))) {
        cfg.voiceVolume = std::clamp(std::round(cfg.voiceVolume * 10.0f + static_cast<float>(d)) / 10.0f, 0.0f, 2.0f);
        save = true;
    }
    if (const int d = Choice(kRange, next(), Tr("Zasięg głosu", "Voice range"), std::to_string(std::lround(cfg.voiceMaxDistMeters)) + " m", Tr("Z jakiej odległości słychać partnera. Im dalej stoi, tym jest cichszy.", "How far you can hear your partner. The farther away, the quieter."))) {
        cfg.voiceMaxDistMeters = std::clamp(cfg.voiceMaxDistMeters + static_cast<float>(d) * 4.0f, 8.0f, 60.0f);
        save = true;
    }
    if (Choice(kShareStage, next(), Tr("Wspólne etapy", "Shared chapters"), OnOff(cfg.autoSyncCheckpoint), Tr("Gdy jeden z was przejdzie dalej albo wczyta zapis, drugi idzie za nim.", "When one of you moves on or loads a save, the other one follows."))) {
        cfg.autoSyncCheckpoint = !cfg.autoSyncCheckpoint;
        save = true;
    }
    if (Choice(kRespawn, next(), Tr("Odrodzenie obok partnera", "Respawn near partner"), OnOff(cfg.autoRespawnNearPartner), Tr("Po śmierci wracasz do żywego partnera, a nie na początek etapu.", "After dying you return to your living partner, not to the last checkpoint."))) {
        cfg.autoRespawnNearPartner = !cfg.autoRespawnNearPartner;
        save = true;
    }
    if (Choice(kShareWorld, next(), Tr("Wspólny świat", "Shared world"), OnOff(cfg.syncDoors), Tr("Drzwi, przedmioty, wydarzenia i wrogowie są tacy sami u obu graczy.", "Doors, items, events and enemies are the same for both players."))) {
        cfg.syncDoors   = !cfg.syncDoors;
        cfg.syncEnemies = cfg.syncDoors;
        save = true;
    }
    if (Choice(kLanguage, next(), "Język / Language", IsPolish() ? "Polski" : "English", Tr("Język menu i komunikatów moda.", "Language of the mod's menu and messages."))) {
        cfg.language = IsPolish() ? "en" : "pl";
        SetLanguage(cfg.language);
        save = true;
    }
    const auto keyName = [](int key) { return key ? keys::Name(key) : std::string(Tr("brak", "none")); };
    Help(r, Tr("Klawisze: T czat, V mikrofon, ", "Keys: T chat, V microphone, ") + keyName(cfg.pingKey) + Tr(" zaznacz miejsce, ", " mark a spot, ") + keyName(cfg.giveBatteryKey) + Tr(" daj baterię, ", " give a battery, ") +
            keyName(cfg.giveBandageKey) + Tr(" daj bandaż.", " give a bandage."));
    if (save && m_cb->onSaveConfig) m_cb->onSaveConfig();
}

// --- Okienka ---

void CoopMenu::DrawHostPopup(const Rect& r) {
    DrawFrame(r, Tr("HOSTUJ GRĘ", "HOST A GAME"), {}, true);
    Rect row{ r.x + kPad, r.y + 82.0f, r.w - 2.0f * kPad, kRowH };
    const auto next = [&] { const Rect at = row; row.y += kRowH; return at; };
    const bool steam = m_hostSteam && m_snap->steamReady;
    if (Choice(kHostVia, next(), Tr("Połączenie", "Connection"), steam ? "Steam" : Tr("LAN lub VPN", "LAN or VPN"),
               !m_snap->steamReady ? Tr("Steam nie działa, więc zostaje sieć lokalna albo VPN.", "Steam is not available, so only a local network or VPN will work.")
               : steam ? Tr("Najprościej: zapraszasz znajomego ze Steama.", "The easiest way: invite a friend from Steam.") : Tr("Dla sieci domowej, Radmin VPN albo otwartego portu.", "For a home network, Radmin VPN or an open port.")))
        m_hostSteam = !steam;
    if (TextRow(kHostNick, next(), Tr("Nick", "Name"), m_cfg->playerName, Tr("Tak będzie się nazywać Twoja gra na liście.", "Your game will be listed under this name."), Field::Text, 23)) {
        m_cfg->playerName = m_commitBuf;
        if (m_cb->onSaveConfig) m_cb->onSaveConfig();
    }
    if (!steam && TextRow(kHostPort, next(), "Port", std::to_string(m_cfg->port), Tr("Zwykle nie trzeba go zmieniać. U obu graczy musi być taki sam.", "You rarely need to change it. Both players must use the same one."), Field::Digits, 5)) {
        const int port = std::atoi(m_commitBuf.c_str());
        if (port > 0 && port <= 65535) m_cfg->port = static_cast<uint16_t>(port);
        if (m_cb->onSaveConfig) m_cb->onSaveConfig();
    }
    Help(r);
    const float by = r.y + r.h - 72.0f;
    if (Button(kHostStart, { r.x + r.w - kPad - 292.0f, by, 150.0f, kButtonH }, "Start")) {
        ShowPopup(Popup::None);
        if (steam) { if (m_cb->onSteamCreateLobby) m_cb->onSteamCreateLobby(); }
        else       { if (m_cb->onStartHost)        m_cb->onStartHost(); }
        return;
    }
    if (Button(kHostClose, { r.x + r.w - kPad - 130.0f, by, 130.0f, kButtonH }, Tr("Zamknij", "Close"))) ShowPopup(Popup::None);
}

void CoopMenu::DrawAddressPopup(const Rect& r) {
    DrawFrame(r, Tr("DOŁĄCZ PO ADRESIE", "JOIN BY ADDRESS"), {}, true);
    Rect row{ r.x + kPad, r.y + 82.0f, r.w - 2.0f * kPad, kRowH };
    if (TextRow(kJoinIp, row, Tr("Adres Hosta", "Host address"), m_cfg->hostIp, Tr("Host widzi swój adres w menu Co-op, gdy hostuje grę.", "The host can see their address in the Co-op menu while hosting."), Field::Ip, 15)) m_cfg->hostIp = m_commitBuf;
    row.y += kRowH;
    if (TextRow(kJoinPort, row, "Port", std::to_string(m_cfg->port), Tr("Taki sam jak u Hosta.", "Same as the host's."), Field::Digits, 5)) {
        const int port = std::atoi(m_commitBuf.c_str());
        if (port > 0 && port <= 65535) m_cfg->port = static_cast<uint16_t>(port);
    }
    Help(r);
    const float by = r.y + r.h - 72.0f;
    if (Button(kJoinStart, { r.x + r.w - kPad - 292.0f, by, 150.0f, kButtonH }, Tr("Połącz", "Connect"))) {
        ShowPopup(Popup::None);
        Connect(HostKey(m_cfg->hostIp, m_cfg->port));
        return;
    }
    if (Button(kJoinClose, { r.x + r.w - kPad - 130.0f, by, 130.0f, kButtonH }, Tr("Zamknij", "Close"))) ShowPopup(Popup::None);
}

void CoopMenu::DrawLeavePopup(const Rect& r) {
    DrawFrame(r, Tr("ZAKOŃCZYĆ SESJĘ?", "END SESSION?"), {}, true);
    m_draw.Text({ r.x + kPad, r.y + 86.0f, r.w - 2.0f * kPad, 40.0f },
                m_snap->isConnected ? Tr("Połączenie z graczem ", "The connection with ") + m_snap->partnerName + Tr(" zostanie przerwane.", " will be closed.") : Tr("Nikt już nie będzie mógł dołączyć.", "Nobody will be able to join anymore."), kText, kFont);
    const float by = r.y + r.h - 72.0f;
    if (Button(kLeaveNo, { r.x + r.w - kPad - 130.0f, by, 130.0f, kButtonH }, Tr("Zostań", "Stay"))) ShowPopup(Popup::None);
    if (Button(kLeaveYes, { r.x + r.w - kPad - 292.0f, by, 150.0f, kButtonH }, Tr("Zakończ", "End"))) {
        ShowPopup(Popup::None);
        if (m_cb->onDisconnect) m_cb->onDisconnect();
    }
}

} // namespace o2coop
