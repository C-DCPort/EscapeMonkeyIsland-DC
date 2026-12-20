#ifndef DC_INPUT_H
#define DC_INPUT_H
#include "common/events.h"
// Manette Dreamcast (Maple, port A) -> evenements joystick ScummVM. Renvoie false s'il n'y a rien de nouveau.
bool dc_input_poll(Common::Event &event);
#endif
