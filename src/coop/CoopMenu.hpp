#pragma once
#include "Config.hpp"
#include "HudModel.hpp"
#include "MenuCanvas.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace o2coop {

// Wejscie z jednej klatki gry. Pozycja myszy w jednostkach ui::Canvas.
struct MenuInput {
    enum class Edit : uint8_t { None, Typing, Accept, Cancel };

    bool     up = false, down = false, left = false, right = false;
    bool     enter = false, back = false, tab = false, refresh = false;
    bool     click = false, rightClick = false;
    bool     mouseMoved = false;
    int      wheel = 0; // > 0 = w gore
    float    mouseX = 0.0f, mouseY = 0.0f;
    Edit     edit = Edit::None;
    uint64_t nowMs = 0;
};

// Pelnoekranowe menu Co-op: przegladarka gier przed polaczeniem, panel sesji po polaczeniu.
// Kazda klatka uklada ekran od nowa i od razu sprawdza, co gracz nacisnal. Nie dotyka gry ani DirectX,
// wszystko zalatwia przez HudMenuCallbacks.
class CoopMenu {
public:
    enum class Field : uint8_t { Text, Ip, Digits };

    void Open(const HudSnapshot& snap);
    void Close();
    bool IsOpen() const { return m_open; }

    // Pole tekstowe w trakcie pisania. Znaki dopisuje HudMenu, bo to on przechwytuje klawiature.
    bool         IsEditing() const { return m_editId != 0; }
    std::string& EditBuffer()      { return m_editBuf; }
    Field        EditField() const { return m_editField; }
    size_t       EditLimit() const { return m_editLimit; }

    void Frame(const MenuInput& in, float screenW, CoopConfig& cfg, const HudMenuCallbacks& cb, const HudSnapshot& snap);

    // Ten sam wskaznik = nic sie nie zmienilo, nie trzeba rysowac ponownie
    const std::shared_ptr<const ui::Canvas>& Picture() const { return m_picture; }

private:
    enum class Page : uint8_t { Browser, Session, Players, Friends, Settings };
    enum class Tab : uint8_t { Lan, Recent, Steam, Settings, Count };
    enum class Popup : uint8_t { None, Host, Address, Leave };

    struct Widget { int id; ui::Rect rect; };
    struct Column { const char* title; float width; ui::Align align; }; // width jako czesc szerokosci tabeli
    struct Line {
        std::string              key; // stale miedzy odswiezeniami listy
        std::vector<std::string> cells;
        ui::Color                tint{};
    };

    void GoTo(Page page);
    void ShowPopup(Popup popup);

    void DrawFrame(const ui::Rect& r, const std::string& title, const std::string& note, bool popup);
    void DrawBrowser(const ui::Rect& r);
    void DrawSession(const ui::Rect& r);
    void DrawPlayers(const ui::Rect& r);
    void DrawFriends(const ui::Rect& r);
    void DrawSettings(const ui::Rect& r, float top);
    void DrawHostPopup(const ui::Rect& r);
    void DrawAddressPopup(const ui::Rect& r);
    void DrawLeavePopup(const ui::Rect& r);

    std::vector<Line> LanLines() const;
    std::vector<Line> RecentLines() const;
    std::vector<Line> FriendLines() const;
    const net::LanHost* FindHost(const std::string& key) const;
    void Connect(const std::string& key);
    void ConnectFriend(const std::string& key);
    void Refresh(bool force);

    // Klocki interfejsu. Zwracaja true w klatce, w ktorej gracz ich uzyl.
    bool Focus(int id, const ui::Rect& r, bool onHover = true);
    bool Activated(int id, const ui::Rect& r, bool focused);
    bool Button(int id, const ui::Rect& r, const std::string& label, bool enabled = true);
    bool Row(int id, const ui::Rect& r, const std::string& label, const std::string& value, const std::string& help, bool enabled = true);
    int  Choice(int id, const ui::Rect& r, const std::string& label, const std::string& value, const std::string& help);
    bool TextRow(int id, const ui::Rect& r, const std::string& label, const std::string& value, const std::string& help,
                 Field field, size_t limit);
    // Zwraca klucz wiersza uruchomionego Enterem lub dwuklikiem
    std::string Table(const ui::Rect& r, const std::vector<Column>& columns, const std::vector<Line>& lines, const std::string& empty);
    void Help(const ui::Rect& panel, const std::string& fallback = {});
    void RowBack(const ui::Rect& r, bool focused);
    void Navigate();
    void Consume() { m_in.click = m_in.rightClick = m_in.enter = false; }

    bool  m_open    = false;
    bool  m_session = false;
    Page  m_page    = Page::Browser;
    Tab   m_tab     = Tab::Lan;
    Popup m_popup   = Popup::None;
    bool  m_hostSteam   = true;
    bool  m_showAddress = false;

    int         m_focus  = 0;
    int         m_scroll = 0;
    std::string m_selected; // klucz wiersza tabeli
    std::string m_lastClickKey;
    uint64_t    m_lastClickMs   = 0;
    uint64_t    m_lastRefreshMs = 0;

    int         m_editId    = 0;
    Field       m_editField = Field::Text;
    size_t      m_editLimit = 0;
    std::string m_editBuf;
    int         m_commitId = 0; // pole zatwierdzone w tej klatce
    std::string m_commitBuf;

    // Wazne tylko w trakcie Frame()
    MenuInput               m_in{};
    CoopConfig*             m_cfg  = nullptr;
    const HudMenuCallbacks* m_cb   = nullptr;
    const HudSnapshot*      m_snap = nullptr;
    bool                    m_live = true; // false = tlo pod okienkiem, bez reakcji
    std::vector<Widget>     m_widgets;
    std::string             m_help;
    ui::Canvas              m_draw;

    std::shared_ptr<const ui::Canvas> m_picture;
};

} // namespace o2coop
