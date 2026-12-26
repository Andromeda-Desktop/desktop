#pragma once

#include <cstdint>
#include <span>

// Makes the parts of an unfinished recording readable. mp4mux (GStreamer 1.28) can write a part whose last samples have
// neither a size nor a length: when several samples of a track followed each other and a later one stands alone with
// the size and the length of the first. Silence does that all the time, a still picture now and then. ffmpeg, and with
// it mpv and most players, then refuses the whole file. A recording that was ended properly is not affected.
//
// `written` are whole boxes on their way to the file; only the index of a part (moof) is looked at. It is changed in
// place and never gets longer, so nothing in the file moves.
void completeRecordingParts(std::span<std::uint8_t> written);
