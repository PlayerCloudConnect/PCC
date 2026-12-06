/* PCC - the launch intro.
 *
 * A short clip, shipped as numbered JPEGs rather than as a video file. PCC
 * links libavcodec for the stream decoders but not libavformat, so there is
 * nothing in the binary that can open an MP4; a frame sequence needs only
 * what the home screen's artwork already uses - stb_image to decode and
 * swscale to fit it to the screen.
 *
 * Frames are decoded as they are shown and the loop is driven by the clock
 * rather than by a delay, so a frame that takes too long to decode is
 * skipped instead of stretching the intro. Missing artwork means no intro
 * and PCC opens on the rail, which is also what happens after any button.
 */
#ifndef PCC_INTRO_H
#define PCC_INTRO_H

#include <SDL.h>

/* Plays /data/homebrew/PCC/intro/0001.jpg onwards, skippable with any
 * button. Returns the number of frames shown; 0 means there was no intro
 * installed, which is not an error. */
int pcc_intro_play(SDL_Window *win);

#endif /* PCC_INTRO_H */
