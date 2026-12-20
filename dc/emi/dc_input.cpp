// Manette Dreamcast -> evenements ScummVM (boutons joystick utilises par les keymaps EMI : voir GrimEngine::initKeymapsEMI)
#include "common/scummsys.h"
#include "common/events.h"
#include <kos.h>
#include <stdio.h>
#include "dc_input.h"

namespace {
enum { kNumBtn = 12 };
// ordre des boutons suivis
const byte kBtn[kNumBtn] = {
	Common::JOYSTICK_BUTTON_A, Common::JOYSTICK_BUTTON_B, Common::JOYSTICK_BUTTON_X, Common::JOYSTICK_BUTTON_Y,
	Common::JOYSTICK_BUTTON_GUIDE /* Start = menu du jeu (JOY_GUIDE) */, Common::JOYSTICK_BUTTON_DPAD_UP, Common::JOYSTICK_BUTTON_DPAD_DOWN,
	Common::JOYSTICK_BUTTON_DPAD_LEFT, Common::JOYSTICK_BUTTON_DPAD_RIGHT, Common::JOYSTICK_BUTTON_RIGHT_SHOULDER,
	Common::JOYSTICK_BUTTON_LEFT_SHOULDER, Common::JOYSTICK_BUTTON_BACK
};
bool g_state[kNumBtn];
bool g_ltrig = false;
struct Pending { Common::Event ev; };
Pending g_queue[24];
int g_head = 0, g_tail = 0;

void push(const Common::Event &e) {
	int n = (g_tail + 1) % 24;
	if (n == g_head) return; // file pleine : on perd l'evenement
	g_queue[g_tail].ev = e; g_tail = n;
}
void pushButton(int i, bool down) {
	Common::Event e;
	e.type = down ? Common::EVENT_JOYBUTTON_DOWN : Common::EVENT_JOYBUTTON_UP;
	e.joystick.button = kBtn[i];
	push(e);
}
}

void dc_hotkeys(const cont_state_t *st); // dc_console.cpp : raccourcis du journal

// patch dcmove (Set::setSetup, mode de deplacement Dreamcast) : changement de plan pendant la marche. Les directions
// tenues sont relachees puis rappuyees au prochain passage : les scripts (ResetMarioControls a efface la marche si
// la camera a beaucoup tourne) recoivent de nouveau la direction, Guybrush continue sans qu'on lache la manette.
static volatile bool g_repress = false;
extern "C" void dc_input_repress() { g_repress = true; }

// patch dcmove : stick analogique (dernier etat lu) pour la direction exacte en mode Dreamcast ; faux si la croix est
// utilisee ou le stick au centre (meme zone morte que pour les directions)
static int g_stickX = 0, g_stickY = 0;
static bool g_dpad = false;
extern "C" bool dc_input_stick(float *x, float *y) {
	if (g_dpad || g_stickX * g_stickX + g_stickY * g_stickY <= 40 * 40) return false;
	*x = g_stickX / 128.0f;
	*y = g_stickY / 128.0f;
	return true;
}

bool dc_input_poll(Common::Event &event) {
	static bool first = true; if (first) { first = false; fputs("INPUT premier poll\n", stderr); fflush(stderr); }
	if (g_head == g_tail) {
		maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
		cont_state_t *st = dev ? (cont_state_t *)maple_dev_status(dev) : nullptr;
		dc_hotkeys(st);
		if (st) {
			bool now[kNumBtn];
			const uint32 b = st->buttons;
			const int deadzone = 40;
			g_stickX = st->joyx; g_stickY = st->joyy;
			g_dpad = (b & (CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT)) != 0;
			now[0] = b & CONT_A; now[1] = b & CONT_B; now[2] = b & CONT_X; now[3] = b & CONT_Y;
			now[4] = b & CONT_START;
			now[5] = (b & CONT_DPAD_UP) || st->joyy < -deadzone;
			now[6] = (b & CONT_DPAD_DOWN) || st->joyy > deadzone;
			now[7] = (b & CONT_DPAD_LEFT) || st->joyx < -deadzone;
			now[8] = (b & CONT_DPAD_RIGHT) || st->joyx > deadzone;
			// gachette droite : courir. Comme sur PS2 : stick pousse a fond = course (marche en dessous). Seuil avec
			// hysteresis (course a partir de 116/128, arret sous 106) pour ne pas alterner marche / course pres du bord.
			{
				static bool stickRun = false;
				const int m2 = st->joyx * st->joyx + st->joyy * st->joyy;
				if (!stickRun && m2 > 116 * 116) stickRun = true;
				else if (stickRun && m2 < 106 * 106) stickRun = false;
				now[9] = st->rtrig > 128 || stickRun;
			}
			now[10] = false;                   // epaule gauche : sortie rapide = gachette gauche + A (voir plus bas)
			now[11] = false;
			// gachette gauche : cycle des objets (axe) ; avec B maintenu : sortie rapide
			const bool lt = st->ltrig > 128;
			if (lt) { now[10] = (b & CONT_B) != 0; }
			if (g_repress) {
				g_repress = false;
				int n = 0;
				for (int i = 5; i <= 8; i++) // directions (croix et stick)
					if (g_state[i] && now[i]) { pushButton(i, false); pushButton(i, true); n++; }
				if (n) fprintf(stderr, "DEPLACEMENT : direction renvoyee apres le changement de plan\n");
			}
			for (int i = 0; i < kNumBtn; i++)
				if (now[i] != g_state[i]) { g_state[i] = now[i]; pushButton(i, now[i]); }
			if (lt != g_ltrig) {
				g_ltrig = lt;
				Common::Event e;
				e.type = Common::EVENT_JOYAXIS_MOTION;
				e.joystick.axis = Common::JOYSTICK_AXIS_LEFT_TRIGGER;
				e.joystick.position = lt ? 32767 : 0;
				push(e);
			}
		}
	}
	if (g_head == g_tail) return false;
	event = g_queue[g_head].ev;
	g_head = (g_head + 1) % 24;
	return true;
}
