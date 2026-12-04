#include "evo/screens/AudioTrackPickerScreen.hpp"
#include "evo/Application.hpp"
#include "evo_rmlui_bridge.h"
#include "evo_feedback.h"
#include "evo_toast.h"
#include "evo_twitch.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace evo {

namespace {

/* "1:23:45", "12:34", "0:05": where a chapter starts, as twitch::clockText()
 * writes times (this file is built without the core's headers). */
std::string clockText(int seconds) {
    const int s = std::max(0, seconds);
    char b[32];
    if (s >= 3600)
        std::snprintf(b, sizeof b, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else
        std::snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
    return b;
}

/* A chapter's length the way the app says lengths: "45 s", "12 min",
 * "2 h", "1 h 52 min" (to the nearest minute). "" when not known. */
std::string lengthText(int seconds) {
    if (seconds <= 0) return std::string();
    char b[32];
    if (seconds < 60) {
        std::snprintf(b, sizeof b, "%d s", seconds);
        return b;
    }
    const int minutes = (seconds + 30) / 60;
    if (minutes < 60)
        std::snprintf(b, sizeof b, "%d min", minutes);
    else if (minutes % 60 == 0)
        std::snprintf(b, sizeof b, "%d h", minutes / 60);
    else
        std::snprintf(b, sizeof b, "%d h %d min", minutes / 60, minutes % 60);
    return b;
}

} // namespace

AudioTrackPickerScreen::AudioTrackPickerScreen()
    : StatefulScreen("AudioTrackPickerScreen") {
}

void AudioTrackPickerScreen::show(List list) {
    ScreenManager* sm = Application::getInstance().getScreenManager();
    if (!sm) return;
    auto* screen = dynamic_cast<AudioTrackPickerScreen*>(sm->getScreen(ScreenId::AudioTrackPicker));
    if (!screen) return;
    screen->m_list = list;
    sm->navigateTo(ScreenId::AudioTrackPicker);
}

void AudioTrackPickerScreen::onEnter() {
    StatefulScreen::onEnter();
    refreshRows();
    m_selectedIndex = m_currentIndex >= 0 ? m_currentIndex : 0;
    m_scrollOffset = 0;
    if (m_selectedIndex >= EVO_RMLUI_LIST_ROWS) {
        m_scrollOffset = m_selectedIndex - EVO_RMLUI_LIST_ROWS + 1;
    }
}

void AudioTrackPickerScreen::onExit() {
    /* The next time anything opens it without show(), it lists qualities. */
    m_list = List::Quality;
    StatefulScreen::onExit();
}

void AudioTrackPickerScreen::refreshRows() {
    m_rows.clear();
    m_currentIndex = -1;
    if (m_list == List::Chapters)
        refreshChapters();
    else
        refreshQualities();
}

void AudioTrackPickerScreen::refreshQualities() {
    const evo_twitch_quality_t* qualities = nullptr;
    const int count = evo_twitch_qualities(&qualities);
    for (int i = 0; i < count; ++i) {
        const evo_twitch_quality_t& q = qualities[i];
        Row row;
        row.name = q.name;
        row.label = q.label;
        row.audioOnly = q.height <= 0;
        char detail[64];
        if (row.audioOnly)
            std::snprintf(detail, sizeof detail, "Just the sound");
        else if (q.fps > 0)
            std::snprintf(detail, sizeof detail, "%d x %d, %d fps", q.width, q.height, q.fps);
        else
            std::snprintf(detail, sizeof detail, "%d x %d", q.width, q.height);
        row.detail = detail;
        m_rows.push_back(std::move(row));
    }
    const int current = evo_twitch_current_quality();
    if (current >= 0 && current < static_cast<int>(m_rows.size())) m_currentIndex = current;
}

void AudioTrackPickerScreen::refreshChapters() {
    const evo_twitch_chapter_t* chapters = nullptr;
    const int count = evo_twitch_chapters(&chapters);
    for (int i = 0; i < count; ++i) {
        const evo_twitch_chapter_t& c = chapters[i];
        Row row;
        if (c.title[0]) {
            row.label = c.title;
        } else {
            char name[32];
            std::snprintf(name, sizeof name, "Chapter %d", i + 1);
            row.label = name;
        }
        row.start = c.start;
        row.detail = "Starts at " + clockText(c.start);
        const std::string length = lengthText(c.length);
        if (!length.empty()) row.detail += " \xC2\xB7 " + length;
        m_rows.push_back(std::move(row));
    }
    m_currentIndex = playingChapter();
}

int AudioTrackPickerScreen::playingChapter() const {
    /* The controller can't be read while the launcher's start worker is in
     * it (evo_twitch.h); the tick stays where it was. */
    if (evo_twitch_launcher_busy()) return m_currentIndex;
    IPlaybackController* pb = Application::getInstance().getPlaybackController();
    if (!pb) return -1;
    const int at = evo_twitch_chapter_at(pb->getPositionSeconds());
    return at < static_cast<int>(m_rows.size()) ? at : -1;
}

void AudioTrackPickerScreen::navigate(int delta) {
    if (m_rows.empty()) return;
    int n = static_cast<int>(m_rows.size());
    int next = m_selectedIndex + delta;
    if (next < 0)      { m_selectedIndex = 0;     evo_feedback(EVO_FB_BOUNDARY); return; }
    if (next >= n)     { m_selectedIndex = n - 1; evo_feedback(EVO_FB_BOUNDARY); return; }
    m_selectedIndex = next;

    if (m_selectedIndex >= m_scrollOffset + EVO_RMLUI_LIST_ROWS) {
        m_scrollOffset = m_selectedIndex - EVO_RMLUI_LIST_ROWS + 1;
    } else if (m_selectedIndex < m_scrollOffset) {
        m_scrollOffset = m_selectedIndex;
    }

    evo_feedback(EVO_FB_MOVE);
}

/* Back to the player, which is under the picker in the history. */
void AudioTrackPickerScreen::close() {
    if (auto sm = Application::getInstance().getScreenManager()) {
        if (!sm->navigateBack()) {
            sm->navigateTo(ScreenId::Player);
        }
    }
}

/* The way Left/Right seek: a scrub to the chapter's start, committed at once
 * (confirmScrub() seeks and plays on, so a paused video plays from there as
 * after a skip). A scrub the controller refuses becomes a plain seek inside
 * moveScrub(). */
void AudioTrackPickerScreen::jumpToChapter(const Row& row) {
    IPlaybackController* pb = Application::getInstance().getPlaybackController();
    /* Not while the start worker is in the controller, nor once the video
     * has stopped; and a broadcast still being recorded can't seek (the
     * player doesn't open the list for one). */
    if (!pb || evo_twitch_launcher_busy() || evo_twitch_chapters(nullptr) <= 0 || pb->isLiveSource()) return;
    pb->moveScrub(static_cast<double>(row.start) - pb->getPositionSeconds());
    pb->confirmScrub();
    toast("Chapter", row.label.c_str());
}

void AudioTrackPickerScreen::activateSelection() {
    if (m_selectedIndex < 0 || m_selectedIndex >= static_cast<int>(m_rows.size())) {
        close();
        return;
    }
    evo_feedback(EVO_FB_CONFIRM);
    if (m_list == List::Chapters) {
        /* The one playing too: back to its start. */
        jumpToChapter(m_rows[m_selectedIndex]);
        close();
        return;
    }
    /* The one playing: nothing to switch. Another: the launcher looks the
     * stream up again while this quality keeps playing, then restarts the
     * player in the new one; it toasts what happens either way. */
    if (m_selectedIndex != m_currentIndex)
        evo_twitch_switch_quality(m_rows[m_selectedIndex].name.c_str());
    close();
}

bool AudioTrackPickerScreen::handleInput(uint32_t pressed, uint32_t held, uint32_t released) {
    (void)held;
    (void)released;

    if (pressed & PadButtons::Up)    { navigate(-1); return true; }
    if (pressed & PadButtons::Down)  { navigate(1);  return true; }
    if (pressed & PadButtons::Cross) { activateSelection(); return true; }
    /* The key that opened it closes it too: R2 the qualities, L1 the
     * chapters. */
    const uint32_t opener = m_list == List::Chapters ? PadButtons::L1 : PadButtons::R2;
    if (pressed & (PadButtons::Circle | opener)) {
        evo_feedback(EVO_FB_CANCEL);
        close();
        return true;
    }
    return false;
}

void AudioTrackPickerScreen::update(double deltaMs) {
    StatefulScreen::update(deltaMs);
    /* The playhead moves on under the list: the tick follows it. */
    if (m_list == List::Chapters) m_currentIndex = playingChapter();
}

void AudioTrackPickerScreen::render(uint32_t* framebuffer, int width, int height) {
    evo_rmlui_list_params_t params;
    std::memset(&params, 0, sizeof(params));

    const bool chapters = m_list == List::Chapters;
    params.title = chapters ? "Chapters" : "Quality";
    params.subtitle = chapters ? "Jump to a part of the video" : "Lower it if the stream keeps buffering";
    params.section = -1;          /* not a rail destination */
    params.rail_focused = 0;

    int total = static_cast<int>(m_rows.size());
    params.total_count = total;
    params.cursor_index = total ? m_selectedIndex : -1;

    if (total == 0) {
        params.is_empty = 1;
        params.empty_title = chapters ? "No chapters" : "No other qualities";
        params.empty_hint = chapters ? "This video stayed on one game." : "This stream comes in one quality only.";
        params.empty_icon = chapters ? "../icons/icon_gamepad.png" : "../icons/icon_tv.png";
    } else {
        int rowsToDisplay = std::min(EVO_RMLUI_LIST_ROWS, std::max(0, total - m_scrollOffset));
        params.row_count = rowsToDisplay;
        for (int i = 0; i < rowsToDisplay; ++i) {
            int idx = m_scrollOffset + i;
            params.rows[i].title = m_rows[idx].label.c_str();
            params.rows[i].detail = m_rows[idx].detail.c_str();
            params.rows[i].badge = "";
            params.rows[i].icon_path = chapters               ? "../icons/icon_gamepad.png"
                                       : m_rows[idx].audioOnly ? "../icons/icon_volume.png"
                                                               : "../icons/icon_tv.png";
            params.rows[i].progress = -1;
            params.rows[i].has_chevron = 0;
            params.rows[i].is_focused = (idx == m_selectedIndex);
            params.rows[i].is_checked = (idx == m_currentIndex);
        }
    }

    params.hint_count = 2;
    params.hints[0].glyph_path = "../icons/btn_cross.png";
    params.hints[0].label = "SELECT";
    params.hints[1].glyph_path = "../icons/btn_circle.png";
    params.hints[1].label = "BACK";

    evo_rmlui_update_list(&params);
    evo_rmlui_render_list(framebuffer, width, height);
}

} // namespace evo
