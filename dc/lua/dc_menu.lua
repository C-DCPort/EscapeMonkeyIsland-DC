-- EMI-DC : adaptations Dreamcast des menus, chargees par residualvm-prefs.lua (monkey4-patch.m4b du disque,
-- fabrique par tools/emi_dc_patch.py). Lua 3.1 (pas de "for", pas de fermetures).
--
-- La manette passe par les raccourcis de ScummVM (GrimEngine::initKeymapsEMI) qui la traduisent en touches
-- clavier : reconfigurer les touches du jeu casserait la manette, et le reglage "joystick" du jeu est sans effet.
-- Menu des options : on retire donc Joystick/Gamepad, Joystick analogique, Luminosite (sans effet sous ScummVM),
-- Configurer les touches / le joystick et les options graphiques "Super Wizz".
-- Aide : les pages clavier / joystick PC sont remplacees par les commandes de la manette Dreamcast.


-- Entrees retirees (identifiants des textes dans script.tab)
dc_pc_items = { "txtall132", "txtall486", "txtall134", "txtall133", "txtall479", "txtall430" }

function dc_is_pc_item(text)
	local i = 1
	while dc_pc_items[i] do
		if strfind(text, dc_pc_items[i]) then
			return TRUE
		end
		i = i + 1
	end
	return nil
end

function dc_noop()
end

function dc_settings_init(self)
	dc_perf_before_init()
	dc_orig_settings_init(self)
	if self == nil then self = settings_menu end
	dc_perf_item(self)
	dc_move_item(self)
	local m = self.menu
	if type(m) ~= "table" or type(m.items) ~= "table" or type(m.num_items) ~= "number" then
		print("EMI-DC : menu des options non reconnu, laisse tel quel")
		return
	end
	-- Les entrees PC ne sont pas supprimees (le jeu garde leurs numeros un peu partout) : elles deviennent des
	-- lignes vides et inactives, comme le separateur d'origine, que la navigation saute. Les entrees suivantes
	-- remontent a l'ecran (txtprops.y) et leurs jauges suivent.
	local n = m.num_items
	local ys = {}
	local i = 1
	while i <= n do
		local it = m.items[i]
		if type(it) == "table" and type(it.txtprops) == "table" then ys[i] = it.txtprops.y end
		i = i + 1
	end
	local slot = 0
	local removed = 0
	local hidden = {}
	i = 1
	while i <= n do
		local it = m.items[i]
		if type(it) == "table" and type(it.text) == "string" and dc_is_pc_item(it.text) then
			removed = removed + 1
			hidden[i] = TRUE
			it.text = ""
			if type(it.txtprops) == "table" then it.txtprops.disabled = TRUE end
			if type(self.gauges) == "table" and self.gauges[i] then
				local g = self.gauges[i]
				if g.destroy then g:destroy() end
				self.gauges[i] = nil
			end
		elseif type(it) == "table" then
			slot = slot + 1
			if slot ~= i and type(ys[slot]) == "number" and type(ys[i]) == "number" then
				local dy = ys[slot] - ys[i]
				it.txtprops.y = ys[slot]
				if type(self.gauges) == "table" and type(self.gauges[i]) == "table" and type(self.gauges[i].y) == "number" then
					self.gauges[i].y = self.gauges[i].y + dy
				end
			end
		end
		i = i + 1
	end
	-- Lignes vides des entrees retirees : tout en bas, sous les entrees restantes
	i = 1
	while i <= n do
		local it = m.items[i]
		if hidden[i] and type(it.txtprops) == "table" and type(ys[n]) == "number" then
			it.txtprops.y = ys[n]
		end
		i = i + 1
	end
	print("EMI-DC : menu des options adapte a la Dreamcast (" .. removed .. " entrees masquees)")
end

-- Textes globaux definis par _menu.lua : reecrits apres chaque chargement de _menu.lua (dc_patch_menus)
function dc_set_texts()
	MAIN_MENU_HELP_TEXT = "{Croix} pour choisir, {A} pour valider"
	SETTINGS_MENU_HELP_TEXT = "{Croix} gauche et droite pour changer une option"
	HELP_KEYBOARD_TITLE = "Manette Dreamcast"
	HELP_GAMEPAD_TITLE = "Inventaire"
	HELP_INVENTORY_TITLE = "Dialogues et cinématiques"
	HELP_KEYBOARD_HELP_TEXT1 = "{Croix} droite : page suivante"
	HELP_GAMEPAD_HELP_TEXT1 = "{Croix} droite : page suivante"
	HELP_INVENTORY_HELP_TEXT1 = "{Croix} droite : page suivante"
	HELP_MENU_HELP_TEXT2 = "{A} : retour au menu principal"
end

dc_help_pad = {
	"Stick ou croix", "Se déplacer",
	"{A}", "Utiliser / Parler",
	"{B}", "Prendre / Ranger",
	"{X}", "Examiner",
	"{Y}", "Inventaire",
	"Gâchette droite {R}", "Courir",
	"Gâchette gauche {L}", "Objet suivant",
	"{L} + {B}", "Sortie rapide",
	"{Start}", "Menu"
}
dc_help_inventory = {
	"{Y}", "Ouvrir l'inventaire",
	"Croix gauche / droite", "Faire tourner l'inventaire",
	"{X}", "Examiner l'objet",
	"{A}", "Prendre l'objet",
	"{B}", "Combiner avec un autre objet"
}
dc_help_dialog = {
	"Croix haut / bas", "Choisir une réplique",
	"{A}", "Dire la réplique",
	"{A}", "Passer une ligne de dialogue",
	"{B}", "Passer la cinématique",
	"{Start}", "Menu"
}

function dc_help_page(self, lines)
	if self == nil then self = help_menu end
	local kc = self.key_color
	local tc = self.text_color
	if kc == nil then kc = MenuLoColor end
	if tc == nil then tc = MenuLoColor end
	print("EMI-DC : page d'aide manette, couleurs " .. type(kc) .. "/" .. type(tc) .. ", police " .. type(verb_flat_font))
	local y = 110
	local i = 1
	while lines[i] do
		-- coordonnees d'EMI normalisees : x de -1 a 1 (gauche a droite), y de 1 a -1 (haut en bas)
		local yn = (240 - y) / 240
		MakeTextObject(lines[i], { x = (300 - 320) / 320, y = yn, font = verb_flat_font, fgcolor = kc, rjustify = TRUE })
		MakeTextObject(lines[i + 1], { x = (330 - 320) / 320, y = yn, font = verb_flat_font, fgcolor = tc, ljustify = TRUE })
		y = y + 34
		i = i + 2
	end
end

function dc_help_pad_page(self)
	dc_help_page(self, dc_help_pad)
end

function dc_help_inventory_page(self)
	dc_help_page(self, dc_help_inventory)
end

function dc_help_dialog_page(self)
	dc_help_page(self, dc_help_dialog)
end

-- ---- Bouton A : une seule action par appui ----
-- A envoie dans l'ordre "u" (utiliser), "." (passer une ligne) et Entree. Dans l'aide (et ailleurs), "u" ferme
-- deja le sous-menu et relance le menu principal, qui recoit ensuite Entree et choisit son entree courante
-- ("Reprendre la partie") : tout se ferme. Quand le menu principal vient d'etre (re)lance, on ignore donc les
-- appuis jusqu'au premier relachement d'un bouton (fin de l'appui qui l'a ouvert).
-- Pas de start_script ici : le jeu est en pause dans les menus et un script lance ne tournait jamais, le
-- verrou restait pose et le menu ne repondait plus.
-- Touches de la manette en jeu. A envoie "." (passer la replique), "u" (utiliser / parler) et Entree. Si Entree
-- est aussi l'"action par defaut" du jeu (DEFAULT_ACT), un appui sur A lance deux actions a la suite (parler puis
-- prendre...) et la seconde coupe la premiere. Entree reste pour choisir une replique et valider dans les menus.
dc_ctl_names = { "USE", "DEFAULT_ACT", "PICK_UP", "LOOK_AT", "INVENTORY", "EXPIRE_TEXT", "OVERRIDE", "DIALOG_CHOOSE" }
function dc_ctl_line(name)
	local t = nil
	if type(control_map) == "table" then t = control_map[name] end
	local s = name .. " :"
	if type(t) == "table" then
		local k, v = next(t, nil)
		while k do
			s = s .. " " .. tostring(k) .. "=" .. tostring(v)
			k, v = next(t, k)
		end
	else
		s = s .. " " .. type(t)
	end
	return s
end

function dc_fix_controls(dump)
	if type(control_map) ~= "table" then return end
	if dump and not dc_ctl_dumped then
		dc_ctl_dumped = TRUE
		print("EMI-DC : HOTKEY_USE=" .. tostring(HOTKEY_USE) .. " HOTKEY_PICKUP=" .. tostring(HOTKEY_PICKUP) .. " HOTKEY_EXAMINE=" .. tostring(HOTKEY_EXAMINE) .. " RETURNKEY=" .. tostring(RETURNKEY) .. " PERIODKEY=" .. tostring(PERIODKEY))
		local i = 1
		while dc_ctl_names[i] do
			print("EMI-DC : " .. dc_ctl_line(dc_ctl_names[i]))
			i = i + 1
		end
	end
	if RETURNKEY and type(control_map.DEFAULT_ACT) == "table" and control_map.DEFAULT_ACT[RETURNKEY] then
		control_map.DEFAULT_ACT[RETURNKEY] = nil
		print("EMI-DC : Entree retiree de l'action par defaut (bouton A)")
	end
	dc_fix_sentence()
end

-- Bouton A = "utiliser" ("u") : sur PC, Entree lance l'action par defaut de l'objet vise, qui differe de
-- "utiliser" pour les personnages (parler : elaine.default_action = elaine.talkTo, gmi.lua) et quelques objets
-- (s'asseoir...). Entree n'etant plus l'action par defaut (voir plus haut), "parler" n'etait jamais lance : A
-- disait la reponse generique de "utiliser". Sans objet en main, "use" sur un objet qui a une action par defaut
-- devient donc "default_action", comme Entree sur PC (meme chemin que _controls.lua pour DEFAULT_ACT).
-- 02/12 : sauf si l'action par defaut est "regarder" ou "prendre" : le brasero du bateau (wed.lua) a regarder comme
-- action par defaut, A le faisait donc regarder au lieu de le renverser du pied (use), et la partie etait bloquee.
-- 03/12 soir : ni si c'est celle de tous les objets (Object.default_action, _objects.lua : une fonction a part qui
-- appelle lookAt, donc differente de n1.lookAt) : le radeau du marais (mot.lua, raft_obj.use = monter dessus) et tout
-- objet sans action par defaut a lui etaient regardes au lieu d'etre utilises.
function dc_sentence(verb, n1, n2, a, b)
	if verb == "use" and n2 == nil and type(n1) == "table" and n1.default_action
		and n1.default_action ~= n1.use and n1.default_action ~= n1.lookAt and n1.default_action ~= n1.pickUp
		and not (type(Object) == "table" and n1.default_action == Object.default_action) then
		local held = nil
		if type(system) == "table" and type(system.currentActor) == "table" then held = system.currentActor.is_holding end
		if not held then verb = "default_action" end
	end
	return dc_orig_sentence(verb, n1, n2, a, b)
end

function dc_fix_sentence()
	if type(Sentence) == "function" and Sentence ~= dc_sentence then
		dc_orig_sentence = Sentence
		Sentence = dc_sentence
		print("EMI-DC : bouton A = action par defaut des objets et personnages (parler)")
	end
end

function dc_mm_run(self, a, b, c)
	dc_fix_controls(TRUE)
	dc_mm_guard = TRUE
	dc_mm_skipped = 0
	return dc_orig_mm_run(self, a, b, c)
end

-- ---- B ou Start dans le menu du jeu : retour a la partie ----
-- Essai du 01/12 : remettre les champs numeriques du menu puis envoyer Entree ouvrait l'aide ou le chargement (le
-- curseur n'est pas un champ numerique de main_menu / main_menu.menu, et le menu ne s'ouvre pas toujours sur
-- "Reprendre"). On envoie maintenant Echap au menu, comme sur PC. Au premier appel, la structure du menu est
-- ecrite dans le journal (entrees, champs) pour viser "Reprendre" directement si Echap ne suffit pas.
function dc_mm_fields(t)
	local s = ""
	local k, v = next(t, nil)
	while k and strlen(s) < 600 do
		local tv = type(v)
		if tv == "number" or tv == "string" then
			s = s .. " " .. tostring(k) .. "=" .. tostring(v)
		else
			s = s .. " " .. tostring(k) .. ":" .. tv
		end
		k, v = next(t, k)
	end
	return s
end

function dc_mm_dump()
	if dc_mm_dumped or type(main_menu) ~= "table" then return end
	dc_mm_dumped = TRUE
	print("EMI-DC : main_menu" .. dc_mm_fields(main_menu))
	local m = main_menu.menu
	if type(m) ~= "table" then return end
	print("EMI-DC : main_menu.menu" .. dc_mm_fields(m))
	if type(m.items) ~= "table" then return end
	local i = 1
	while i <= 12 do
		local it = m.items[i]
		if type(it) == "table" then
			print("EMI-DC : entree " .. i .. dc_mm_fields(it))
		elseif it ~= nil then
			print("EMI-DC : entree " .. i .. " " .. type(it))
		end
		i = i + 1
	end
end

function dc_mm_in_game()
	if type(system) ~= "table" or system.currentSet == nil then return nil end
	if type(cdt) == "table" and system.currentSet == cdt then return nil end
	return TRUE
end

-- Journal du 01/12 (structure ecrite par dc_mm_dump) : curseur = main_menu.menu.cur_item, entree "Reprendre la
-- partie" = main_menu.resume_game_index (10). On y place le curseur puis Entree : le menu reprend la partie par son
-- propre chemin. Echap (essai precedent) n'avait aucun effet.
function dc_mm_resume(a, b, c, d)
	local k = system.controls
	local m = main_menu.menu
	if type(m) == "table" and type(main_menu.resume_game_index) == "number" then
		m.cur_item = main_menu.resume_game_index
	end
	print("EMI-DC : retour a la partie (B / Start dans le menu du jeu)")
	if type(a) == "table" then
		dc_orig_mm_button(a, k.KEY_RETURN, 1, d)
		return dc_orig_mm_button(a, k.KEY_RETURN, nil, d)
	end
	dc_orig_mm_button(k.KEY_RETURN, 1, c, d)
	return dc_orig_mm_button(k.KEY_RETURN, nil, c, d)
end

function dc_mm_button(a, b, c, d)
	dc_mm_dump()
	local key, pressed = dc_key(a, b, c)
	local k = nil
	if type(system) == "table" then k = system.controls end
	if pressed and type(k) == "table" and k.KEY_RETURN and not dc_mm_guard and dc_mm_in_game()
		and (key == k.KEY_ADD or key == k.KEY_F1) then
		return dc_mm_resume(a, b, c, d)
	end
	if dc_mm_guard then
		-- appel (touche, appui, valeur) ou (objet, touche, appui, valeur) : appui = 1, relachement = nil
		local pressed = b
		if type(a) == "table" then pressed = c end
		if pressed == nil then
			dc_mm_guard = nil
			return
		end
		dc_mm_skipped = dc_mm_skipped + 1
		if dc_mm_skipped < 4 then return end
		dc_mm_guard = nil -- securite : jamais plus de 3 appuis ignores
	end
	return dc_orig_mm_button(a, b, c, d)
end

-- Choix des repliques : la boite de dialogue valide la ligne choisie si la touche est dans DEFAULT_ACT. Entree en
-- a ete retiree (voir plus haut) : on la traite ici, seulement pendant un dialogue.
function dc_dlg_button(self, key, pressed, value)
	local r = dc_orig_dlg_button(self, key, pressed, value)
	if pressed and RETURNKEY and key == RETURNKEY and type(self) == "table" and type(control_map) == "table"
		and type(control_map.DEFAULT_ACT) == "table" and not control_map.DEFAULT_ACT[RETURNKEY]
		and self.execute_line and self.selected_line then
		start_script(self.execute_line, self, self.selected_line)
	end
	return r
end

-- Volumes par defaut sur Dreamcast : musique "Normal" (55, l'echelle du jeu va de 25 a 100), effets et voix "Eleve"
-- (100). Le jeu met la musique a 96 : elle couvrait les voix. Un reglage enregistre (efmi.cfg sur le VMU) reste prioritaire.
DC_MUSIC_VOLUME = 55
function dc_set_default_options(a, b, c)
	local r = dc_orig_set_default_options(a, b, c)
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" then
		system_prefs.cfg.musvolume = DC_MUSIC_VOLUME
		system_prefs.cfg.sfxvolume = 100
		system_prefs.cfg.vocvolume = 100
	end
	return r
end

function dc_fix_volumes()
	if type(system_prefs) ~= "table" then return end
	if type(system_prefs.set_default_options) == "function" and system_prefs.set_default_options ~= dc_set_default_options then
		dc_orig_set_default_options = system_prefs.set_default_options
		system_prefs.set_default_options = dc_set_default_options
	end
	-- valeurs par defaut deja posees avant ce crochet (premier demarrage, pas de efmi.cfg) : corrigees une fois
	if not dc_vol_fixed and type(system_prefs.cfg) == "table" and system_prefs.cfg.musvolume == 96 then
		dc_vol_fixed = TRUE
		system_prefs.cfg.musvolume = DC_MUSIC_VOLUME
		if IM_GROUP_MUSIC then SetGroupVolume(IM_GROUP_MUSIC, DC_MUSIC_VOLUME) end
		print("EMI-DC : volume de la musique par defaut a " .. DC_MUSIC_VOLUME)
	end
end

-- ---- Sauvegarde : nom automatique ----
-- Le jeu demande de taper un nom au clavier. A la manette, le bouton A envoie aussi la lettre "u" : la partie
-- s'appelait "u". On propose la date et l'heure (horloge de la console), et les lettres sont ignorees.
function dc_save_name()
	local d = date() -- "jj.mm.aaaa hh:mm.ss"
	if type(d) ~= "string" or strlen(d) < 16 then return "Partie" end
	return "Partie du " .. strsub(d, 1, 2) .. "/" .. strsub(d, 4, 5) .. " - " .. strsub(d, 12, 13) .. "h" .. strsub(d, 15, 16)
end

function dc_begin_save(self, a, b, c)
	local r = dc_orig_begin_save(self, a, b, c)
	local m = self
	if type(m) ~= "table" then m = saveload_menu end
	if type(m) == "table" and type(m.edit_line) == "table" then
		m.edit_line.text = dc_save_name()
		if type(m.draw_edit_line) == "function" then m.draw_edit_line(m) end
	end
	return r
end

-- ---- Installation (refaite si _menu.lua est recharge, ce qui recree les menus) ----
function dc_patch_menus()
	dc_set_texts()
	dc_fix_controls()
	dc_fix_volumes()
	if type(Dialog) == "table" and type(Dialog.buttonHandler) == "function" and Dialog.buttonHandler ~= dc_dlg_button then
		dc_orig_dlg_button = Dialog.buttonHandler
		Dialog.buttonHandler = dc_dlg_button
		print("EMI-DC : validation des repliques par Entree (bouton A)")
	end
	if type(settings_menu) == "table" and type(settings_menu.init) == "function" and settings_menu.init ~= dc_settings_init then
		dc_orig_settings_init = settings_menu.init
		settings_menu.init = dc_settings_init
		-- update_analog_status reactiverait les entrees joystick masquees
		settings_menu.update_analog_status = dc_noop
	end
	-- Raccourcis-lettres des menus (touche soulignee) : inutiles a la manette, et nuisibles. Le bouton A envoie
	-- a la fois Entree, "u" (utiliser) et "." (passer une ligne) : apres Entree dans un sous-menu, la lettre
	-- "u" arrivait au menu principal et choisissait "Retour au jeu". On les desactive dans ces menus.
	if type(main_menu) == "table" and main_menu.characterHandler ~= dc_noop then main_menu.characterHandler = dc_noop end
	if type(main_menu) == "table" and type(main_menu.run) == "function" and main_menu.run ~= dc_mm_run then
		dc_orig_mm_run = main_menu.run
		main_menu.run = dc_mm_run
	end
	if type(main_menu) == "table" and type(main_menu.buttonHandler) == "function" and main_menu.buttonHandler ~= dc_mm_button then
		dc_orig_mm_button = main_menu.buttonHandler
		main_menu.buttonHandler = dc_mm_button
	end
	if type(settings_menu) == "table" and settings_menu.characterHandler ~= dc_noop then settings_menu.characterHandler = dc_noop end
	if type(saveload_menu) == "table" then
		if saveload_menu.characterHandler ~= dc_noop then saveload_menu.characterHandler = dc_noop end
		if type(saveload_menu.begin_save_game) == "function" and saveload_menu.begin_save_game ~= dc_begin_save then
			dc_orig_begin_save = saveload_menu.begin_save_game
			saveload_menu.begin_save_game = dc_begin_save
			print("EMI-DC : nom de sauvegarde automatique")
		end
	end
	if type(help_menu) == "table" and help_menu.display_keyboard_page ~= dc_help_pad_page then
		help_menu.display_keyboard_page = dc_help_pad_page
		help_menu.display_gamepad_page = dc_help_inventory_page
		help_menu.display_inventory_page = dc_help_dialog_page
	end
end

-- _menu.lua peut etre charge (ou recharge) apres ce fichier : on s'accroche a dofile.
if dc_orig_dofile == nil then
	dc_orig_dofile = dofile
	dofile = function(f)
		local r = dc_orig_dofile(f)
		dc_patch_menus()
		-- menus charges : le moteur prend alors la photo de reference des sauvegardes (grim.cpp, patch menusnap)
		if f == "_menu.lua" then dc_menu_ready = 1 end
		return r
	end
end
dc_patch_menus()
print("EMI-DC : dc_menu.lua charge")

-- ---- Sauvegarde ratee : message d'echec au lieu de "Partie sauvegardee" ----
-- (en FIN de fichier : les parties designent les fonctions de ce script par leur rang ; ajouter du code a la fin
-- ne decale pas celles qui existent, voir lsave.cpp, patch luamenuver)
-- save_game (_options.lua) affiche "Partie sauvegardee" sans regarder le resultat. Le moteur (grim.cpp, patch
-- savemsg) pose dc_save_failed apres l'ecriture sur le VMU (relue et comparee, dc_vmu.cpp) : on remplace alors le
-- texte par le message d'echec du jeu lui-meme (deja traduit).
if dc_orig_make_text == nil then
	dc_orig_make_text = MakeTextObject
	MakeTextObject = function(t, a, b, c)
		if t == "/txtall484/Game saved." and dc_save_failed then
			t = "/txtall365/Your game was NOT saved!"
			-- 03/12 soir (patch savefull) : refusee faute de place sur la carte memoire -> le dire (log 027 : 44 blocs
			-- pour 42 libres avec 4 parties ; en supprimer une suffisait)
			if dc_save_full then t = "Partie NON sauvegardée : carte mémoire pleine" end
			print("EMI-DC : sauvegarde ratee, message d'echec affiche")
		end
		-- 02/12 : "Partie sauvegardee" peu visible sur une tele (petit texte du jeu) : grande police a contour,
		-- centre en haut de l'ecran, or (rouge si la sauvegarde a rate)
		if t == "/txtall484/Game saved." or t == "/txtall365/Your game was NOT saved!"
			or t == "Partie NON sauvegardée : carte mémoire pleine" then
			-- (aucun nom nouveau ici, pas meme une variable locale : chaque chaine nouvelle au demarrage change le
			-- dictionnaire des parties et les rend toutes illisibles, log 026 : "col" -> 2401 chaines)
			if t == "/txtall484/Game saved." then
				a = { x = 0, y = 0.55, center = TRUE, font = verb_font, fgcolor = MakeColor(255, 215, 70) }
			else
				a = { x = 0, y = 0.55, center = TRUE, font = verb_font, fgcolor = MakeColor(255, 70, 50) }
			end
		end
		return dc_orig_make_text(t, a, b, c)
	end
end

-- ---- Carte memoire absente ou trop pleine : avertissement au demarrage (patch vmuwarn, grim.cpp) ----
-- Appele par le moteur une fois les menus charges. st : 1 pas de VMU, 2 pas assez de place et aucune partie a
-- remplacer, 3 pas assez de place pour une nouvelle partie (remplacer une partie existante reste possible).
function dc_vmu_warn_task(st, nfree)
	local l1, l2
	if st == 1 then
		l1 = "Aucune carte mémoire détectée : la partie ne pourra pas être sauvegardée."
		l2 = "Branchez un VMU sur la manette avant de sauvegarder."
	elseif st == 2 then
		l1 = "Carte mémoire presque pleine : " .. nfree .. " blocs libres, environ 100 nécessaires."
		l2 = "Libérez de la place (menu de la console) pour pouvoir sauvegarder."
	else
		l1 = "Carte mémoire presque pleine : " .. nfree .. " blocs libres, environ 100 nécessaires."
		l2 = "Seul le remplacement d'une partie existante sera possible."
	end
	local t1 = MakeTextObject(l1, { x = 320, y = 200, center = TRUE, font = verb_flat_font, fgcolor = Red })
	local t2 = MakeTextObject(l2, { x = 320, y = 230, center = TRUE, font = verb_flat_font, fgcolor = Red })
	sleep_for(8000)
	KillTextObject(t1)
	KillTextObject(t2)
end

function dc_vmu_warn(st, nfree)
	print("EMI-DC : avertissement carte memoire (etat " .. st .. ", " .. nfree .. " blocs libres)")
	start_script(dc_vmu_warn_task, st, nfree)
end

-- Patch vmuwarn2 : le moteur pose dc_vmu_state / dc_vmu_free des la premiere image ; cette tache attend que le jeu
-- soit vraiment en cours (decor charge, pas de cinematique, menu ferme) puis affiche l'avertissement. Lancee au
-- premier dofile ou start_script existe (ce fichier est lu avant _system.lua).
function dc_vmu_watch()
	while dc_vmu_state == nil or type(system) ~= "table" or system.currentSet == nil
			or (cutSceneLevel ~= nil and cutSceneLevel > 0)
			or (type(main_menu) == "table" and main_menu.is_active == TRUE) do
		break_here()
	end
	sleep_for(2000)
	if dc_vmu_state > 0 then
		dc_vmu_warn_task(dc_vmu_state, dc_vmu_free)
	end
end

function dc_vmu_try_start()
	if dc_vmu_watch_started == nil and type(start_script) == "function" and type(break_here) == "function" then
		dc_vmu_watch_started = 1
		start_script(dc_vmu_watch)
	end
end

if dc_vmu_dofile == nil then
	dc_vmu_dofile = dofile
	dofile = function(f)
		local r = dc_vmu_dofile(f)
		dc_vmu_try_start()
		return r
	end
end
dc_vmu_try_start()

-- Rappel en rouge en debut de partie retire : l'ecran de demarrage (dc_vmu.cpp, dcVmuGate) suffit. La tache
-- n'est plus jamais lancee (fonctions gardees : les parties designent les fonctions de ce fichier par leur rang).
dc_vmu_watch_started = 1

-- Police des sous-titres de la version PS2 (arial14bos.laf, Arial gras avec contour et ombre, plus lisible a la
-- tele) : son _system.lua donne talk_font = verb_font = "arial14bos.laf" et verb_small_font = "arial13bos.laf".
-- Le build l'ajoute quand il trouve le LOCAL.M4B du disque PS2 (dc_ps2font.lua pose alors dc_ps2_talk_font).
-- GetSystemFonts (_system.lua, lu apres ce fichier) pose les polices puis appelle SetSayLineDefaults : on
-- remplace la police Caslon des repliques a ce moment-la.
dc_orig_SetSayLineDefaults = SetSayLineDefaults
function SetSayLineDefaults(t)
	if dc_ps2_talk_font and type(t) == "table" and t.font == "caslon16os.laf" then
		t.font = dc_ps2_talk_font
		talk_font = dc_ps2_talk_font
		verb_font = dc_ps2_talk_font
		verb_small_font = dc_ps2_small_font
	end
	return dc_orig_SetSayLineDefaults(t)
end

-- ---- Ecrans de la version PS2 : "Appuyez sur Start" au demarrage, sauvegardes en grille de 4 ----
-- (fin de fichier : voir plus haut). Actif si le build a trouve les donnees du disque PS2 (dc_ps2menu.lua, genere par
-- build.sh, pose dc_ps2_menus) : decor cdt_bg du cdt.set PS2 (13e plan, rang 12), logo fx/mk4logo.cos, papier plein
-- ecran (fx/dcpaper.cos = fx/paper.cos PS2, choree wear_fullscreen), vignettes fx/savescreen.cos PS2 (un acteur par
-- emplacement ; chorees f1..f4 = textures speciales 10..13 remplies par ThumbnailFromFile). Positions reprises du
-- _menu.lua PS2 (build_menu_page). Sauvegarde, chargement et effacement font les memes appels que le _menu.lua du PC
-- (finish_save_game, load_game, erase_game). Emplacements : efmi000.gsv a efmi003.gsv (sans "Saves/" : sur le VMU
-- les noms sont limites a 12 caracteres, "Saves/efmi001.gsv" devenait "Saves/ef.gsv" ; seul FileFindFirst l'enleve).
DC_SL_N = 4
DC_SL_POS = { { x = -0.88, y = 0.23 }, { x = 0.02, y = 0.23 }, { x = -0.88, y = -0.53 }, { x = 0.02, y = -0.53 } }
DC_SL_LR = { 2, 1, 4, 3 }
DC_SL_UD = { 3, 4, 1, 2 }

-- gestionnaire de touches appele (touche, appui, ...) ou (objet, touche, appui, ...) ; appui = 1, relachement = nil
function dc_key(a, b, c)
	if type(a) == "table" then return b, c end
	return a, b
end

-- cdt.enter du PC lance cdt.do_slides (generique puis introduction) : on lance l'ecran Press Start a la place.
function dc_cdt_enter(self, a, b)
	if not dc_ps2_menus or type(cdt) ~= "table" then return dc_orig_cdt_enter(self, a, b) end
	dc_ps_slides = cdt.do_slides
	cdt.do_slides = dc_ps_run
	local r = dc_orig_cdt_enter(self, a, b)
	cdt.do_slides = dc_ps_slides
	return r
end

function dc_ps_run()
	print("EMI-DC : ecran Press Start")
	-- menus charges ici, comme la PS2 (enter_menu) : la photo de reference des sauvegardes (patch menusnap) est prise
	-- au demarrage, toujours dans le meme etat, avant toute lecture du VMU
	if dc_menu_ready == nil then dofile("_menu.lua") end
	break_here()
	break_here()
	dc_ps_prev_handler = system.buttonHandler
	dc_ps_prev_char = system.characterHandler
	-- relance pour un chargement en jeu (dc_restart.cpp) : la partie est chargee tout de suite, sans Press Start ni
	-- grille (la photo des sauvegardes vient d'etre prise par _menu.lua, comme a un demarrage normal)
	local rf = DcResumeSave and DcResumeSave()
	if rf then
		break_here()
		break_here()
		dc_load_with_screen(rf, nil, 30)
		-- refusee : ecran Press Start habituel
	end
	if music_state and imCUE_Melee_Map then music_state:set_state(imCUE_Melee_Map) end
	dc_ps_show()
end

function dc_ps_show()
	cdt:current_setup(12) -- cdt_bg
	if not dc_ps_colors then
		dc_ps_colors = { MakeColor(255, 255, 255), MakeColor(255, 245, 190), MakeColor(255, 230, 130),
			MakeColor(255, 215, 70), MakeColor(255, 230, 130), MakeColor(255, 245, 190) }
	end
	dc_ps_txt = MakeTextObject("Appuyez sur {Start}", { x = 0, y = -0.5, center = TRUE, font = verb_font, fgcolor = dc_ps_colors[1] })
	dc_ps_logo = Actor:create(nil, nil, nil, "mk4logo")
	dc_ps_logo:set_wear_chore("fx/mk4logo.cos")
	dc_ps_logo:put_in_overworld()
	dc_ps_logo:setpos(0, 0.2, 1.8)
	dc_ps_armed = nil
	system.characterHandler = dc_noop
	system.buttonHandler = dc_ps_button
	single_start_script(dc_ps_blink)
	single_start_script(dc_ps_saver)
	start_script(dc_ps_arm)
end

-- appuis pris en compte a partir de la deuxieme image (le bouton A envoie plusieurs touches a la fois)
function dc_ps_arm()
	break_here()
	break_here()
	dc_ps_armed = TRUE
end

function dc_ps_blink()
	local i = 1
	while dc_ps_txt do
		ChangeTextObject(dc_ps_txt, { fgcolor = dc_ps_colors[i] })
		i = i + 1
		if i > 6 then i = 1 end
		sleep_for(150)
	end
end

function dc_ps_button(a, b, c, d)
	local key, pressed = dc_key(a, b, c)
	if not pressed or not dc_ps_armed then return end
	if key == system.controls.KEY_RETURN or key == system.controls.KEY_F1 then
		dc_ps_armed = nil
		start_script(dc_ps_go)
	end
end

function dc_ps_hide()
	if dc_ps_txt then
		KillTextObject(dc_ps_txt)
		dc_ps_txt = nil
	end
	if dc_ps_logo then
		dc_ps_logo:free()
		dc_ps_logo = nil
	end
	dc_ps_saver_free()
end

function dc_ps_go()
	dc_ps_hide()
	dc_slots_open("boot")
end

-- emplacement vide choisi au demarrage : generique et introduction du PC (cdt.do_slides), comme avant
function dc_ps_new_game()
	dc_slots_close()
	system.characterHandler = dc_ps_prev_char
	system.buttonHandler = dc_ps_prev_handler
	print("EMI-DC : nouvelle partie")
	dc_play_acc = 0
	dc_play_t0 = dc_clock()
	start_script(cdt.do_slides)
end

-- ---- Grille des sauvegardes ----
-- mode : "boot" (demarrage : charger ou commencer), "load", "save", "erase" (menu du jeu)
function dc_slots_open(mode)
	-- objets de l'inventaire gardes caches : liberes avant une sauvegarde (rien de plus dans la partie). Ici et pas dans
	-- dc_save_game : une fonction du portage en cours d'execution pendant la sauvegarde doit rester identique, sinon
	-- les parties deja faites sont refusees (04/12, journal 001)
	if mode == "save" and dc_inv_release then dc_inv_release("sauvegarde") end
	dc_sl = { mode = mode, cur = 1, items = {}, shots = {}, txt = {}, ntxt = 0 }
	if not dc_sl_colors then
		dc_sl_colors = { hi = MakeColor(175, 25, 15), lo = MakeColor(70, 40, 20), help = MakeColor(25, 30, 105) }
	end
	dc_sl.bg = Actor:create(nil, nil, nil, "dcpaper")
	dc_sl.bg:set_wear_chore("wear_fullscreen", "fx/dcpaper.cos")
	dc_sl.bg:setpos(0, 0, 1)
	dc_sl.bg:put_in_overworld()
	-- papier (sprite sans test de profondeur) dessine avant les vignettes : l'ordre des acteurs du premier plan suit
	-- la camera du decor ; en jeu une vignette passait avant lui et il la recouvrait (en haut a droite, ordre 2P413)
	SetActorSortOrder(dc_sl.bg.hActor, 100)
	AdvanceChore(dc_sl.bg.wear_chore, 0.1)
	dc_slots_scan()
	local i = 1
	while i <= DC_SL_N do
		dc_sl_shot(i)
		i = i + 1
	end
	-- curseur : premier emplacement vide pour sauvegarder, premiere partie sinon
	i = 1
	while i <= DC_SL_N do
		local st = dc_sl.items[i].state
		if (mode == "save" and st == "empty") or (mode ~= "save" and st == "ok") then
			dc_sl.cur = i
			i = DC_SL_N
		end
		i = i + 1
	end
	system.characterHandler = dc_noop
	system.buttonHandler = dc_sl_button
	dc_slots_draw()
	start_script(dc_sl_arm)
	print("EMI-DC : ecran des sauvegardes (" .. mode .. ")")
end

function dc_slots_scan()
	local base = MIN_LOAD_TEXTURE
	if not base then base = 10 end
	local i = 1
	while i <= DC_SL_N do
		local s = { fname = format("efmi%03d.gsv", i - 1), state = "empty" }
		local h = FileFindFirst(s.fname, "./")
		FileFindDispose()
		if h then
			local t = GetSaveGameData(s.fname)
			if type(t) == "table" and t[0] then
				s.state = "ok"
				s.name = t[0]
				if ThumbnailFromFile(base + i - 1, s.fname) then s.thumb = TRUE end
			else
				s.state = "bad"
			end
		end
		dc_sl.items[i] = s
		i = i + 1
	end
end

function dc_sl_shot(i)
	local s = dc_sl.items[i]
	local p = DC_SL_POS[i]
	local a = Actor:create(nil, nil, nil, "dcshot" .. tostring(i))
	a:set_wear_chore("fx/savescreen.cos")
	a:put_in_overworld()
	a:setpos(p.x / 1.6 + 0.25, p.y / 2 + 0.19, 0.7)
	AdvanceChore(a.wear_chore, 0.1)
	local ch = "defscreen"
	if s.state == "bad" then
		ch = "badscreen"
	elseif s.thumb then
		ch = "f" .. tostring(i)
	end
	-- choree avancee de 1 s (au lieu de 0,1) et reprise deux images plus tard (dc_sl_arm) : jeu en pause pendant
	-- le menu, la choree n'avance que par AdvanceChore ; vignette en haut a droite (f2) absente par moments
	-- (journal du 23/11 : texture bien creee, rien a l'ecran) -> l'image de la choree n'etait pas toujours atteinte.
	local h = a:play_chore(ch)
	AdvanceChore(h, 1)
	a.dc_ch = h
	dc_sl.shots[i] = a
end

function dc_sl_arm()
	break_here()
	break_here()
	if dc_sl then
		dc_sl.armed = TRUE
		local i = 1
		while i <= DC_SL_N do
			local a = dc_sl.shots[i]
			if a and a.dc_ch then AdvanceChore(a.dc_ch, 1) end
			i = i + 1
		end
	end
end

function dc_sl_label(i)
	local s = dc_sl.items[i]
	local n
	if s.state == "ok" then
		n = s.name
	elseif s.state == "bad" then
		n = "Partie illisible"
	elseif dc_sl.mode == "boot" then
		n = "Nouvelle partie"
	elseif dc_sl.mode == "save" then
		n = "Emplacement libre"
	else
		n = "Vide"
	end
	return tostring(i) .. ". " .. n
end

function dc_sl_text(t, x, y, props)
	props.x = x
	props.y = y
	dc_sl.ntxt = dc_sl.ntxt + 1
	dc_sl.txt[dc_sl.ntxt] = MakeTextObject(t, props)
end

function dc_sl_kill_texts()
	while dc_sl.ntxt > 0 do
		KillTextObject(dc_sl.txt[dc_sl.ntxt])
		dc_sl.txt[dc_sl.ntxt] = nil
		dc_sl.ntxt = dc_sl.ntxt - 1
	end
end

function dc_slots_draw()
	dc_sl_kill_texts()
	local m = dc_sl.mode
	local top = "Choisissez une partie à charger"
	if m == "boot" then
		top = "Choisissez une partie, ou un emplacement vide pour commencer"
	elseif m == "save" then
		top = "Choisissez l'emplacement de la sauvegarde"
	elseif m == "erase" then
		top = "Choisissez la partie à effacer"
	end
	dc_sl_text(top, 0, 0.9, { center = TRUE, font = verb_flat_font, fgcolor = dc_sl_colors.help })
	local i = 1
	while i <= DC_SL_N do
		local c = dc_sl_colors.lo
		if i == dc_sl.cur then c = dc_sl_colors.hi end
		-- "lieu - temps" : le temps de jeu passe sur une seconde ligne
		local l = dc_sl_label(i)
		local k = strfind(l, " - ", 1, 1)
		local k2 = k
		while k2 do
			k = k2
			k2 = strfind(l, " - ", k + 1, 1)
		end
		local l2 = nil
		if k then
			l2 = strsub(l, k + 3)
			l = strsub(l, 1, k - 1)
		end
		dc_sl_text(l, DC_SL_POS[i].x, DC_SL_POS[i].y, { ljustify = TRUE, font = medium_flat_font, fgcolor = c })
		if l2 then
			dc_sl_text(l2, DC_SL_POS[i].x + 0.07, DC_SL_POS[i].y - 0.085, { ljustify = TRUE, font = verb_flat_font, fgcolor = c })
		end
		i = i + 1
	end
	local bot
	if dc_sl.msg then
		bot = dc_sl.msg
	elseif dc_sl.confirm == "save" then
		bot = "Remplacer cette partie ?     {A} : oui     {B} : non"
	elseif dc_sl.confirm == "erase" then
		bot = "Effacer cette partie ?     {A} : oui     {B} : non"
	else
		bot = "{A} : valider     {B} : retour"
		i = 1
		while i <= DC_SL_N do
			if dc_sl.items[i].state ~= "empty" and m ~= "erase" then
				bot = bot .. "     {X} : effacer"
				i = DC_SL_N
			end
			i = i + 1
		end
	end
	dc_sl_text(bot, 0, -0.9, { center = TRUE, font = verb_flat_font, fgcolor = dc_sl_colors.help })
end

function dc_slots_close()
	if not dc_sl then return end
	dc_sl_kill_texts()
	local i = 1
	while i <= DC_SL_N do
		if dc_sl.shots[i] then dc_sl.shots[i]:free() end
		i = i + 1
	end
	if dc_sl.bg then dc_sl.bg:free() end
	dc_sl = nil
	system.buttonHandler = nil
	system.characterHandler = nil
end

function dc_sl_button(a, b, c, d)
	local key, pressed = dc_key(a, b, c)
	if not pressed or not dc_sl or not dc_sl.armed then return end
	local k = system.controls
	if dc_sl.confirm then
		if key == k.KEY_RETURN then
			local act = dc_sl.confirm
			dc_sl.armed = nil
			dc_sl.confirm = nil
			if act == "erase" then
				start_script(dc_sl_erase, dc_sl.cur)
			else
				start_script(dc_sl_save, dc_sl.cur)
			end
		elseif key == k.KEY_ESCAPE or key == k.KEY_ADD then
			dc_sl.confirm = nil
			dc_slots_draw()
		end
		return
	end
	if key == k.KEY_LEFT or key == k.KEY_RIGHT then
		dc_sl.cur = DC_SL_LR[dc_sl.cur]
		dc_slots_draw()
	elseif key == k.KEY_UP or key == k.KEY_DOWN then
		dc_sl.cur = DC_SL_UD[dc_sl.cur]
		dc_slots_draw()
	elseif key == k.KEY_RETURN or key == k.KEY_F1 then
		dc_sl_choose(dc_sl.cur)
	elseif key == k.KEY_ESCAPE or key == k.KEY_ADD then
		-- B : '+' (prendre) ; Echap seulement pendant une cinematique (keymapper EMI-DC, grim.cpp)
		dc_sl.armed = nil
		start_script(dc_sl_back)
	elseif key == k.KEY_E and dc_sl.items[dc_sl.cur].state ~= "empty" then
		dc_sl.confirm = "erase"
		dc_slots_draw()
	end
end

function dc_sl_choose(i)
	local st = dc_sl.items[i].state
	local m = dc_sl.mode
	if m == "save" then
		if st == "empty" then
			dc_sl.armed = nil
			start_script(dc_sl_save, i)
		else
			dc_sl.confirm = "save"
			dc_slots_draw()
		end
	elseif m == "erase" then
		if st ~= "empty" then
			dc_sl.confirm = "erase"
			dc_slots_draw()
		end
	elseif st == "ok" then
		dc_sl.armed = nil
		start_script(dc_sl_load, i)
	elseif st == "empty" and m == "boot" then
		dc_sl.armed = nil
		start_script(dc_ps_new_game)
	end
end

-- B : retour a l'ecran Press Start (demarrage) ou au menu du jeu (saveload_menu.return_to_main du PC)
function dc_sl_back()
	local m = dc_sl.mode
	dc_slots_close()
	if m == "boot" then
		dc_ps_show()
	elseif type(main_menu) == "table" then
		main_menu:run(TRUE)
	end
end

-- comme saveload_menu.finish_save_game du PC ; save_game (_options.lua) rend la main au jeu
function dc_sl_save(i)
	local f = dc_sl.items[i].fname
	local t = {}
	t[0] = dc_save_name2()
	if type(glob) == "table" then t[1] = glob.curr_CD end
	if type(system.currentSet) == "table" then t[2] = system.currentSet.setAbbrev end
	dc_slots_close()
	JustLoaded()
	system._SaveInfo = copy_table(t)
	system.buttonHandler = nil
	break_here()
	print("EMI-DC : sauvegarde dans " .. f)
	save_game(f)
end

-- Ecran de chargement (papier + "Chargement en cours") puis Load(f). restart : en jeu, relance du programme d'abord
-- (DcRestartLoad, dc_restart.cpp : tas neuf ; ne revient que si la relance est impossible). Rend la main si la
-- partie est refusee, ecran de chargement retire.
-- relance complete du jeu avant un chargement en jeu (dc_restart.cpp) : desactivee par defaut
dc_restart_load = nil

function dc_load_with_screen(f, restart, settle)
	-- papier de la grille garde en fond pendant le chargement, texte rouge par-dessus (sur fond noir, ni le rouge
	-- fonce ni un texte clair ne se voyaient assez)
	local bg = Actor:create(nil, nil, nil, "dcloadbg")
	bg:set_wear_chore("wear_fullscreen", "fx/dcpaper.cos")
	bg:setpos(0, 0, 1)
	bg:put_in_overworld()
	SetActorSortOrder(bg.hActor, 100)
	AdvanceChore(bg.wear_chore, 0.1)
	-- couleurs de la grille (relance : la grille n'a pas encore ete ouverte)
	local hi = MakeColor(175, 25, 15)
	if dc_sl_colors then hi = dc_sl_colors.hi end
	local t = MakeTextObject("/txtall485/Loading Game...", { x = 0, y = 0, center = TRUE, font = verb_flat_font, fgcolor = hi })
	local icon
	if type(load_icon) == "function" then icon = load_icon() end
	UndimAll()
	PurgePrimitiveQueue()
	break_here()
	break_here()
	-- relance (settle) : quelques images du moteur avant le chargement, comme au demarrage normal ou l'on passe par
	-- Press Start et la grille (journal du 01/12 : partie chargee avant la 1re image -> aucune voix lancee ensuite)
	if settle then
		local i = 0
		while i < settle do
			break_here()
			i = i + 1
		end
	end
	if restart and DcRestartLoad then
		-- 01/12 : chaque chargement en jeu morcelait le tas (plantage au 3e) : le jeu se relance et charge la partie
		-- au demarrage, comme depuis l'ecran titre. Ne revient que si la relance est impossible.
		DcRestartLoad(f)
	end
	print("EMI-DC : chargement de " .. f)
	Load(f)
	break_here()
	break_here()
	-- toujours la : partie refusee (autre version du jeu, fichier abime)
	KillTextObject(t)
	if icon then icon:free() end
	bg:free()
	print("EMI-DC : chargement refuse")
end

-- comme saveload_menu.load_game du PC ; si le moteur refuse la partie, on revient a la grille
function dc_sl_load(i)
	local f = dc_sl.items[i].fname
	local m = dc_sl.mode
	dc_slots_close()
	-- 02/12 : relance du jeu pour un chargement en jeu desactivee (dc_restart_load = TRUE pour la remettre) :
	-- chargement direct, comme avant
	dc_load_with_screen(f, dc_restart_load and m == "load")
	dc_slots_open(m)
	dc_sl.msg = "Impossible de charger cette partie (faite avec une autre version ?)"
	dc_slots_draw()
	sleep_for(4000)
	if dc_sl and dc_sl.msg then
		dc_sl.msg = nil
		dc_slots_draw()
	end
end

-- comme saveload_menu.erase_game du PC
function dc_sl_erase(i)
	local f = dc_sl.items[i].fname
	local m = dc_sl.mode
	print("EMI-DC : effacement de " .. f)
	remove(f)
	dc_slots_close()
	dc_slots_open(m)
	dc_sl.cur = i
	dc_slots_draw()
end

-- menu du jeu : Sauvegarder / Charger / Effacer ouvrent la grille au lieu de la liste du PC
function dc_slmenu_run(self, mode, a, b)
	if not dc_ps2_menus then return dc_orig_slmenu_run(self, mode, a, b) end
	local m = "load"
	if mode == SAVELOAD_MENU_SAVE_MODE then
		m = "save"
	elseif mode == SAVELOAD_MENU_ERASE_MODE then
		m = "erase"
	end
	dc_slots_open(m)
end

function dc_ps2_patch()
	if type(cdt) == "table" and type(cdt.enter) == "function" and cdt.enter ~= dc_cdt_enter then
		dc_orig_cdt_enter = cdt.enter
		cdt.enter = dc_cdt_enter
	end
	if type(saveload_menu) == "table" and type(saveload_menu.run) == "function" and saveload_menu.run ~= dc_slmenu_run then
		dc_orig_slmenu_run = saveload_menu.run
		saveload_menu.run = dc_slmenu_run
	end
	if dc_play_patch then dc_play_patch() end -- definie plus bas (fin de fichier)
	if dc_shut_up_everybody and type(shut_up_everybody) == "function" and shut_up_everybody ~= dc_shut_up_everybody then
		shut_up_everybody = dc_shut_up_everybody
	end
end

if dc_ps2_dofile == nil then
	dc_ps2_dofile = dofile
	dofile = function(f)
		local r = dc_ps2_dofile(f)
		dc_ps2_patch()
		return r
	end
end
dc_ps2_patch()

-- ---- Ecran Press Start, suite (fin de fichier) ----
-- Au demarrage, le PC va au menu principal (decor blank.set) s'il trouve des parties (handle_startup de _system.lua,
-- premier argument vrai) et ne passe par cdt.set qu'avec "Nouvelle partie". Comme la PS2 : toujours cdt.set, donc
-- l'ecran Press Start, puis la grille. handle_startup est installe apres le chargement de _system.lua : on
-- l'enveloppe depuis SetSayLineDefaults (appele par GetSystemFonts au debut de BOOT, avant BOOTTWO).
function dc_handle_startup(a, b, c)
	if dc_ps2_menus then a = nil end
	return dc_orig_handle_startup(a, b, c)
end

function dc_ps2_patch2()
	if type(handle_startup) == "function" and handle_startup ~= dc_handle_startup then
		dc_orig_handle_startup = handle_startup
		handle_startup = dc_handle_startup
	end
	dc_ps2_patch()
end

dc_ps2_ssld = SetSayLineDefaults
function SetSayLineDefaults(t)
	dc_ps2_patch2()
	return dc_ps2_ssld(t)
end

-- Personnage devant l'ecran (cdt.screen_saver de la PS2, simplifie) : un des 6 costumes de la PS2, sur un socle a
-- (0, -d/2, d), qui tourne sur lui-meme et joue ses attentes ; change toutes les 10 a 20 s, en fondu.
DC_PS_COS = { "guywedding.cos", "monkey.cos", "elaine_wedding.cos", "carla.cos", "otis.cos", "navigator.cos" }
DC_PS_DIST = { 1.7, 0.7, 1.7, 1.5, 1.7, 1.5 }
DC_PS_IDLES = { { "idle", "idle2", "idle3", "talk_akimbo", "stepright_ball", "mk_react_deflect", "grog_punch" },
	{ "idle1", "talk_gesture1", "point", "point2", "headslap", "beatchest", "wavearms" },
	{ "idle1", "reaction2", "foot_tap", "cross_arms" }, { "idle1" }, { "idle1", "idle2" }, { "idle1" } }

function dc_ps_saver_free()
	if find_script(dc_ps_idles) then stop_script(dc_ps_idles) end
	if dc_ps_who then
		dc_ps_who:free()
		dc_ps_who = nil
	end
	if dc_ps_ped then
		dc_ps_ped:free()
		dc_ps_ped = nil
	end
end

function dc_ps_idles(who, list)
	while TRUE do
		sleep_for(rndint(1, 5) * 1000)
		local c = who:play_chore(pick_from_nonweighted_table(list))
		who:wait_for_chore(c)
	end
end

function dc_ps_saver()
	dc_ps_saver_free()
	dc_ps_ped = Actor:create(nil, nil, nil, "pedastal")
	dc_ps_who = Actor:create(nil, nil, nil, "who")
	local who = dc_ps_who
	local last = 0
	while dc_ps_who == who do
		local n = rndint(1, 6)
		while n == last do n = rndint(1, 6) end
		last = n
		local d = DC_PS_DIST[n]
		if find_script(dc_ps_idles) then stop_script(dc_ps_idles) end
		who:set_wear_chore("wear_default", DC_PS_COS[n])
		who:set_rest_chore("stand")
		dc_ps_ped:put_in_overworld()
		dc_ps_ped:setpos(0, -d / 2, d)
		who:put_in_overworld()
		dc_ps_ped:attach(who)
		who:put_in_overworld()
		who:setpos(0, 0, 0)
		who:setrot(0, 0, 0)
		start_script(dc_ps_idles, who, DC_PS_IDLES[n])
		if ALPHA_REPLACE then
			who:set_global_alpha_mode(ALPHA_REPLACE)
			who:set_global_alpha(0)
			start_script(who.fadeto_global_alpha, who, 1, 250)
		end
		local rot = 0
		local t = 0
		local dur = rndint(10, 20) * 1000
		while dc_ps_who == who and t < dur do
			rot = rot + 0.05 * system.frameTime
			if rot >= 360 then rot = rot - 360 end
			who:setrot(0, rot, 0)
			t = t + system.frameTime
			break_here()
		end
		if dc_ps_who == who and ALPHA_REPLACE then
			start_script(who.fadeto_global_alpha, who, 0, 250)
			sleep_for(300)
		end
	end
end

-- ---- Nom des parties comme la PS2 : lieu + temps de jeu (fin de fichier) ----
-- PS2 (_menu.lua, finish_save_game) : texte "/txtsav<setAbbrev>/" du decor (ou "/txtact0xx/" pour les cartons
-- d'acte) suivi de system.elapsed_h / elapsed_m. Ici le texte est traduit a la sauvegarde (la duree ajoutee
-- empecherait la traduction a l'affichage) ; sans traduction dans script.tab : nom date comme avant.
-- Temps de jeu : dc_play_acc (minutes, garde dans la partie) + horloge depuis dc_play_t0. En minutes depuis 2024 :
-- les nombres Lua du moteur sont des float (24 bits exacts), des secondes depuis 2000 perdaient la precision. save_game enveloppe :
-- cumul juste avant l'ecriture ; apres, ou apres un chargement (la partie reprend dans save_game), l'horloge repart.
DC_MONTH_DAYS = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 }

function dc_clock()
	local d = date() -- "jj.mm.aaaa hh:mm.ss"
	if type(d) ~= "string" or strlen(d) < 19 then return 0 end
	local day = tonumber(strsub(d, 1, 2))
	local mon = tonumber(strsub(d, 4, 5))
	local yr = tonumber(strsub(d, 7, 10))
	if not day or not mon or not yr or mon < 1 or mon > 12 then return 0 end
	if yr < 2024 then yr = 2024 end
	local days = (yr - 2024) * 365 + floor((yr - 2021) / 4) + DC_MONTH_DAYS[mon] + day
	if mon > 2 and mod(yr, 4) == 0 then days = days + 1 end
	local h = tonumber(strsub(d, 12, 13)) or 0
	local m = tonumber(strsub(d, 15, 16)) or 0
	return (days * 24 + h) * 60 + m
end

function dc_play_seconds()
	if not dc_play_t0 then dc_play_t0 = dc_clock() end
	local dt = dc_clock() - dc_play_t0
	if dt < 0 then dt = 0 end -- horloge de la console changee
	return (dc_play_acc or 0) + dt
end

function dc_save_game(f, a, b)
	dc_play_acc = dc_play_seconds()
	dc_play_t0 = dc_clock()
	local r = dc_orig_save_game(f, a, b)
	dc_play_t0 = dc_clock()
	return r
end

function dc_play_patch()
	if type(save_game) == "function" and save_game ~= dc_save_game then
		dc_orig_save_game = save_game
		save_game = dc_save_game
	end
end

function dc_place_name()
	local st = system.currentSet
	if type(st) ~= "table" or type(st.setAbbrev) ~= "string" then return nil end
	local id = "/txtsav" .. st.setAbbrev .. "/"
	if st.setAbbrev == "act" and type(glob) == "table" then
		id = "/txtact015/"
		if glob.curr_act == 1 then id = "/txtact011/" elseif glob.curr_act == 2 then id = "/txtact021/" elseif glob.curr_act == 3 then id = "/txtact022/" end
	end
	local t = LocalizeString(id)
	if type(t) == "string" and type(trim_header) == "function" then t = trim_header(t) end
	if type(t) ~= "string" or t == "" then
		-- textes /txtsav/ absents du script.tab du PC (seulement dans I9N.M4B de la PS2) : table DC_PLACES
		if DC_PLACES and DC_PLACES[st.setAbbrev] then return DC_PLACES[st.setAbbrev] end
		print("EMI-DC : pas de nom de lieu pour " .. st.setAbbrev)
		return nil
	end
	return t
end

function dc_save_name2()
	local p = dc_place_name()
	if not p then return dc_save_name() end
	local s = floor(dc_play_seconds()) -- minutes
	local h = floor(s / 60)
	local m = s - h * 60
	local mm = tostring(m)
	if m < 10 then mm = "0" .. mm end
	return p .. " - " .. tostring(h) .. "h" .. mm
end

dc_play_patch()

-- Noms des lieux pour les parties (fin de fichier) : les textes /txtsav<decor>/ de la PS2 ne sont pas dans le
-- script.tab du PC. Noms courts en francais, par decor (liste de _sets.lua) ; decor absent : nom date.
DC_PLACES = {
	tri = "Carte des trois îles", wed = "Navire des jeunes mariés", gmi = "Manoir du gouverneur",
	gme = "Manoir du gouverneur", voo = "Boutique vaudou", scu = "SCUMM Bar", mdo = "Docks de Mêlée",
	shi = "Chantier naval", mhe = "Maison de Meathook", mhi = "Maison de Meathook", mem = "Carte de Mêlée",
	mel = "Ville de Mêlée", lua = "Bar Lua", kit = "Cuisine", law = "Cabinet d'avocats", vau = "Salle des coffres",
	ban = "Banque", bas = "Boutique d'appâts", hos = "Cabane en bâtons", hoj = "Palais de justice", lag = "Lagon",
	ulg = "Fond du lagon", mot = "Brumes du Temps", uch = "Caverne sous-marine", unc = "Caverne souterraine",
	pph = "Repaire de Pegnose Pete", ["for"] = "Forêt", lum = "Carte de Lucre", oze = "Chez Ozzie",
	ozi = "Chez Ozzie", pop = "Boutique de prothèses", luc = "Ville de Lucre", mig = "Micro-grogerie",
	cgs = "Navire de Casaba", cpt = "Atoll de Knuttin", kab = "Atoll de Knuttin", pta = "Académie des pirates",
	gpt = "Ville de Jambalaya", plt = "Planet Threepwood", sta = "Chez Stan", stb = "Starbuccaneers",
	jam = "Carte de Jambalaya", pla = "Concours de plongeon", hei = "Dans la tête de singe", col = "Église de LeChuck",
	can = "Canyon", lav = "Champ de lave", gom = "Mine d'or", jun = "Jungle", mib = "Plage de Monkey Island",
	moh = "Tête de singe", mom = "Carte de Monkey Island", mon = "Village de Monkey Island",
	pac = "Rocher de Pachinko", toc = "Camp de Herman", tow = "Tour", fin = "Monkey Island"
}

-- shut_up_everybody (_actors.lua) appelle a:shut_up() pour chaque acteur de system.actorTable qui parle ; une
-- entree sans methodes (table d'acteur sans son tag Actor) arretait le script appelant : "call expression not a
-- function" dans kill_override (cinematique cs_dock impossible a passer avec B). Version qui saute ces entrees et
-- dit laquelle dans le journal (une fois).
function dc_shut_up_everybody()
	local k, a = next(system.actorTable, nil)
	while k do
		if type(a) == "table" and a.hActor and IsMessageGoing(a.hActor) then
			if type(a.shut_up) == "function" then
				a:shut_up()
			elseif not dc_shut_warned then
				dc_shut_warned = 1
				print("EMI-DC : acteur sans methodes dans actorTable : cle " .. tostring(k) .. ", nom " .. tostring(a.name))
			end
		end
		k, a = next(system.actorTable, k)
	end
end

dc_ps2_patch()

-- Jauges de performance (images/s, temps du moteur et du rendu, memoire libre) en haut a gauche de l'ecran.
-- L'entree "Joystick/Gamepad" du menu des options (sans objet sur Dreamcast) devient "Jauges de performance" :
-- gauche/droite ou A l'allument ou l'eteignent (toggle_joystick remplace). Le moteur lit le global dc_perf toutes
-- les 30 images (gfx_pvr.cpp). Le choix est garde dans system_prefs.cfg.dc_perf ("ON"/"OFF").
function dc_perf_apply()
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" and system_prefs.cfg.dc_perf == "ON" then
		dc_perf = TRUE
	else
		dc_perf = nil
	end
end

function dc_perf_toggle()
	if dc_perf then dc_perf = nil else dc_perf = TRUE end
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" then
		if dc_perf then system_prefs.cfg.dc_perf = "ON" else system_prefs.cfg.dc_perf = "OFF" end
		if type(system_prefs.saveprefs) == "function" then system_prefs:saveprefs() end
	end
	if type(message_text) == "table" and type(message_text.set) == "function" then
		if dc_perf then message_text:set("Jauges de performance affichées") else message_text:set("Jauges de performance masquées") end
	end
	print("EMI-DC : jauges de performance " .. ((dc_perf and "affichees") or "masquees"))
end

function dc_perf_item(self)
	dc_perf_after_init()
	if type(self) ~= "table" or type(self.menu) ~= "table" or type(self.menu.items) ~= "table" then return end
	local m = self.menu
	local i = self.joystick_index
	if type(i) ~= "number" or type(m.items[i]) ~= "table" then
		-- entree trouvee par son texte ("/txtall132/&Joystick/Gamepad")
		i = nil
		local k = 1
		while type(m.num_items) == "number" and k <= m.num_items do
			if type(m.items[k]) == "table" and type(m.items[k].text) == "string" and strfind(m.items[k].text, "txtall132") then i = k end
			k = k + 1
		end
	end
	if not i then
		print("EMI-DC : entree joystick introuvable, pas d'option pour les jauges de performance")
		return
	end
	local it = m.items[i]
	it.text = "Jauges de performance"
	if type(it.txtprops) == "table" then
		it.txtprops.disabled = nil
		if OptionsColor then it.txtprops.fgcolor = OptionsColor end
	end
	if type(self.gauges) == "table" and type(self.gauges[i]) == "table" then
		local g = self.gauges[i]
		g.disabled = nil
		if type(g.txtprops) == "table" then
			g.txtprops.disabled = nil
			if OptionsColor then g.txtprops.fgcolor = OptionsColor end
		end
		if not dc_perf_gauge_logged then
			dc_perf_gauge_logged = 1
			local s = "EMI-DC : jauge joystick (entree " .. i .. ") :"
			local k, v = next(g, nil)
			while k do
				s = s .. " " .. tostring(k) .. "=" .. tostring(v)
				k, v = next(g, k)
			end
			print(s)
		end
	end
	dc_perf_menu = self
	dc_perf_index = i
	-- gauche/droite (set_cur_value) ou A (choose_item) sur l'entree : l'etat suit la valeur de sa jauge
	toggle_joystick = dc_perf_sync
	if self.set_cur_value ~= dc_perf_set_cur_value and type(self.set_cur_value) == "function" then
		dc_perf_orig_set_cur_value = self.set_cur_value
		self.set_cur_value = dc_perf_set_cur_value
	end
	if self.choose_item ~= dc_perf_choose_item and type(self.choose_item) == "function" then
		dc_perf_orig_choose_item = self.choose_item
		self.choose_item = dc_perf_choose_item
	end
	-- l'option analogique (masquee) suivait l'etat du joystick : ne plus la reactiver
	self.update_analog_status = dc_noop
	if type(update_analog_status) == "function" then update_analog_status = dc_noop end
	print("EMI-DC : option jauges de performance a l'entree " .. i)
end

-- La jauge de l'entree (Active/Desactive) est construite par l'init d'origine a partir de cfg.joystick_enabled :
-- le temps de l'init, cette valeur suit l'etat des jauges de performance, puis reprend sa vraie valeur (au demarrage,
-- loadprefs active le joystick si elle vaut ON).
function dc_perf_before_init()
	dc_perf_apply()
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" then
		dc_perf_joy_saved = system_prefs.cfg.joystick_enabled
		if dc_perf then system_prefs.cfg.joystick_enabled = "ON" else system_prefs.cfg.joystick_enabled = "OFF" end
	end
end

function dc_perf_after_init()
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" then
		system_prefs.cfg.joystick_enabled = dc_perf_joy_saved
	end
end

-- Etat des jauges de performance lu sur la jauge de l'entree (valeur 1 = active) ; garde et annonce si change.
function dc_perf_gauge()
	local m = dc_perf_menu
	if type(m) == "table" and type(m.gauges) == "table" and type(dc_perf_index) == "number" then
		return m.gauges[dc_perf_index]
	end
	return nil
end

function dc_perf_sync()
	local g = dc_perf_gauge()
	if type(g) ~= "table" then return end
	local on = nil
	if g.value == 1 then on = TRUE end
	if on == dc_perf then return end
	dc_perf_toggle()
end

function dc_perf_set_cur_value(self, a, b, c)
	if dc_move_menu(self, nil) then return end
	local r = dc_perf_orig_set_cur_value(self, a, b, c)
	if type(self.menu) == "table" and self.menu.cur_item == dc_perf_index then dc_perf_sync() end
	return r
end

function dc_perf_choose_item(self, a, b, c)
	if dc_move_menu(self, TRUE) then return end
	if type(self.menu) == "table" and self.menu.cur_item == dc_perf_index then
		local g = dc_perf_gauge()
		if type(g) == "table" and type(g.value) == "number" then
			g.value = 1 - g.value
			if type(self.update_gauges) == "function" then self:update_gauges() end
			dc_perf_sync()
		end
		return
	end
	return dc_perf_orig_choose_item(self, a, b, c)
end

-- ---- Inventaire comme sur PS2 (fin de fichier) ----
-- InventoryButtonHandler (_controls.lua, identique PC / PS2) : USE (ou DEFAULT_ACT pendant une combinaison) ->
-- choisir le 1er objet a combiner puis combiner ; DEFAULT_ACT ou PICK_UP -> close_inventory() = sortir avec l'objet ;
-- INVENTORY / OVERRIDE -> annuler la combinaison ou fermer ; LOOK_AT -> regarder. Sur PS2 chaque bouton envoie UNE
-- action : X = DEFAULT_ACT (sortir avec l'objet, ou finir une combinaison), Triangle = USE (combiner), Carre =
-- PICK_UP. Ici A envoie ".", "u" (USE) et Entree (retiree de DEFAULT_ACT) : dans l'inventaire, A commencait donc une
-- combinaison au lieu de prendre l'objet. Dans l'inventaire : A = DEFAULT_ACT (prendre l'objet, ou finir la
-- combinaison), B = USE (combiner), X = regarder, Y = fermer / annuler la combinaison.
function dc_inv_first(t)
	if type(t) ~= "table" then return nil end
	local k, v = next(t, nil)
	while k do
		if v then return k end
		k, v = next(t, k)
	end
	return nil
end

function dc_inv_button(key, pressed, value)
	local cm = control_map
	local k = nil
	if type(system) == "table" then k = system.controls end
	if type(cm) ~= "table" or type(k) ~= "table" then return dc_orig_inv_button(key, pressed, value) end
	local use = dc_inv_first(cm.USE)
	local act = dc_inv_first(cm.DEFAULT_ACT)
	if type(cm.USE) == "table" and cm.USE[key] and key ~= k.KEY_ADD then
		return -- "u" envoye par A : remplace par Entree (ci-dessous)
	end
	if RETURNKEY and key == RETURNKEY and act then
		if pressed and not dc_inv_said_a then
			dc_inv_said_a = TRUE
			print("EMI-DC : inventaire, A = prendre l'objet (ou finir la combinaison), B = combiner")
		end
		return dc_orig_inv_button(act, pressed, value)
	end
	if type(cm.PICK_UP) == "table" and cm.PICK_UP[key] and use then
		return dc_orig_inv_button(use, pressed, value)
	end
	return dc_orig_inv_button(key, pressed, value)
end

function dc_inv_patch()
	if dc_mot_patch then dc_mot_patch() end
	if dc_invkeep_patch then dc_invkeep_patch() end
	if dc_duck_patch then dc_duck_patch() end
	if type(InventoryButtonHandler) == "function" and InventoryButtonHandler ~= dc_inv_button then
		dc_orig_inv_button = InventoryButtonHandler
		InventoryButtonHandler = dc_inv_button
		print("EMI-DC : inventaire a la PS2 (A prendre, B combiner)")
	end
	if type(dc_help_inventory) == "table" then
		dc_help_inventory[8] = "Prendre l'objet"
		dc_help_inventory[10] = "Combiner avec un autre objet"
	end
end

if dc_inv_dofile == nil then
	dc_inv_dofile = dofile
	dofile = function(f)
		local r = dc_inv_dofile(f)
		dc_inv_patch()
		return r
	end
end
dc_inv_patch()

-- ---- Mode de deplacement "Dreamcast" (fin de fichier) ----
-- "Type de mouvement" du menu Options : Mode absolu (par rapport a Guybrush), Mode relatif (par rapport a la camera),
-- et Mode Dreamcast : relatif a la camera, mais la camera qui sert de repere est gardee tant qu'on tient la meme
-- direction (patch dcmove, WalkActorVector) : plus d'aller-retour entre deux plans quand la camera se retourne.
-- Reglage dc_move (1 ou 0) range avec les autres (efmi.cfg sur le VMU) ; le moteur le lit lui-meme.
function dc_move_get()
	if type(system_prefs) == "table" and type(system_prefs.cfg) == "table" and system_prefs.cfg.dc_move == 1 then
		return TRUE
	end
	return nil
end

function dc_move_item(self)
	dc_move_index = nil
	if type(self) ~= "table" or type(self.gauges) ~= "table" or type(self.movement_index) ~= "number" then
		print("EMI-DC : entree du type de mouvement introuvable, pas de mode Dreamcast")
		return
	end
	local g = self.gauges[self.movement_index]
	if type(g) ~= "table" or type(g.value_text) ~= "table" then
		print("EMI-DC : jauge du type de mouvement introuvable, pas de mode Dreamcast")
		return
	end
	g.max_value = 2
	g.value_text[2] = "Mode Dreamcast"
	if g.value == 1 and dc_move_get() then g.value = 2 end
	dc_move_index = self.movement_index
end

-- gauche/droite (set_cur_value, jauge deja changee) ou A (choose_item : valeur suivante) sur le type de mouvement
function dc_move_menu(self, adv)
	if not dc_move_index or type(self) ~= "table" or type(self.menu) ~= "table" or self.menu.cur_item ~= dc_move_index then
		return nil
	end
	local g = self.gauges[dc_move_index]
	if type(g) ~= "table" or type(g.value) ~= "number" then return nil end
	if adv then
		g.value = g.value + 1
		if g.value > 2 then g.value = 0 end
		if type(self.update_gauges) == "function" then self:update_gauges() end
	end
	local cfg = system_prefs.cfg
	if g.value == 0 then
		MarioControl = FALSE
		cfg.camera_mode = system_prefs.OFF
		cfg.dc_move = 0
	else
		MarioControl = TRUE
		cfg.camera_mode = system_prefs.ON
		if g.value == 2 then cfg.dc_move = 1 else cfg.dc_move = 0 end
	end
	if type(message_text) == "table" and type(message_text.set) == "function" then
		if g.value == 0 then message_text:set("/txtall083/Character-Relative movement selected")
		elseif g.value == 1 then message_text:set("/txtall082/Camera-Relative movement selected")
		else message_text:set("Mode Dreamcast sélectionné") end
	end
	print("EMI-DC : type de mouvement " .. g.value .. " (0 absolu, 1 relatif, 2 Dreamcast)")
	return TRUE
end

-- ---- Marais (mot.lua) : journal du trajet en radeau vers Pegnose Pete (03/12 soir) ----
-- mot:leave(dir) est appele par les declencheurs du bord de chaque zone (haut 1 = N, droite 2 = E, bas 3 = S,
-- gauche 4 = O). Le trajet suit glob.map (fait au hasard par create_pegnose_map, ecrit dans le dossier de Dave) :
-- sortie acceptee seulement si zone (cur_setup_id), direction et heure de l'horloge (mins:secs) sont celles de
-- mot.this_map_thing ; sinon "random move" (zone et heure au hasard). Retour joueur : arrive toujours dans une zone
-- dont l'heure n'est pas dans ses notes -> on ecrit au journal ce qui est attendu et ce qui est fait.
function dc_mot_str(v)
	if v == nil then return "?" end
	return tostring(v)
end

function dc_mot_map()
	if type(glob) ~= "table" or type(glob.map) ~= "table" then
		print("RADEAU : pas de trajet (glob.map absent)")
		return
	end
	print("RADEAU : trajet, depart " .. dc_mot_str(glob.map_start_index) .. ", " .. dc_mot_str(glob.map_steps) .. " etapes")
	local i = 1
	while i <= 12 do
		local t = glob.map[i]
		if type(t) == "table" then
			print("RADEAU :  [" .. i .. "] zone " .. dc_mot_str(t.setup) .. " heure " .. dc_mot_str(t.mins) .. ":" ..
				dc_mot_str(t.secs) .. " direction " .. dc_mot_str(t.direction) .. " suivant " .. dc_mot_str(t.next))
		end
		i = i + 1
	end
end

-- 03/12 nuit (log 029) : depart ("attendu zone 3" depuis la zone 1) : aucune sortie ne pouvait etre acceptee.
-- Log 030 (trajet entier) : les noeuds etaient bons, c'est glob.map_start_index qui etait faux (2 au lieu de 5) ;
-- la premiere reparation (zones remises en partant de ce faux depart) avait abime les zones, et
-- mot:setup_other_guybrush (mot.lua:737, l'autre Guybrush a la grille) s'arretait sur une erreur : rien a la grille.
-- Le vrai depart est le seul noeud 1..map_steps qu'aucun autre ne designe par next (create_pegnose_map,
-- _actorslucre.lua, chaine tous les noeuds par find_blank_node). On le remet, puis les zones le long du trajet selon
-- create_pegnose_map : etape 1 zone 1, 4e etape 6 (la grille), avant-derniere 5, les autres 2 a 4 (deux etapes
-- de suite pas dans la meme zone). Heures et directions (le dossier de Dave) jamais touchees.
function dc_mot_fix()
	if type(glob) ~= "table" or type(glob.map) ~= "table" or type(glob.map_steps) ~= "number" then return nil end
	local n = glob.map_steps
	local fixed = 0
	-- depart : noeud que personne ne designe
	local refd = {}
	local k = 1
	while k <= n do
		if type(glob.map[k]) == "table" and type(glob.map[k].next) == "number" then refd[glob.map[k].next] = 1 end
		k = k + 1
	end
	local start = nil
	local count = 0
	k = 1
	while k <= n do
		if type(glob.map[k]) == "table" and not refd[k] then
			start = k
			count = count + 1
		end
		k = k + 1
	end
	if count == 1 and start ~= glob.map_start_index then
		print("RADEAU : depart du trajet repare, noeud " .. dc_mot_str(glob.map_start_index) .. " -> " .. start)
		local wasStart = glob.map[glob.map_start_index or 0]
		glob.map_start_index = start
		fixed = fixed + 1
		if type(mot) == "table" and (mot.this_map_thing == wasStart or mot.map_step == 0) then
			mot.this_map_thing = glob.map[start]
			mot.map_step = 0
			mot.mins = glob.map[start].mins
			mot.secs = glob.map[start].secs
			if type(mot.set_clock_hands) == "function" and type(mot.sechand) == "table" then mot:set_clock_hands() end
		end
	elseif count ~= 1 then
		print("RADEAU : depart du trajet introuvable (" .. count .. " noeuds sans precedent), pas de reparation")
		return nil
	end
	-- zones le long du trajet
	local i = glob.map_start_index
	local step = 1
	local prev = 0
	while step <= n and type(i) == "number" and type(glob.map[i]) == "table" do
		local t = glob.map[i]
		local want = t.setup
		if step == 1 then want = 1
		elseif step == 4 then want = 6
		elseif step == n - 1 then want = 5
		elseif (want ~= 2 and want ~= 3 and want ~= 4) or want == prev then
			want = 2
			if want == prev then want = 3 end
		end
		if want ~= t.setup then
			print("RADEAU : trajet repare, etape " .. step .. " (noeud " .. i .. ") zone " .. dc_mot_str(t.setup) .. " -> " .. want)
			t.setup = want
			fixed = fixed + 1
		end
		prev = want
		i = t.next
		step = step + 1
	end
	if fixed > 0 then return TRUE end
	return nil
end

-- mot:enter (arrivee au marais, remet this_map_thing au depart) : reparation avant
function dc_mot_enter(self, a, b, c)
	if dc_mot_fix() then dc_mot_map() end
	return dc_orig_mot_enter(self, a, b, c)
end

function dc_mot_leave(self, dir, a, b)
	-- (a chaque sortie : dc_mot_logged est garde dans les parties, une partie rechargee ne repasserait pas ici)
	if dc_mot_fix() or not dc_mot_logged then
		dc_mot_logged = TRUE
		dc_mot_map()
	end
	local t = mot.this_map_thing
	if type(t) ~= "table" then t = {} end
	print("RADEAU : sortie direction " .. dc_mot_str(dir) .. " (1 N, 2 E, 3 S, 4 O) depuis la zone " ..
		dc_mot_str(mot.cur_setup_id) .. ", horloge " .. dc_mot_str(mot.mins) .. ":" .. dc_mot_str(mot.secs) ..
		" ; attendu zone " .. dc_mot_str(t.setup) .. ", direction " .. dc_mot_str(t.direction) .. ", heure " ..
		dc_mot_str(t.mins) .. ":" .. dc_mot_str(t.secs) .. ", etape " .. dc_mot_str(mot.map_step))
	local r = dc_orig_mot_leave(self, dir, a, b)
	print("RADEAU : -> zone " .. dc_mot_str(mot.cur_setup_id) .. ", horloge " .. dc_mot_str(mot.mins) .. ":" ..
		dc_mot_str(mot.secs) .. ", perdu " .. dc_mot_str(mot.lost_count) .. " fois")
	return r
end

function dc_mot_patch()
	if type(mot) == "table" and type(mot.leave) == "function" and mot.leave ~= dc_mot_leave then
		dc_orig_mot_leave = mot.leave
		mot.leave = dc_mot_leave
		print("EMI-DC : journal du trajet en radeau (marais)")
	end
	if type(mot) == "table" and type(mot.enter) == "function" and mot.enter ~= dc_mot_enter then
		dc_orig_mot_enter = mot.enter
		mot.enter = dc_mot_enter
	end
end
dc_mot_patch()

-- ---- Inventaire : objets 3D gardes d'une ouverture a l'autre (fin de fichier) ----
-- A chaque ouverture, Inventory:set_up_actors cree un acteur par objet (Actor:create + costume, maillage, textures)
-- et Inventory:remove_from_screen les detruit tous a la fermeture : journaux 027-030, 100 a 300 ms par ouverture
-- (17 a 39 fichiers), 1,4 s la premiere fois dans un decor (124 fichiers lus sur le disque). set_up_actors reprend
-- deja un item.inv_actor existant (meme nom) sans rien recharger : a la fermeture, les acteurs sont caches (sortis de
-- l'overworld, ni dessines ni animes) et ranges dans dc_inv_kept, item.inv_actor remis a nil comme avant (les scripts
-- des objets le testent hors inventaire) ; a l'ouverture suivante ils sont rendus aux objets avant set_up_actors.
-- Gardes seulement s'il reste >= 1,5 Mo pour malloc (DcMemFree, patch invkeep), et pas les objets particuliers
-- (inv_free, inv_focus : scripts animes ; acteurs attaches). Liberes au changement de decor, avant une sauvegarde
-- (rien de plus dans la partie) et quand la RAM baisse.
DC_INV_KEEP_MIN_KB = 1536

function dc_inv_mem()
	if DcMemFree then return DcMemFree() end
	return nil
end

function dc_inv_keepable(item)
	if type(item) ~= "table" or type(item.inv_actor) ~= "table" or not item.inv_actor.hActor then return nil end
	if item.inv_free or item.inv_focus then return nil end
	local att = item.inv_actor.attached_actors
	if type(att) == "table" and next(att, nil) then return nil end
	return TRUE
end

function dc_inv_release(why)
	local k = dc_inv_kept
	dc_inv_kept = nil
	if type(k) ~= "table" then return end
	local n = 0
	local item, a = next(k, nil)
	while item do
		if type(a) == "table" and a.hActor then
			a:free()
			n = n + 1
		end
		item, a = next(k, item)
	end
	if n > 0 then
		local h, v = dc_inv_mem()
		print("EMI-DC : inventaire, " .. n .. " objets 3D gardes liberes (" .. why .. ") ; RAM libre " ..
			(h or "?") .. " Ko, VRAM libre " .. (v or "?") .. " Ko")
	end
end

-- fermeture : acteurs gardes (caches) si la memoire le permet, les autres detruits par la fonction d'origine
function dc_inv_remove(self, a, b)
	local inv = Inventory
	local h, v = dc_inv_mem()
	if not h or h < DC_INV_KEEP_MIN_KB or type(inv) ~= "table" or type(inv.ordered_inventory_table) ~= "table" then
		dc_inv_release("RAM libre " .. (h or "?") .. " Ko")
		return dc_orig_inv_remove(self, a, b)
	end
	local k = dc_inv_kept
	if type(k) ~= "table" then k = {} end
	local i, n = 1, 0
	while i <= (inv.num_items or 0) do
		local item = inv.ordered_inventory_table[i]
		if dc_inv_keepable(item) then
			local act = item.inv_actor
			act:rem_from_overworld()
			k[item] = act
			item.inv_actor = nil
			n = n + 1
		end
		i = i + 1
	end
	dc_inv_kept = k
	local r = dc_orig_inv_remove(self, a, b) -- detruit les objets non gardes
	if n ~= dc_inv_last_kept then
		dc_inv_last_kept = n
		print("EMI-DC : inventaire ferme, " .. n .. " objets 3D gardes caches ; RAM libre " .. h .. " Ko, VRAM libre " ..
			(v or "?") .. " Ko")
	end
	return r
end

-- ouverture : acteurs gardes rendus a leurs objets (set_up_actors les reprend) ; ceux des objets sortis de
-- l'inventaire depuis sont detruits
function dc_inv_setup(self, a, b)
	local k = dc_inv_kept
	dc_inv_kept = nil
	local inv = Inventory
	local n = 0
	if type(k) == "table" and type(inv) == "table" and type(inv.ordered_inventory_table) == "table" then
		local i = 1
		while i <= (inv.num_items or 0) do
			local item = inv.ordered_inventory_table[i]
			if type(item) == "table" then
				local act = k[item]
				if act then
					k[item] = nil
					if not item.inv_actor and type(act) == "table" and act.hActor then
						item.inv_actor = act
						n = n + 1
					else
						dc_inv_kept = {}
						dc_inv_kept[item] = act
						dc_inv_release("objet change")
					end
				end
			end
			i = i + 1
		end
		dc_inv_kept = k
		dc_inv_release("objets sortis de l'inventaire")
	end
	local h0, v0, t0 = dc_inv_mem()
	local r = dc_orig_inv_setup(self, a, b)
	local h1, v1, t1 = dc_inv_mem()
	if t0 and t1 then
		local dt = t1 - t0
		if dt < 0 then dt = dt + 16777216 end
		print("EMI-DC : inventaire ouvert en " .. dt .. " ms (" .. n .. " objets 3D repris, " ..
			((inv and inv.num_items) or "?") .. " objets) ; RAM libre " .. h1 .. " Ko")
	end
	return r
end

function dc_inv_switch(a, b, c, d, e)
	dc_inv_release("changement de decor")
	return dc_orig_inv_switch(a, b, c, d, e)
end

function dc_invkeep_patch()
	if not DcMemFree then return end
	if type(Inventory) == "table" then
		if type(Inventory.remove_from_screen) == "function" and Inventory.remove_from_screen ~= dc_inv_remove then
			dc_orig_inv_remove = Inventory.remove_from_screen
			Inventory.remove_from_screen = dc_inv_remove
		end
		if type(Inventory.set_up_actors) == "function" and Inventory.set_up_actors ~= dc_inv_setup then
			dc_orig_inv_setup = Inventory.set_up_actors
			Inventory.set_up_actors = dc_inv_setup
		end
	end
	if type(switch_to_set) == "function" and switch_to_set ~= dc_inv_switch then
		dc_orig_inv_switch = switch_to_set
		switch_to_set = dc_inv_switch
	end
end
dc_invkeep_patch()

-- ---- Canard de Pegnose (pph) : premier lancer par la fenetre ----
-- (en fin de fichier, voir plus haut : les parties designent les fonctions de ce script par leur rang)
-- Cause (05/12, logs 018/019, decor pph_closer decode et trajectoire projetee a l'ecran) : le lancer (pph.lua #257)
-- fait duck:setpos(3, 0.865, 1.6) puis single_start_script(duck.flyto, duck, 3.02, 2.1, 4.92, 3.5) : un vol par
-- setpos a chaque image. Dans ScummVM, Actor::setPos recolle au sol tout acteur qui suit les boites de marche
-- (follow_boxes). Le ramassage du canard (_props1.lua, pickUp) fait ignore_boxes : apres un ramassage dans la
-- cabane (2e lancer) il vole bien, passe dans la fenetre puis derriere le mur (couche 10). La 1re fois, il suivait
-- encore les boites (etat venu de la partie chargee ; Lucre : luc.lua lui fait follow_boxes) : chaque setpos du vol
-- le posait sur le plancher sous la fenetre (secteur sector45a, devant la couche 20 : bas du mur, seau), puis dans
-- la porte (doorway2). Aucun tri ne pouvait le cacher : c'est sa position qui etait fausse.
-- Correctif : au depart de ce vol, le canard ne suit plus les boites et reprend la position voulue par le script
-- (Object.setpos l'a notee dans obj_x/y/z), comme au 2e lancer. Le script refait lui-meme follow_boxes ensuite,
-- avant le vol dans la cabane. Le fil pph.walk_duck encore en marche (2e lancer) est arrete, ses walkto
-- relancaient la marche.
function dc_duck_sss(...)
	local f, a = arg[1], arg[2]
	if type(pph) == "table" and type(pph.duck) == "table" and a ~= nil and a == pph.duck.interest_actor
		and f ~= pph.walk_duck then
		if pph.walk_duck_thread and find_script(pph.walk_duck_thread) then
			stop_script(pph.walk_duck_thread)
			if type(a.stop_moving) == "function" then a:stop_moving() end
			print("EMI-DC : canard lance, marche du canard arretee")
		end
		local o = pph.duck
		if f == a.flyto and o.obj_x and o.obj_y and o.obj_z then
			local p = a:getpos()
			local d = 0
			if type(p) == "table" and p.y then d = p.y - o.obj_y end
			a:ignore_boxes()
			a:setpos(o.obj_x, o.obj_y, o.obj_z)
			if d < -0.3 or d > 0.3 then
				print("EMI-DC : canard lance, il suivait les boites (recolle au sol, ecart " .. d .. ") : remis en l'air")
			else
				print("EMI-DC : canard lance, deja libre des boites")
			end
		end
	end
	-- arguments transmis tels quels (sans nil ajoutes : le script lance les recevrait)
	return call(dc_orig_sss, arg)
end

function dc_duck_patch()
	if type(single_start_script) == "function" and single_start_script ~= dc_duck_sss then
		dc_orig_sss = single_start_script
		single_start_script = dc_duck_sss
	end
end
dc_duck_patch()

-- ---- Trace du chargement d'un decor (06/12, blocage en entrant dans la cuisine du Lua Bar) ----
-- (en fin de fichier : les parties designent les fonctions de ce script par leur rang)
-- Ligne Â« EMI-DC : changement de decor demande Â» au debut de chaque switch_to_set : avec un build EMI_TRACE=1,
-- dc_console.cpp ouvre alors sa fenetre de trace (journal recopie sur la carte SD a chaque ligne pendant 20 s).
-- Pose a l'interieur de dc_inv_switch (dc_orig_inv_switch), qui est deja l'enveloppe de switch_to_set : pas de
-- seconde enveloppe que dc_invkeep_patch envelopperait a son tour.
function dc_trace_switch(a, b, c, d, e)
	print("EMI-DC : changement de decor demande")
	return dc_trace_orig_switch(a, b, c, d, e)
end

function dc_trace_patch()
	if dc_orig_inv_switch and dc_orig_inv_switch ~= dc_trace_switch then
		dc_trace_orig_switch = dc_orig_inv_switch
		dc_orig_inv_switch = dc_trace_switch
	elseif not dc_orig_inv_switch and type(switch_to_set) == "function" and switch_to_set ~= dc_trace_switch
		and switch_to_set ~= dc_inv_switch then
		dc_trace_orig_switch = switch_to_set
		switch_to_set = dc_trace_switch
	end
end
dc_trace_patch()

-- ---- Aide du Monkey Kombat de la version PS2 (13/12, fin de fichier) ----
-- La PS2 montre, tant qu'on tient R2, un pentagramme des 5 postures : pour chacune, les 3 touches de la phrase qui
-- y mene depuis la posture actuelle (point d'interrogation tant qu'elle n'a pas ete utilisee une fois), et des
-- fleches "qui bat qui" pour chaque paire de postures deja vues face a face. Le script PC n'a rien de cela.
-- Ici : gachette droite tenue pendant un combat. Fonctions de la PS2 (monkey_kombat2.lua de LOCAL.M4B, draw_hints2,
-- learn_move) recopiees avec leurs positions ; images et costumes PS2 ranges dans monkey4-patch.m4b par build.sh
-- (tools/emi_mkhint.py, dc_mk_hint_assets = 1) ; touches PS2 (triangle, rond, croix, carre) redessinees en fleches
-- de la croix (meme ordre : haut, droite, bas, gauche). Ce qui est appris est garde dans glob (sauvegardes), sous
-- les noms de la PS2.
dc_mkh_stance_pos = { { 0.023, 0.739, 1.93 }, { 0.714, 0.223, 1.93 }, { 0.491, -0.64, 1.93 },
	{ -0.547, -0.608, 1.93 }, { -0.701, 0.25, 1.93 } }
dc_mkh_button_pos = { { -0.098, 0.807, 1.6 }, { 0.8222, 0.208, 1.6 }, { 0.61, -0.635, 1.6 },
	{ -0.874, -0.656, 1.6 }, { -1.058, 0.224, 1.6 } }
dc_mkh_arrows = {
	{ nil, { 0.375, 0.233, 55 }, { 0.272, -0.272, 20 }, { -0.283, -0.251, -20 }, { -0.36, 0.245, -55 } },
	{ { 0.127, 0.413, -125 }, nil, { 0.392, -0.315, -12 }, { -0.209, -0.313, -55 }, { -0.291, 0.168, -90 } },
	{ { 0.063, 0.33, 200 }, { 0.439, 0.0219, 170 }, nil, { -0.219, -0.414, -95 }, { -0.339, 0.0579, -125 } },
	{ { -0.0439, 0.331, 160 }, { 0.327, 0.0539, 125 }, { 0.189, -0.439, 87 }, nil, { -0.443, 0.0399, 192 } },
	{ { -0.108, 0.4212, 130 }, { 0.305, 0.164, 90 }, { 0.182, -0.325, 55 }, { -0.3719, -0.258, 15 }, nil } }
dc_mkh_wear = { "wear_triangle", "wear_circle", "wear_x", "wear_square" }
dc_mkh_stance_chores = { "dm", "gg", "cc", "bb", "aa" }
dc_mkh_arrow_count = 0

function dc_mkh_tables()
	if type(glob) ~= "table" then return nil end
	local i
	if type(glob.kombat_phrases) ~= "table" then
		if dc_mkh_had then print("EMI-DC : Monkey Kombat, aide : tables de ce qui est appris disparues, reprises du VMU") end
		glob.kombat_phrases = {}
		i = 1
		while i <= 5 do glob.kombat_phrases[i] = {} i = i + 1 end
	end
	if type(glob.kombat_relationships) ~= "table" then
		glob.kombat_relationships = {}
		i = 1
		while i <= 5 do glob.kombat_relationships[i] = {} i = i + 1 end
	end
	dc_mkh_vmu_merge()
	dc_mkh_had = TRUE
	return TRUE
end

-- 13/12 (soir) : ce qui est appris etait perdu d'un combat a l'autre et au redemarrage. Garde aussi dans les reglages
-- du VMU (efmi.cfg, ecrit 2 s apres un changement) : une ligne par posture, bits des postures connues
-- (dc_mkp1..5 : phrases, dc_mkr1..5 : paires vues face a face). Fusionne a chaque usage (jamais retire).
dc_mkh_pow = { 1, 2, 4, 8, 16 }

function dc_mkh_vmu_row(name, row)
	if type(GetResidualVMPreference) ~= "function" then return end
	local v = GetResidualVMPreference(name)
	if type(v) ~= "number" then return end
	v = v + 0.25
	local k = 5
	while k >= 1 do
		if v >= dc_mkh_pow[k] then
			v = v - dc_mkh_pow[k]
			row[k] = TRUE
		end
		k = k - 1
	end
end

function dc_mkh_vmu_merge()
	local i = 1
	while i <= 5 do
		if type(glob.kombat_phrases[i]) ~= "table" then glob.kombat_phrases[i] = {} end
		if type(glob.kombat_relationships[i]) ~= "table" then glob.kombat_relationships[i] = {} end
		dc_mkh_vmu_row("dc_mkp" .. tostring(i), glob.kombat_phrases[i])
		dc_mkh_vmu_row("dc_mkr" .. tostring(i), glob.kombat_relationships[i])
		i = i + 1
	end
end

function dc_mkh_vmu_put(name, row)
	if type(SetResidualVMPreference) ~= "function" then return end
	local v = 0
	local k = 1
	while k <= 5 do
		if row[k] then v = v + dc_mkh_pow[k] end
		k = k + 1
	end
	SetResidualVMPreference(name, v)
end

function dc_mkh_stance(s)
	if type(s) == "number" and s >= 1 and s <= 5 then return s end
	return nil
end

function dc_mkh_learned_task(t)
	sleep_for(1500)
	KillTextObject(t)
end

-- learn_move de la PS2 : phrase de a vers b apprise (et de b vers a), message 1,5 s
function dc_mkh_learn(a, b)
	if not dc_mkh_tables() then return end
	glob.kombat_phrases[a][b] = TRUE
	glob.kombat_phrases[b][a] = TRUE
	dc_mkh_vmu_put("dc_mkp" .. tostring(a), glob.kombat_phrases[a])
	dc_mkh_vmu_put("dc_mkp" .. tostring(b), glob.kombat_phrases[b])
	print("EMI-DC : Monkey Kombat, phrase apprise : posture " .. tostring(a) .. " -> " .. tostring(b) .. " (gardee sur le VMU)")
	local f = verb_font
	if type(mk) == "table" and mk.font2 then f = mk.font2 end
	local t = MakeTextObject("Nouveau mouvement appris !", { x = 0, y = 0.2, center = TRUE, font = f, fgcolor = Green })
	if t then start_script(dc_mkh_learned_task, t) end
end

function dc_mkh_check_move(self, a, b, c)
	local before = dc_mkh_stance(mk.current_guybrush_stance)
	local r = dc_mkh_orig_check_move(self, a, b, c)
	local after = dc_mkh_stance(mk.current_guybrush_stance)
	-- 13/12 : le reste dans une tache a part (une erreur ici arretait la tache du combat : jeu fige)
	if before and after and before ~= after then start_script(dc_mkh_learn_task, before, after) end
	return r
end

function dc_mkh_do_kombat(self, a, b, c)
	local g = dc_mkh_stance(mk.current_guybrush_stance)
	local m = dc_mkh_stance(mk.current_monkey_stance)
	if g and m and g ~= m then start_script(dc_mkh_rel_task, g, m) end
	return dc_mkh_orig_do_kombat(self, a, b, c)
end

function dc_mkh_make_actors()
	if dc_mkh_pent then return TRUE end
	dc_mkh_pent = Actor:create(nil, nil, nil, "pent")
	if not dc_mkh_pent then return nil end
	dc_mkh_pent:set_wear_chore("fx/monkey_kombat/mk_pentagram.cos")
	dc_mkh_stance_act = {}
	dc_mkh_button_act = {}
	dc_mkh_arrow_act = {}
	local i = 1
	local j
	while i <= 5 do
		dc_mkh_stance_act[i] = Actor:create(nil, nil, nil, "stance" .. tostring(i))
		dc_mkh_button_act[i] = {}
		j = 1
		while j <= 3 do
			dc_mkh_button_act[i][j] = Actor:create(nil, nil, nil, "button" .. tostring(i) .. tostring(j))
			j = j + 1
		end
		i = i + 1
	end
	i = 1
	while i <= 10 do
		dc_mkh_arrow_act[i] = Actor:create(nil, nil, nil, "arrow" .. tostring(i))
		i = i + 1
	end
	return TRUE
end

-- draw_hints2 de la PS2 (avec les fleches)
-- 13/12 (combat contre le roi singe : postures de droite absentes) : sans ordre de tri, les acteurs de l'aide sont
-- dessines selon leur profondeur vue par la camera du decor (EMIEngine::compareActor), qui n'a pas de sens pour
-- l'avant-plan : avec la camera de ce combat, le pentagramme passait apres les postures et les cachait. Ordre fixe
-- (le plus grand d'abord) : pentagramme, postures, touches, fleches.
function dc_mkh_order()
	if type(SetActorSortOrder) ~= "function" then return end
	SetActorSortOrder(dc_mkh_pent.hActor, 64)
	local i = 1
	local j
	while i <= 5 do
		SetActorSortOrder(dc_mkh_stance_act[i].hActor, 63)
		j = 1
		while j <= 3 do
			SetActorSortOrder(dc_mkh_button_act[i][j].hActor, 62)
			j = j + 1
		end
		i = i + 1
	end
	i = 1
	while i <= 10 do
		if dc_mkh_arrow_act[i] then SetActorSortOrder(dc_mkh_arrow_act[i].hActor, 61) end
		i = i + 1
	end
end

function dc_mkh_draw()
	if not dc_mkh_tables() or not dc_mkh_make_actors() then return end
	local cur = dc_mkh_stance(mk.current_guybrush_stance)
	dc_mkh_order()
	dc_mkh_pent:put_in_overworld()
	dc_mkh_pent:setpos(0, 0.05, 2.1)
	local i = 1
	local j, p, a
	while i <= 5 do
		a = dc_mkh_stance_act[i]
		a:set_wear_chore("fx/monkey_kombat/mk_stances.cos")
		a:put_in_overworld()
		if type(glob.monkey_kombat_move_table) == "table" and dc_mkh_stance_chores[glob.monkey_kombat_move_table[i]] then
			a:set_rest_chore(dc_mkh_stance_chores[glob.monkey_kombat_move_table[i]])
		elseif not dc_mkh_drawlog then
			print("EMI-DC : Monkey Kombat, aide : posture " .. tostring(i) .. " sans image (table des postures : " ..
				tostring(type(glob.monkey_kombat_move_table) == "table" and glob.monkey_kombat_move_table[i]) .. ")")
		end
		p = dc_mkh_stance_pos[i]
		a:setpos(p[1], p[2], p[3])
		i = i + 1
	end
	dc_mkh_drawlog = TRUE
	local rnd = rndint(1, 4)
	i = 1
	while i <= 5 do
		local phrase = nil
		if cur and type(glob.mk_phrase_table) == "table" and type(glob.mk_phrase_table[cur]) == "table" then
			phrase = glob.mk_phrase_table[cur][i]
		end
		p = dc_mkh_button_pos[i]
		local x = p[1]
		j = 1
		while j <= 3 do
			a = dc_mkh_button_act[i][j]
			a:put_in_overworld()
			a:setpos(x, p[2], p[3])
			x = x + 0.12
			if i ~= cur and cur and glob.kombat_phrases[cur][i] and type(phrase) == "table" and dc_mkh_wear[phrase[j]] then
				a:set_wear_chore(dc_mkh_wear[phrase[j]], "fx/ps2buttons.cos")
			elseif i == cur then
				a:set_wear_chore(dc_mkh_wear[rnd], "fx/ps2buttons.cos")
			else
				a:set_wear_chore("wear_question", "fx/ps2buttons.cos")
			end
			j = j + 1
		end
		j = i + 1
		while j <= 5 do
			if glob.kombat_relationships[i][j] and dc_mkh_arrow_count < 10 then
				local from, to = j, i
				local beat = nil
				if type(mk.what_do_i_beat) == "table" then beat = mk.what_do_i_beat[i] end
				if type(beat) == "table" and (beat[1] == j or beat[2] == j) then from = i to = j end
				local q = dc_mkh_arrows[from][to]
				if q then
					dc_mkh_arrow_count = dc_mkh_arrow_count + 1
					a = dc_mkh_arrow_act[dc_mkh_arrow_count]
					a:set_wear_chore("fx/monkey_kombat/mk_arrow.cos")
					a:put_in_overworld()
					a:setpos(q[1], q[2], 1.12)
					a:setrot(0, q[3], 0)
				end
			end
			j = j + 1
		end
		i = i + 1
	end
end

-- erase_hints2 de la PS2
function dc_mkh_erase()
	if not dc_mkh_pent then return end
	dc_mkh_pent:rem_from_overworld()
	local i = 1
	local j
	while i <= 5 do
		dc_mkh_stance_act[i]:rem_from_overworld()
		j = 1
		while j <= 3 do dc_mkh_button_act[i][j]:rem_from_overworld() j = j + 1 end
		i = i + 1
	end
	i = 1
	while i <= dc_mkh_arrow_count do dc_mkh_arrow_act[i]:rem_from_overworld() i = i + 1 end
	dc_mkh_arrow_count = 0
end

-- free_hint_actors de la PS2 (fin du combat)
function dc_mkh_free()
	dc_mkh_held = nil
	if not dc_mkh_pent then return end
	dc_mkh_erase()
	dc_mkh_pent:free()
	local i = 1
	local j
	while i <= 5 do
		dc_mkh_stance_act[i]:free()
		j = 1
		while j <= 3 do dc_mkh_button_act[i][j]:free() j = j + 1 end
		i = i + 1
	end
	i = 1
	while i <= 10 do dc_mkh_arrow_act[i]:free() i = i + 1 end
	dc_mkh_pent = nil
	dc_mkh_stance_act = nil
	dc_mkh_button_act = nil
	dc_mkh_arrow_act = nil
end

-- show_hints de la PS2 : affiche tant que la touche est tenue et que le combat attend une phrase
function dc_mkh_task()
	dc_mkh_arrow_count = 0
	dc_mkh_draw()
	while dc_mkh_held and not mk.no_input do break_here() end
	dc_mkh_erase()
	dc_mkh_thread = nil
end

function dc_mkh_button(key, pressed, value)
	local run = nil
	if SHIFTKEY and key == SHIFTKEY then run = TRUE end
	if type(control_map) == "table" and type(control_map.RUN) == "table" and control_map.RUN[key] then run = TRUE end
	if run and dc_mk_hint_assets and type(mk) == "table" then
		if pressed then
			dc_mkh_held = TRUE
			if not dc_mkh_thread and not mk.no_input then
				if not dc_mkh_said then
					dc_mkh_said = TRUE
					print("EMI-DC : Monkey Kombat, aide de la PS2 (gachette droite tenue)")
				end
				dc_mkh_thread = start_script(dc_mkh_task)
			end
		else
			dc_mkh_held = nil
		end
	end
	return dc_mkh_orig_button(key, pressed, value)
end

function dc_mkh_quit(self, a, b, c)
	dc_mkh_end()
	return dc_mkh_orig_quit(self, a, b, c)
end

function dc_mkh_freefn(self, a, b, c)
	dc_mkh_end()
	return dc_mkh_orig_free(self, a, b, c)
end

function dc_mkh_patch()
	if type(mk) ~= "table" then return end
	if type(mk.kombat_buttonHandler) == "function" and mk.kombat_buttonHandler ~= dc_mkh_button then
		dc_mkh_orig_button = mk.kombat_buttonHandler
		mk.kombat_buttonHandler = dc_mkh_button
	end
	if type(mk.check_guybrush_move) == "function" and mk.check_guybrush_move ~= dc_mkh_check_move then
		dc_mkh_orig_check_move = mk.check_guybrush_move
		mk.check_guybrush_move = dc_mkh_check_move
	end
	if type(mk.do_kombat) == "function" and mk.do_kombat ~= dc_mkh_do_kombat then
		dc_mkh_orig_do_kombat = mk.do_kombat
		mk.do_kombat = dc_mkh_do_kombat
	end
	if type(mk.quit) == "function" and mk.quit ~= dc_mkh_quit then
		dc_mkh_orig_quit = mk.quit
		mk.quit = dc_mkh_quit
	end
	if type(mk.free) == "function" and mk.free ~= dc_mkh_freefn then
		dc_mkh_orig_free = mk.free
		mk.free = dc_mkh_freefn
	end
	if dc_mkr_patch then dc_mkr_patch() end
end

function dc_mkh_dofile(f)
	local r = dc_mkh_orig_dofile(f)
	dc_mkh_patch()
	return r
end

if dc_mkh_orig_dofile == nil then
	dc_mkh_orig_dofile = dofile
	dofile = dc_mkh_dofile
end
dc_mkh_patch()

-- 13/12 : les images de l'aide sont toujours rangees par build.sh avec les ecrans PS2 ; plus de dc_mkhint.lua separe
-- (son dofile changeait residualvm-prefs.lua : parties existantes refusees au chargement).
dc_mk_hint_assets = 1

-- 13/12 (jeu fige a la fin d'un combat gagne, Flycast) : les enveloppes de mk.quit / mk.free liberaient les acteurs
-- de l'aide dans la tache du jeu (stop_script de la tache d'affichage, Actor:free) ; une erreur ou un arret a cet
-- endroit coupait la fin du combat (gestionnaire de touches jamais rendu). Desormais les enveloppes ne font que
-- lancer des taches a part : apprentissage, paires vues, et liberation des acteurs une fois l'affichage termine.
function dc_mkh_learn_task(a, b)
	if dc_mkh_tables() and not glob.kombat_phrases[a][b] then dc_mkh_learn(a, b) end
end

function dc_mkh_rel_task(g, m)
	if dc_mkh_tables() then
		glob.kombat_relationships[m][g] = TRUE
		glob.kombat_relationships[g][m] = TRUE
		dc_mkh_vmu_put("dc_mkr" .. tostring(m), glob.kombat_relationships[m])
		dc_mkh_vmu_put("dc_mkr" .. tostring(g), glob.kombat_relationships[g])
	end
end

function dc_mkh_free_task()
	local n = 0
	while dc_mkh_thread and n < 120 do break_here() n = n + 1 end
	dc_mkh_thread = nil
	-- 13/12 (toujours fige apres un combat gagne, aide utilisee) : plus d'Actor:free (UnloadActor) des 31 acteurs de
	-- l'aide ; ils sont seulement retires de l'ecran et resservent au combat suivant (crees une fois par partie).
	dc_mkh_erase()
	dc_mkh_ending = nil
end

function dc_mkh_end()
	dc_mkh_held = nil
	dc_mkh_drawlog = nil
	if not dc_mkh_ending then
		dc_mkh_ending = TRUE
		start_script(dc_mkh_free_task)
	end
end

-- ---- Singe absent au debut d'un combat (13/12, journal : jeu fige, "Monkey Island Monkey" hors de tout decor) ----
-- Bogue du jeu aussi vu sous ScummVM sur PC (ticket 11811 "Monkey doesn't join monkey combat", intermittent).
-- A la fin d'un combat, mk.run_away_monkey fait courir le singe vers une porte, attend qu'il arrive, puis le retire
-- du decor (put_in_set(nil)). mk.free fait aussi UnFirstTime("monkey_kombat2.lua") : au combat suivant le script est
-- relu, mk.run_away_monkey est une AUTRE fonction, et stop_script(mk.run_away_monkey) (monkey_run_reset_it) n'arrete
-- plus l'ancienne tache, qui finit par retirer le singe du decor en plein combat : le combat attend une animation du
-- singe qui ne joue plus (hors decor), et le jeu reste fige.
-- Correctif : run_away_monkey passe par une enveloppe de ce fichier (meme fonction d'un combat a l'autre) ; au debut
-- d'un combat, toute tache encore dans cette enveloppe est arretee, et le singe est remis dans le decor courant s'il
-- n'y est plus.
function dc_mkr_runaway(self, a, b, c)
	return dc_mkr_orig_runaway(self, a, b, c)
end

function dc_mkr_start_fight(self, monkey, a, b, c, d, e)
	if find_script(dc_mkr_runaway) then
		stop_script(dc_mkr_runaway)
		print("EMI-DC : Monkey Kombat, fuite du singe du combat precedent arretee")
	end
	local m = monkey
	if type(m) ~= "table" and type(mk) == "table" then m = mk.monkey end
	-- Actor.in_set : le decor ou l'acteur a ete pose (champ, comme timmy.in_set dans start_fight), nil hors decor
	if type(m) == "table" and type(m.put_in_set) == "function" and type(system) == "table" and system.currentSet
		and m.in_set ~= system.currentSet then
		m:put_in_set(system.currentSet)
		print("EMI-DC : Monkey Kombat, singe remis dans le decor (il en avait ete retire)")
	end
	return dc_mkr_orig_start_fight(self, monkey, a, b, c, d, e)
end

function dc_mkr_patch()
	if type(mk) ~= "table" then return end
	if type(mk.run_away_monkey) == "function" and mk.run_away_monkey ~= dc_mkr_runaway then
		dc_mkr_orig_runaway = mk.run_away_monkey
		mk.run_away_monkey = dc_mkr_runaway
	end
	if type(mk.start_fight) == "function" and mk.start_fight ~= dc_mkr_start_fight then
		dc_mkr_orig_start_fight = mk.start_fight
		mk.start_fight = dc_mkr_start_fight
	end
end
dc_mkr_patch()

-- ---- 20/12 : menus ajoutes par le portage dans la langue du jeu ----
-- Les textes du portage (menu des parties, aide de la manette, avertissements du VMU, options...) sont ecrits en
-- francais plus haut. DcLanguage (moteur, patch dclang) donne la langue des donnees ("fr", "en", "de", "it", "es",
-- "br", "ru", "pl"). Hors francais : traduction au moment de creer ou changer un texte (MakeTextObject par
-- dc_orig_make_text, que l'enveloppe de la sauvegarde appelle aussi ; ChangeTextObject), sans toucher aux fonctions
-- existantes. Noms de lieux des parties : DC_PLACES passe dans la langue (nouvelles parties) et les noms francais
-- des parties deja faites sont traduits a l'affichage. Langue sans table : anglais.
DC_TR_EN = {
	["{Croix} pour choisir, {A} pour valider"] = "{Croix} to choose, {A} to confirm",
	["{Croix} gauche et droite pour changer une option"] = "{Croix} left and right to change an option",
	["Manette Dreamcast"] = "Dreamcast controller",
	["Inventaire"] = "Inventory",
	["Dialogues et cinématiques"] = "Dialogues and cutscenes",
	["{Croix} droite : page suivante"] = "{Croix} right: next page",
	["{A} : retour au menu principal"] = "{A}: back to main menu",
	["Stick ou croix"] = "Stick or D-pad",
	["Se déplacer"] = "Move",
	["Utiliser / Parler"] = "Use / Talk",
	["Prendre / Ranger"] = "Pick up / Put away",
	["Examiner"] = "Examine",
	["Gâchette droite {R}"] = "Right trigger {R}",
	["Courir"] = "Run",
	["Gâchette gauche {L}"] = "Left trigger {L}",
	["Objet suivant"] = "Next item",
	["Sortie rapide"] = "Quick exit",
	["Ouvrir l'inventaire"] = "Open the inventory",
	["Croix gauche / droite"] = "D-pad left / right",
	["Faire tourner l'inventaire"] = "Rotate the inventory",
	["Examiner l'objet"] = "Examine the item",
	["Prendre l'objet"] = "Take the item",
	["Combiner avec un autre objet"] = "Combine with another item",
	["Croix haut / bas"] = "D-pad up / down",
	["Choisir une réplique"] = "Choose a line",
	["Dire la réplique"] = "Say the line",
	["Passer une ligne de dialogue"] = "Skip a line of dialogue",
	["Passer la cinématique"] = "Skip the cutscene",
	["Partie NON sauvegardée : carte mémoire pleine"] = "Game NOT saved: memory card full",
	["Aucune carte mémoire détectée : la partie ne pourra pas être sauvegardée."] = "No memory card detected: the game cannot be saved.",
	["Branchez un VMU sur la manette avant de sauvegarder."] = "Plug a VMU into the controller before saving.",
	["Libérez de la place (menu de la console) pour pouvoir sauvegarder."] = "Free some space (console menu) to be able to save.",
	["Seul le remplacement d'une partie existante sera possible."] = "You will only be able to overwrite an existing game.",
	["Appuyez sur {Start}"] = "Press {Start}",
	["Partie illisible"] = "Unreadable game",
	["Nouvelle partie"] = "New game",
	["Emplacement libre"] = "Empty slot",
	["Vide"] = "Empty",
	["Choisissez une partie à charger"] = "Choose a game to load",
	["Choisissez une partie, ou un emplacement vide pour commencer"] = "Choose a game, or an empty slot to start",
	["Choisissez l'emplacement de la sauvegarde"] = "Choose where to save",
	["Choisissez la partie à effacer"] = "Choose the game to erase",
	["Remplacer cette partie ?     {A} : oui     {B} : non"] = "Overwrite this game?     {A}: yes     {B}: no",
	["Effacer cette partie ?     {A} : oui     {B} : non"] = "Erase this game?     {A}: yes     {B}: no",
	["{A} : valider     {B} : retour"] = "{A}: confirm     {B}: back",
	["Impossible de charger cette partie (faite avec une autre version ?)"] = "Cannot load this game (made with another version?)",
	["Jauges de performance"] = "Performance gauges",
	["Jauges de performance affichées"] = "Performance gauges shown",
	["Jauges de performance masquées"] = "Performance gauges hidden",
	["Mode Dreamcast"] = "Dreamcast mode",
	["Mode Dreamcast sélectionné"] = "Dreamcast mode selected",
	["Nouveau mouvement appris !"] = "New move learned!",
	dc_vmu1 = "Memory card almost full: ", dc_vmu2 = " free blocks, about 100 needed.", dc_game = "Game "
}
DC_TR_DE = {
	["{Croix} pour choisir, {A} pour valider"] = "{Croix} zum Auswählen, {A} zum Bestätigen",
	["{Croix} gauche et droite pour changer une option"] = "{Croix} links und rechts, um eine Option zu ändern",
	["Manette Dreamcast"] = "Dreamcast-Controller",
	["Inventaire"] = "Inventar",
	["Dialogues et cinématiques"] = "Dialoge und Zwischensequenzen",
	["{Croix} droite : page suivante"] = "{Croix} rechts: nächste Seite",
	["{A} : retour au menu principal"] = "{A}: zurück zum Hauptmenü",
	["Stick ou croix"] = "Stick oder Steuerkreuz",
	["Se déplacer"] = "Bewegen",
	["Utiliser / Parler"] = "Benutzen / Reden",
	["Prendre / Ranger"] = "Nehmen / Wegstecken",
	["Examiner"] = "Untersuchen",
	["Gâchette droite {R}"] = "Rechte Schultertaste {R}",
	["Courir"] = "Rennen",
	["Gâchette gauche {L}"] = "Linke Schultertaste {L}",
	["Objet suivant"] = "Nächster Gegenstand",
	["Sortie rapide"] = "Schnell verlassen",
	["Menu"] = "Menü",
	["Ouvrir l'inventaire"] = "Inventar öffnen",
	["Croix gauche / droite"] = "Steuerkreuz links / rechts",
	["Faire tourner l'inventaire"] = "Inventar drehen",
	["Examiner l'objet"] = "Gegenstand untersuchen",
	["Prendre l'objet"] = "Gegenstand nehmen",
	["Combiner avec un autre objet"] = "Mit einem anderen Gegenstand kombinieren",
	["Croix haut / bas"] = "Steuerkreuz hoch / runter",
	["Choisir une réplique"] = "Antwort wählen",
	["Dire la réplique"] = "Antwort sagen",
	["Passer une ligne de dialogue"] = "Dialogzeile überspringen",
	["Passer la cinématique"] = "Zwischensequenz überspringen",
	["Partie NON sauvegardée : carte mémoire pleine"] = "Spiel NICHT gespeichert: Speicherkarte voll",
	["Aucune carte mémoire détectée : la partie ne pourra pas être sauvegardée."] = "Keine Speicherkarte gefunden: Das Spiel kann nicht gespeichert werden.",
	["Branchez un VMU sur la manette avant de sauvegarder."] = "Stecke vor dem Speichern eine VMU in den Controller.",
	["Libérez de la place (menu de la console) pour pouvoir sauvegarder."] = "Schaffe Platz (Konsolenmenü), um speichern zu können.",
	["Seul le remplacement d'une partie existante sera possible."] = "Nur das Überschreiben eines vorhandenen Spielstands ist möglich.",
	["Appuyez sur {Start}"] = "Drücke {Start}",
	["Partie illisible"] = "Unlesbarer Spielstand",
	["Nouvelle partie"] = "Neues Spiel",
	["Emplacement libre"] = "Freier Platz",
	["Vide"] = "Leer",
	["Choisissez une partie à charger"] = "Wähle einen Spielstand zum Laden",
	["Choisissez une partie, ou un emplacement vide pour commencer"] = "Wähle einen Spielstand oder einen freien Platz zum Starten",
	["Choisissez l'emplacement de la sauvegarde"] = "Wähle den Speicherplatz",
	["Choisissez la partie à effacer"] = "Wähle den zu löschenden Spielstand",
	["Remplacer cette partie ?     {A} : oui     {B} : non"] = "Diesen Spielstand überschreiben?     {A}: ja     {B}: nein",
	["Effacer cette partie ?     {A} : oui     {B} : non"] = "Diesen Spielstand löschen?     {A}: ja     {B}: nein",
	["{A} : valider     {B} : retour"] = "{A}: bestätigen     {B}: zurück",
	["Impossible de charger cette partie (faite avec une autre version ?)"] = "Spielstand nicht ladbar (mit einer anderen Version erstellt?)",
	["Jauges de performance"] = "Leistungsanzeigen",
	["Jauges de performance affichées"] = "Leistungsanzeigen eingeblendet",
	["Jauges de performance masquées"] = "Leistungsanzeigen ausgeblendet",
	["Mode Dreamcast"] = "Dreamcast-Modus",
	["Mode Dreamcast sélectionné"] = "Dreamcast-Modus ausgewählt",
	["Nouveau mouvement appris !"] = "Neue Bewegung gelernt!",
	dc_vmu1 = "Speicherkarte fast voll: ", dc_vmu2 = " freie Blöcke, etwa 100 nötig.", dc_game = "Spiel "
}
DC_TR_IT = {
	["{Croix} pour choisir, {A} pour valider"] = "{Croix} per scegliere, {A} per confermare",
	["{Croix} gauche et droite pour changer une option"] = "{Croix} sinistra e destra per cambiare un'opzione",
	["Manette Dreamcast"] = "Controller Dreamcast",
	["Inventaire"] = "Inventario",
	["Dialogues et cinématiques"] = "Dialoghi e filmati",
	["{Croix} droite : page suivante"] = "{Croix} destra: pagina successiva",
	["{A} : retour au menu principal"] = "{A}: torna al menu principale",
	["Stick ou croix"] = "Levetta o croce direzionale",
	["Se déplacer"] = "Muoversi",
	["Utiliser / Parler"] = "Usa / Parla",
	["Prendre / Ranger"] = "Prendi / Riponi",
	["Examiner"] = "Esamina",
	["Gâchette droite {R}"] = "Grilletto destro {R}",
	["Courir"] = "Corri",
	["Gâchette gauche {L}"] = "Grilletto sinistro {L}",
	["Objet suivant"] = "Oggetto successivo",
	["Sortie rapide"] = "Uscita rapida",
	["Ouvrir l'inventaire"] = "Apri l'inventario",
	["Croix gauche / droite"] = "Croce sinistra / destra",
	["Faire tourner l'inventaire"] = "Ruota l'inventario",
	["Examiner l'objet"] = "Esamina l'oggetto",
	["Prendre l'objet"] = "Prendi l'oggetto",
	["Combiner avec un autre objet"] = "Combina con un altro oggetto",
	["Croix haut / bas"] = "Croce su / giù",
	["Choisir une réplique"] = "Scegli una battuta",
	["Dire la réplique"] = "Di' la battuta",
	["Passer une ligne de dialogue"] = "Salta una battuta",
	["Passer la cinématique"] = "Salta il filmato",
	["Partie NON sauvegardée : carte mémoire pleine"] = "Partita NON salvata: memory card piena",
	["Aucune carte mémoire détectée : la partie ne pourra pas être sauvegardée."] = "Nessuna memory card rilevata: non sarà possibile salvare.",
	["Branchez un VMU sur la manette avant de sauvegarder."] = "Inserisci una VMU nel controller prima di salvare.",
	["Libérez de la place (menu de la console) pour pouvoir sauvegarder."] = "Libera spazio (menu della console) per poter salvare.",
	["Seul le remplacement d'une partie existante sera possible."] = "Sarà possibile solo sovrascrivere una partita esistente.",
	["Appuyez sur {Start}"] = "Premi {Start}",
	["Partie illisible"] = "Partita illeggibile",
	["Nouvelle partie"] = "Nuova partita",
	["Emplacement libre"] = "Spazio libero",
	["Vide"] = "Vuoto",
	["Choisissez une partie à charger"] = "Scegli una partita da caricare",
	["Choisissez une partie, ou un emplacement vide pour commencer"] = "Scegli una partita, o uno spazio vuoto per iniziare",
	["Choisissez l'emplacement de la sauvegarde"] = "Scegli dove salvare",
	["Choisissez la partie à effacer"] = "Scegli la partita da cancellare",
	["Remplacer cette partie ?     {A} : oui     {B} : non"] = "Sovrascrivere questa partita?     {A}: sì     {B}: no",
	["Effacer cette partie ?     {A} : oui     {B} : non"] = "Cancellare questa partita?     {A}: sì     {B}: no",
	["{A} : valider     {B} : retour"] = "{A}: conferma     {B}: indietro",
	["Impossible de charger cette partie (faite avec une autre version ?)"] = "Impossibile caricare la partita (creata con un'altra versione?)",
	["Jauges de performance"] = "Indicatori di prestazioni",
	["Jauges de performance affichées"] = "Indicatori di prestazioni visibili",
	["Jauges de performance masquées"] = "Indicatori di prestazioni nascosti",
	["Mode Dreamcast"] = "Modalità Dreamcast",
	["Mode Dreamcast sélectionné"] = "Modalità Dreamcast selezionata",
	["Nouveau mouvement appris !"] = "Nuova mossa imparata!",
	dc_vmu1 = "Memory card quasi piena: ", dc_vmu2 = " blocchi liberi, ne servono circa 100.", dc_game = "Partita "
}
DC_TR_ES = {
	["{Croix} pour choisir, {A} pour valider"] = "{Croix} para elegir, {A} para confirmar",
	["{Croix} gauche et droite pour changer une option"] = "{Croix} izquierda y derecha para cambiar una opción",
	["Manette Dreamcast"] = "Mando de Dreamcast",
	["Inventaire"] = "Inventario",
	["Dialogues et cinématiques"] = "Diálogos y escenas",
	["{Croix} droite : page suivante"] = "{Croix} derecha: página siguiente",
	["{A} : retour au menu principal"] = "{A}: volver al menú principal",
	["Stick ou croix"] = "Stick o cruceta",
	["Se déplacer"] = "Moverse",
	["Utiliser / Parler"] = "Usar / Hablar",
	["Prendre / Ranger"] = "Coger / Guardar",
	["Examiner"] = "Examinar",
	["Gâchette droite {R}"] = "Gatillo derecho {R}",
	["Courir"] = "Correr",
	["Gâchette gauche {L}"] = "Gatillo izquierdo {L}",
	["Objet suivant"] = "Objeto siguiente",
	["Sortie rapide"] = "Salida rápida",
	["Menu"] = "Menú",
	["Ouvrir l'inventaire"] = "Abrir el inventario",
	["Croix gauche / droite"] = "Cruceta izquierda / derecha",
	["Faire tourner l'inventaire"] = "Girar el inventario",
	["Examiner l'objet"] = "Examinar el objeto",
	["Prendre l'objet"] = "Coger el objeto",
	["Combiner avec un autre objet"] = "Combinar con otro objeto",
	["Croix haut / bas"] = "Cruceta arriba / abajo",
	["Choisir une réplique"] = "Elegir una frase",
	["Dire la réplique"] = "Decir la frase",
	["Passer une ligne de dialogue"] = "Saltar una línea de diálogo",
	["Passer la cinématique"] = "Saltar la escena",
	["Partie NON sauvegardée : carte mémoire pleine"] = "Partida NO guardada: tarjeta de memoria llena",
	["Aucune carte mémoire détectée : la partie ne pourra pas être sauvegardée."] = "No hay tarjeta de memoria: no se podrá guardar la partida.",
	["Branchez un VMU sur la manette avant de sauvegarder."] = "Conecta una VMU al mando antes de guardar.",
	["Libérez de la place (menu de la console) pour pouvoir sauvegarder."] = "Libera espacio (menú de la consola) para poder guardar.",
	["Seul le remplacement d'une partie existante sera possible."] = "Solo se podrá sobrescribir una partida existente.",
	["Appuyez sur {Start}"] = "Pulsa {Start}",
	["Partie illisible"] = "Partida ilegible",
	["Nouvelle partie"] = "Nueva partida",
	["Emplacement libre"] = "Espacio libre",
	["Vide"] = "Vacío",
	["Choisissez une partie à charger"] = "Elige una partida para cargar",
	["Choisissez une partie, ou un emplacement vide pour commencer"] = "Elige una partida, o un espacio vacío para empezar",
	["Choisissez l'emplacement de la sauvegarde"] = "Elige dónde guardar",
	["Choisissez la partie à effacer"] = "Elige la partida que borrar",
	["Remplacer cette partie ?     {A} : oui     {B} : non"] = "¿Sobrescribir esta partida?     {A}: sí     {B}: no",
	["Effacer cette partie ?     {A} : oui     {B} : non"] = "¿Borrar esta partida?     {A}: sí     {B}: no",
	["{A} : valider     {B} : retour"] = "{A}: confirmar     {B}: volver",
	["Impossible de charger cette partie (faite avec une autre version ?)"] = "No se puede cargar la partida (¿hecha con otra versión?)",
	["Jauges de performance"] = "Indicadores de rendimiento",
	["Jauges de performance affichées"] = "Indicadores de rendimiento visibles",
	["Jauges de performance masquées"] = "Indicadores de rendimiento ocultos",
	["Mode Dreamcast"] = "Modo Dreamcast",
	["Mode Dreamcast sélectionné"] = "Modo Dreamcast seleccionado",
	["Nouveau mouvement appris !"] = "¡Nuevo movimiento aprendido!",
	dc_vmu1 = "Tarjeta de memoria casi llena: ", dc_vmu2 = " bloques libres, se necesitan unos 100.", dc_game = "Partida "
}
-- noms des lieux (anglais pour toutes les langues autres que le francais : noms propres du jeu, surtout)
DC_PLACES_EN = {
	tri = "Tri-Island Area", wed = "Newlyweds' Ship", gmi = "Governor's Mansion",
	gme = "Governor's Mansion", voo = "Voodoo Shop", scu = "SCUMM Bar", mdo = "Mêlée Docks",
	shi = "Shipyard", mhe = "Meathook's House", mhi = "Meathook's House", mem = "Mêlée Map",
	mel = "Mêlée Town", lua = "Lua Bar", kit = "Kitchen", law = "Law Office", vau = "Bank Vault",
	ban = "Bank", bas = "Bait Shop", hos = "Stick Hut", hoj = "Hall of Justice", lag = "Lagoon",
	ulg = "Lagoon Floor", mot = "Mists o' Time", uch = "Undersea Cave", unc = "Underground Cave",
	pph = "Pegnose Pete's Hideout", ["for"] = "Forest", lum = "Lucre Map", oze = "Ozzie's House",
	ozi = "Ozzie's House", pop = "Prosthetics Shop", luc = "Lucre Town", mig = "Micro-Grog Brewery",
	cgs = "Casaba's Ship", cpt = "Knuttin Atoll", kab = "Knuttin Atoll", pta = "Pirate Academy",
	gpt = "Jambalaya Town", plt = "Planet Threepwood", sta = "Stan's", stb = "Starbuccaneers",
	jam = "Jambalaya Map", pla = "Diving Contest", hei = "Inside the Monkey Head", col = "LeChuck's Church",
	can = "Canyon", lav = "Lava Field", gom = "Gold Mine", jun = "Jungle", mib = "Monkey Island Beach",
	moh = "Monkey Head", mom = "Monkey Island Map", mon = "Monkey Island Village",
	pac = "Pachinko Rock", toc = "Herman's Camp", tow = "Tower", fin = "Monkey Island"
}

-- texte francais du portage -> langue du jeu (t inchange si inconnu ; aucune chaine creee dans ce cas)
function dc_tr(t)
	if type(t) ~= "string" or not dc_tr_tab then return t end
	local v = dc_tr_tab[t]
	if v then return v end
	v = DC_TR_EN[t]
	if v then return v end
	v = DC_TR_PL[t]
	if v then return v end
	-- "3. Nom de la partie" (menu des parties ; pas de "+" dans les motifs du Lua 3.1 de ScummVM)
	local a, b = strfind(t, "^%d%d*%. ")
	if a then
		local r = strsub(t, b + 1)
		local r2 = dc_tr(r)
		if r2 ~= r then return strsub(t, 1, b) .. r2 end
		return t
	end
	-- "Lieu - 1h23" (nom de partie)
	a = strfind(t, " %- %d%d*h%d%d$")
	if a then
		local l = strsub(t, 1, a - 1)
		local l2 = dc_tr(l)
		if l2 ~= l then return l2 .. strsub(t, a) end
		return t
	end
	-- "Partie du 20/12 - 14h50" (partie sans nom de lieu)
	if strfind(t, "^Partie du ") then
		return (dc_tr_tab.dc_game or DC_TR_EN.dc_game) .. strsub(t, 11)
	end
	-- "Carte memoire presque pleine : N blocs libres, environ 100 necessaires."
	if strfind(t, "^Carte m.moire presque pleine : ") then
		b = strfind(t, " blocs libres")
		if b then
			return (dc_tr_tab.dc_vmu1 or DC_TR_EN.dc_vmu1) .. strsub(t, 32, b - 1) .. (dc_tr_tab.dc_vmu2 or DC_TR_EN.dc_vmu2)
		end
	end
	return t
end

function dc_tr_make(t, a, b, c)
	return dc_tr_true_make(dc_tr(t), a, b, c)
end

function dc_tr_change(o, p2, p3)
	if type(p2) == "string" then p2 = dc_tr(p2) end
	if type(p3) == "string" then p3 = dc_tr(p3) end
	return dc_tr_true_change(o, p2, p3)
end

function dc_tr_setup()
	dc_lang = "fr"
	if type(DcLanguage) == "function" then dc_lang = DcLanguage() end
	if type(dc_lang) ~= "string" or dc_lang == "fr" then
		dc_tr_tab = nil
		print("EMI-DC : menus du portage en francais")
		return
	end
	dc_tr_tab = DC_TR_EN
	if dc_lang == "de" then dc_tr_tab = DC_TR_DE
	elseif dc_lang == "it" then dc_tr_tab = DC_TR_IT
	elseif dc_lang == "es" then dc_tr_tab = DC_TR_ES end
	-- noms de lieux : francais -> anglais (affichage des parties deja faites), puis DC_PLACES en anglais
	DC_TR_PL = {}
	if type(DC_PLACES) == "table" then
		local k, v = next(DC_PLACES, nil)
		while k do
			if DC_PLACES_EN[k] then
				DC_TR_PL[v] = DC_PLACES_EN[k]
				DC_PLACES[k] = DC_PLACES_EN[k]
			end
			k, v = next(DC_PLACES, k)
		end
	end
	-- MakeTextObject : par dc_orig_make_text (l'enveloppe de la sauvegarde l'appelle aussi : son message francais
	-- de carte pleine passe donc par la traduction)
	if dc_tr_true_make == nil and dc_orig_make_text then
		dc_tr_true_make = dc_orig_make_text
		dc_orig_make_text = dc_tr_make
	end
	if dc_tr_true_change == nil and type(ChangeTextObject) == "function" then
		dc_tr_true_change = ChangeTextObject
		ChangeTextObject = dc_tr_change
	end
	print("EMI-DC : menus du portage traduits (langue du jeu : " .. dc_lang .. ")")
end
dc_tr_setup()
