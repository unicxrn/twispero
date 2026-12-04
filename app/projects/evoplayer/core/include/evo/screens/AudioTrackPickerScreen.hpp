#ifndef EVO_AUDIO_TRACK_PICKER_SCREEN_HPP
#define EVO_AUDIO_TRACK_PICKER_SCREEN_HPP

#include "evo/screens/StatefulScreen.hpp"

#include <string>
#include <vector>

namespace evo {

/*
 * The list over the player: the quality picker (R2), or a video's chapters
 * (L1). It keeps EVO's audio track picker's name and screen id
 * (ScreenId::AudioTrackPicker, 31) so the dev remote's numbers stay put; a
 * Twitch stream has one AAC track, so the audio part is gone.
 *
 * Qualities: one row per quality the Twitch stream offers
 * (evo_twitch_qualities()), best first and Audio only last, with a tick on
 * the one playing. Choosing another hands it to the launcher
 * (evo_twitch_switch_quality()), which looks the stream up again while the
 * old quality keeps playing, then restarts the player in the new one.
 * Choosing the one playing just closes the picker.
 *
 * Chapters: one row per chapter of the video (evo_twitch_chapters()), its
 * name, where it starts and how long it is, with a tick on the one the
 * playhead is in. Choosing one jumps to its start the way Left/Right seek
 * (a scrub, committed at once) and closes the list.
 */
class AudioTrackPickerScreen : public StatefulScreen {
public:
    /* What it lists. */
    enum class List { Quality, Chapters };

    AudioTrackPickerScreen();
    ~AudioTrackPickerScreen() override = default;

    /* Opens it with that list. Going to ScreenId::AudioTrackPicker any other
     * way lists the qualities. */
    static void show(List list);

    ScreenId getScreenId() const override { return ScreenId::AudioTrackPicker; }
    void onEnter() override;
    void onExit() override;
    bool handleInput(uint32_t pressed, uint32_t held, uint32_t released) override;
    void update(double deltaMs) override;
    void render(uint32_t* framebuffer, int width, int height) override;

private:
    struct Row {
        std::string name;    /* a quality's Twitch name, for evo_twitch_switch_quality() */
        std::string label;   /* "1080p60 (source)", "Audio only"; a chapter's name */
        std::string detail;  /* "1920 x 1080, 60 fps"; "Starts at 2:24:14 · 1 h 52 min" */
        bool audioOnly = false;
        int start = 0;       /* a chapter's start, in seconds */
    };

    void refreshRows();
    void refreshQualities();
    void refreshChapters();
    /* The chapter row the playhead is in, -1 when there is none. */
    int playingChapter() const;
    void jumpToChapter(const Row& row);
    void navigate(int delta);
    void activateSelection();
    void close();

    List m_list = List::Quality;
    std::vector<Row> m_rows;
    int m_selectedIndex = 0;
    int m_currentIndex = -1;   /* the quality playing or the chapter at the playhead, -1 if none */
    int m_scrollOffset = 0;
};

} // namespace evo

#endif // EVO_AUDIO_TRACK_PICKER_SCREEN_HPP
