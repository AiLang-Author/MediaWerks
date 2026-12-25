#ifndef ARDOUR_UI_SETUP_WINDOWS_H
#define ARDOUR_UI_SETUP_WINDOWS_H

#include <Messenger.h>
#include <Rect.h>

class BWindow;
class Song;

// Options is the computer. Song Setup is this song. The roll edits one track.
// None of these starts the engine or creates a directory.

BWindow*	show_options(BMessenger target, BRect over, const Song& song);
BWindow*	show_song_setup(BMessenger target, BRect over, const Song& song);
BWindow*	show_midi_editor(BMessenger target, BRect over, const Song& song,
				int track, float beatWidth, float viewBeat, float playhead);
BWindow*	show_connection_matrix(BMessenger target, BRect over);

#endif
