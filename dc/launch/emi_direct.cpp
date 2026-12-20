// Lancement direct d'Escape from Monkey Island : pas de detection (md5 des gros .m4b), pas de lanceur, pas de GUI, pas de PluginManager.
// Utilise par le backend Dreamcast, et sur PC (test headless) quand la variable EMI_DIRECT=<dossier du jeu> est definie.
#define FORBIDDEN_SYMBOL_ALLOW_ALL
#include "common/scummsys.h"
#include "common/config-manager.h"
#include "common/system.h"
#include "common/fs.h"
#include "common/archive.h"
#include "base/commandLine.h"
#include "engines/engine.h"
#include "engines/grim/grim.h"
#include "engines/grim/emi/emi.h"
#include "common/events.h"
#include "backends/keymapper/keymapper.h"
#include "backends/keymapper/hardware-input.h"
#include "backends/keymapper/keymap.h"

#ifdef EMI_DC
void dc_log(const char *msg);
#define STEP(m) dc_log(m "\n")
#else
#define STEP(m) ((void)0)
#endif

const char *dcGameLanguage(const char *gamePath); // dc/emi/dc_vmu.cpp

namespace Grim {

bool emiDirectRequested(const char **path) {
	const char *p = getenv("EMI_DIRECT");
	if (!p || !*p)
		return false;
	*path = p;
	return true;
}

Common::Error emiDirectMain(const char *gamePath) {
	OSystem &system = *g_system;

	Base::registerDefaults();
	system.registerDefaultSettings(Common::ConfigManager::kApplicationDomain);

	ConfMan.addGameDomain("monkey4");
	ConfMan.setActiveDomain("monkey4");
	ConfMan.set("gameid", "monkey4");
	ConfMan.set("engineid", "grim");
	ConfMan.set("language", dcGameLanguage(gamePath)); // dclang.txt (build.sh) ou taille de artAll.m4b (dc_vmu.cpp)
	ConfMan.set("platform", "windows");
	ConfMan.setPath("path", Common::Path(gamePath, '/'));
	ConfMan.setBool("check_gamedata", false); // pas de MD5 des .m4b (18 Mo+ a lire au demarrage)
	// Reglages par defaut Dreamcast : voix + sous-titres (dialogues et cinematiques).
	if (!ConfMan.hasKey("subtitles")) ConfMan.setBool("subtitles", true);
	if (!ConfMan.hasKey("speech_mute")) ConfMan.setBool("speech_mute", false);
	if (!ConfMan.hasKey("movie_subtitles")) ConfMan.setBool("movie_subtitles", true);
	// Mode "joystick" du jeu desactive : la manette passe par le keymapper de ScummVM, qui envoie des touches
	// clavier (A = u, B = +, X = e...). En mode joystick, le jeu remplace ses touches clavier par les boutons
	// KEY_JOY1_Bn (jamais recus : le keymapper les consomme) et A/B ne faisaient plus l'action attendue.
	ConfMan.setBool("joystick_enabled", false);

	Common::FSNode dir(ConfMan.getPath("path"));
	if (!dir.exists() || !dir.isDirectory())
		return Common::kPathDoesNotExist;

	// Equivalent allege de ce que fait scummvm_main avant runGame (initBackend, ecran, evenements, touches)
	STEP("initBackend");
	system.initBackend();
	STEP("ecran/evenements");
	system.beginGFXTransaction();
	system.initSize(320, 200);
	system.endGFXTransaction();
	system.applyBackendSettings();
	system.getAudioCDManager();
	system.getEventManager()->init();

	Common::Keymapper *mapper = system.getEventManager()->getKeymapper();
	mapper->clear();
	mapper->registerHardwareInputSet(system.getHardwareInputSet(), system.getKeymapperDefaultBindings());
	if (Common::Keymap *global = system.getEventManager()->getGlobalKeymap())
		mapper->addGlobalKeymap(global);
	Common::KeymapArray platformKeymaps = system.getGlobalKeymaps();
	for (auto &k : platformKeymaps)
		mapper->addGlobalKeymap(k);
	STEP("touches");
	Common::KeymapArray gameKeymaps = GrimEngine::initKeymapsEMI("monkey4");
	for (auto &k : gameKeymaps)
		mapper->addGameKeymap(k);

	STEP("creation moteur");
	Engine *engine = new EMIEngine(&system, 0, GType_MONKEY4, Common::kPlatformWindows, Common::FR_FRA);
	engine->initializePath(dir);

	system.engineInit();
	system.getEventManager()->purgeKeyboardEvents();
	system.getEventManager()->purgeMouseEvents();

	STEP("engine->run");
	Common::Error result = engine->run();

	system.engineDone();
	delete engine;
	SearchMan.clear();
	return result;
}

} // namespace Grim
