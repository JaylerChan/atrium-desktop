// What each desktop widget draws, after macOS's widgets: clear glass with its
// ink and a few of macOS's colours. desktop_widgets owns the windows, the grid,
// the input and the saved layout.
#pragma once

#include "icon_image.h"
#include "shell/bluetooth_batteries.h"
#include "shell/lunar.h"
#include "shell/network_monitor.h"
#include "shell/system_status.h"
#include "shell/weather.h"
#include "ui/surface.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace atrium {

enum class WidgetKind { Clock, Calendar, Battery, Digital, System, Notes, Reminders, Photos, Weather, Bluetooth, Network };
enum class WidgetSize { Small, Medium, Large, XLarge, XXLarge };
// Glass: the bar's clear glass, its ink adapting to what shows through. Dusk: the same glass
// dimmed by a dark veil, everything on it white (macOS's dimmed desktop widgets). Color: each
// widget's own opaque face, white or (weather) its sky, as macOS's full-colour widgets.
enum class WidgetMaterial { Glass, Dusk, Color };

// macOS's grid: a small widget is a square, a medium one two squares wide, a
// large one two by two, xlarge three by three, xxlarge four by four (DIP).
constexpr float kWidgetCell = 164, kWidgetGap = 16, kWidgetRadius = 22;
inline int WidgetCols(WidgetSize s)
{
    switch (s) {
    case WidgetSize::Small: return 1;
    case WidgetSize::Medium:
    case WidgetSize::Large: return 2;
    case WidgetSize::XLarge: return 3;
    case WidgetSize::XXLarge: return 4;
    }
    return 1;
}
inline int WidgetRows(WidgetSize s)
{
    switch (s) {
    case WidgetSize::Small:
    case WidgetSize::Medium: return 1;
    case WidgetSize::Large: return 2;
    case WidgetSize::XLarge: return 3;
    case WidgetSize::XXLarge: return 4;
    }
    return 1;
}
inline float WidgetWidth(WidgetSize s) { return float(WidgetCols(s)) * kWidgetCell + float(WidgetCols(s) - 1) * kWidgetGap; }
inline float WidgetHeight(WidgetSize s) { return float(WidgetRows(s)) * kWidgetCell + float(WidgetRows(s) - 1) * kWidgetGap; }
bool WidgetSupports(WidgetKind kind, WidgetSize size);
inline WidgetSize WidgetMaxSize(WidgetKind kind)
{
    for (WidgetSize s : {WidgetSize::XXLarge, WidgetSize::XLarge, WidgetSize::Large, WidgetSize::Medium, WidgetSize::Small})
        if (WidgetSupports(kind, s))
            return s;
    return WidgetSize::Small;
}

struct WidgetGridSlot {
    WidgetSize size = WidgetSize::Small;
    int savedCol = 0;
    int savedRow = 0;
    int col = 0;
    int row = 0;
    bool overflowHidden = false;
};

// Two-pass grid refit onto `cols x rows`: pass 1 locks every widget whose saved (savedCol, savedRow)
// still fits so overflowing widgets never evict valid placements; pass 2 assigns remaining widgets
// to the nearest non-overlapping cell or marks overflowHidden while preserving savedCol/savedRow.
inline void RefitWidgetGrid(std::vector<WidgetGridSlot>& items, int cols, int rows)
{
    cols = (std::max)(1, cols);
    rows = (std::max)(1, rows);
    std::vector<size_t> placed;
    placed.reserve(items.size());
    std::vector<size_t> displaced;
    auto fits = [&](const WidgetGridSlot& item, int c, int r) {
        const int spanC = WidgetCols(item.size);
        const int spanR = WidgetRows(item.size);
        if (c < 0 || r < 0 || c + spanC > cols || r + spanR > rows)
            return false;
        for (size_t j : placed) {
            const WidgetGridSlot& o = items[j];
            if (c < o.col + WidgetCols(o.size) && o.col < c + spanC && r < o.row + WidgetRows(o.size) && o.row < r + spanR)
                return false;
        }
        return true;
    };
    for (size_t i = 0; i < items.size(); ++i) {
        WidgetGridSlot& item = items[i];
        if (fits(item, item.savedCol, item.savedRow)) {
            item.col = item.savedCol;
            item.row = item.savedRow;
            item.overflowHidden = false;
            placed.push_back(i);
        } else {
            displaced.push_back(i);
        }
    }
    for (size_t i : displaced) {
        WidgetGridSlot& item = items[i];
        int bestC = 0, bestR = 0;
        double bestDist = 1e18;
        bool found = false;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                if (!fits(item, c, r))
                    continue;
                const double dc = double(c - item.savedCol);
                const double dr = double(r - item.savedRow);
                const double d = dc * dc + dr * dr;
                if (!found || d < bestDist) {
                    bestDist = d;
                    bestC = c;
                    bestR = r;
                    found = true;
                }
            }
        }
        if (found) {
            item.col = bestC;
            item.row = bestR;
            item.overflowHidden = false;
            placed.push_back(i);
        } else {
            item.overflowHidden = true;
        }
    }
}

// The cities a world clock can show, each with its Windows time zone.
struct WorldCity {
    const wchar_t* name;
    const wchar_t* zone;
};
const std::vector<WorldCity>& WorldCities();
inline std::wstring CanonicalCity(const std::wstring& name)
{
    static constexpr std::pair<const wchar_t*, const wchar_t*> kLegacy[] = {
        {L"北京", L"Beijing"},       {L"上海", L"Shanghai"},
        {L"香港", L"Hong Kong"},     {L"台北", L"Taipei"},
        {L"东京", L"Tokyo"},         {L"首尔", L"Seoul"},
        {L"新加坡", L"Singapore"},   {L"曼谷", L"Bangkok"},
        {L"新德里", L"New Delhi"},   {L"迪拜", L"Dubai"},
        {L"莫斯科", L"Moscow"},      {L"伊斯坦布尔", L"Istanbul"},
        {L"开罗", L"Cairo"},         {L"约翰内斯堡", L"Johannesburg"},
        {L"柏林", L"Berlin"},        {L"巴黎", L"Paris"},
        {L"伦敦", L"London"},        {L"圣保罗", L"São Paulo"},
        {L"纽约", L"New York"},      {L"多伦多", L"Toronto"},
        {L"芝加哥", L"Chicago"},     {L"丹佛", L"Denver"},
        {L"洛杉矶", L"Los Angeles"}, {L"温哥华", L"Vancouver"},
        {L"安克雷奇", L"Anchorage"}, {L"檀香山", L"Honolulu"},
        {L"悉尼", L"Sydney"},        {L"墨尔本", L"Melbourne"},
        {L"奥克兰", L"Auckland"},
    };
    for (const auto& [legacy, canonical] : kLegacy)
        if (name == legacy)
            return canonical;
    return name;
}
// The world clocks of a widget (the medium Clock shows four, the medium Digital three): its own
// choice where it made one, else the defaults.
bool HasWorldClocks(WidgetKind kind, WidgetSize size);
std::vector<std::wstring> WidgetCities(WidgetKind kind, const std::vector<std::wstring>& chosen);

struct Reminder {
    std::wstring text;
    bool done = false;
};

// A widget's own content and its editing state.
inline constexpr size_t kNoSelection = size_t(-1);

struct WidgetContent {
    std::wstring text;           // notes
    std::vector<Reminder> items; // reminders
    std::wstring folder;         // photos: the folder (empty: Pictures)
    std::vector<std::wstring> cities; // world clocks: their cities (WorldCities' names; empty: the defaults)
    std::wstring photo;          // the photo shown
    std::shared_ptr<const IconImage> image; // it, cropped and scaled to the widget
    std::wstring imageKey;       // the canvas's cache key of `image`
    bool editing = false;
    int item = -1;     // reminders: the item being edited
    size_t caret = 0;  // in the text being edited
    size_t anchor = kNoSelection; // notes: the selection's other end (kNoSelection: none)
    // Notes: where the pointer pressed or dragged (content DIP), turned into the caret by the next paint
    // (its layout); `placeExtends` keeps the anchor (a drag, Shift+click).
    std::optional<D2D1_POINT_2F> place;
    bool placeExtends = false;
    bool caretOn = true; // blinking
    float scroll = 0;   // reminders: viewport offset, not saved
};

// What every widget may show.
struct WidgetWorld {
    SYSTEMTIME now{};
    std::wstring city; // the local time zone's first city
    const ChineseCalendar* lunar = nullptr;
    SystemStatus status;
    float cpu = 0, memory = 0, disk = 0; // in use, 0..1
    double memoryGb = 0, memoryTotalGb = 0, diskFreeGb = 0;
    Weather weather; // the forecast (weather.ok false: none yet)
    std::vector<BluetoothBattery> bluetooth; // the connected devices' batteries
    bool bluetoothRead = false;              // false until the first reading
    const NetworkMonitor* network = nullptr; // the link's rates and their minute of history
};

// Places in a widget that respond to the pointer (content DIP): "toggle:<i>"
// and "item:<i>" (a reminder's circle and text), "add" (a new reminder),
// "text" (the note). "caret" is where the caret is (the input method's window).
struct WidgetHit {
    D2D1_RECT_F rect;
    std::wstring id;
};

constexpr float kReminderTop = 42, kReminderRow = 27, kReminderBottom = 14;
float ReminderScrollMax(const WidgetContent& content, WidgetSize size);

bool ResolveWidgetTimeZone(const std::wstring& zoneKey, SYSTEMTIME& out);
SYSTEMTIME ApplyUtcOffsetSeconds(const SYSTEMTIME& utc, int offsetSeconds);

// Paints the content over the widget's glass (the face and the ink of `material` included).
// A weather symbol (WMO `code`) of `size` DIP centred on (cx, cy), in the one colour `ink` (the menu bar's).
void PaintWeatherSymbol(Canvas& c, int code, bool day, float cx, float cy, float size, D2D1_COLOR_F ink);
void PaintWidget(Canvas& c, WidgetKind kind, WidgetSize size, WidgetMaterial material, WidgetContent& content, const WidgetWorld& world,
                 std::vector<WidgetHit>& hits);

} // namespace atrium
