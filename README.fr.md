# Escape from Monkey Island — portage Dreamcast

*[English version](README.md)*

Portage homebrew non officiel d'**Escape from Monkey Island** (LucasArts, 2000) sur Sega Dreamcast.
Le jeu complet est jouable, du premier acte au générique de fin, sur vraie console comme sur émulateur (Flycast).

Il repose sur le moteur `grim` de ScummVM (ex-ResidualVM) et KallistiOS, avec :
- un rendu PowerVR natif (décors et personnages 3D, lumières, ombres, textures compressées en VQ) ;
- les cinématiques en plein écran, réencodées en MPEG-1 pour la console ;
- les sauvegardes sur le VMU ;
- les voix sur la puce son (AICA) et la musique en ADPCM ;
- le Monkey Kombat avec l'écran d'aide de la version PlayStation 2 ;
- des menus dans la langue de votre version du jeu.

**Aucune donnée du jeu n'est incluse ni distribuée.** Il faut votre propre exemplaire original du jeu (PC, et si
possible PS2) pour construire l'image du disque.

Projet de fan, sans lien avec LucasArts, Disney ou l'équipe de ScummVM.
Escape from Monkey Island © 2000 LucasArts.

---

## Ce qu'il faut

### Données du jeu

| Source | Obligatoire ? | Sert à |
|---|---|---|
| **Version PC**, CD1 + CD2 (images ou copies des disques) | **Oui** | Tout : scripts, décors, modèles, voix, musique, cinématiques |
| **Mise à jour officielle 1.1** du PC dans votre langue (`MonkeyUpdate.exe` pour l'anglais, `MonkeyUpdate_FRA.exe`, `_DEU`, `_ITA`, `_ESN`… pour les autres langues, comme l'attend ScummVM) | **Oui** | Textes traduits et corrections des scripts (`i9n.m4b`, `patch.m4b`) |
| **Version PS2** (image du disque), **dans la même langue que la version PC** | Conseillée | **Son** des cinématiques (sans elle, elles sont muettes), décors en 16 bits (plus nets), police des sous-titres, écrans « Press Start » et des sauvegardes de la PS2, aide du Monkey Kombat, écran d'avertissement du VMU |

La langue du jeu (textes, voix, menus du portage) suit les données PC. Le disque PS2 français donne le plus de
décors en 16 bits (208, contre 150 pour le disque européen anglais) ; le son des cinématiques vient du disque PS2,
prenez donc la même langue que votre version PC.

### Outils (Linux, ou WSL2 sous Windows)

- `sudo apt install build-essential git python3 zlib1g-dev ffmpeg genisoimage`
- **KallistiOS** et sa chaîne de compilation SH4, installés dans `/opt/toolchains/dc` (voir la
  [documentation de KallistiOS](https://github.com/KallistiOS/KallistiOS)). Testé avec KOS 2.3.0 (git `368a2eb`) et
  `sh-elf-gcc` 15.2. La compilation cherche `/opt/toolchains/dc/kos/environ.sh`, `$KOS_BASE/environ.sh` ou
  `~/kos/environ.sh`, ou prend le chemin en premier argument.
- **zlib de kos-ports** : `cd /opt/toolchains/dc/kos-ports/zlib && make install`
- **libkosfat** (module de KallistiOS, compilé avec KOS).
- **[mkdcdisc](https://gitlab.com/simulant/mkdcdisc)** dans le `PATH`, pour écrire l'image `.cdi`.
- Environ 10 Go libres. Les scripts Python n'utilisent que la bibliothèque standard ; quelques petits outils en C sont
  compilés au besoin avec `gcc`.

---

## Organisation des dossiers

Tout se range côte à côte dans un même dossier (nom libre, ici `EMI-DC`) :

```
EMI-DC/
├── src/            ce dépôt
├── data/           fichiers des CD PC (étape 2)
├── emi_pc/         le dossier du jeu utilisé par la compilation (étape 2)
├── data_ps2/       facultatif : fichiers du disque PS2 (étape 3)
├── <nom> PS2.iso   facultatif : image du disque PS2 (étape 3)
└── scummvm_null/   sources de ScummVM et version PC (créé par l'étape 1)
```

Toutes les commandes ci-dessous se lancent depuis `EMI-DC/`.

## 1. Sources de ScummVM

```sh
git clone https://github.com/C-DCPort/EscapeMonkeyIsland-DC.git src
src/tools/build_null.sh
```

`build_null.sh` récupère ScummVM au commit `502dc22` dans `scummvm_null/src`, applique le patch du portage
(`src/patches/scummvm-emi-dreamcast.patch`), puis compile une version PC du moteur sans fenêtre (`scummvm_null/build/scummvm`). La compilation
Dreamcast utilise ces sources patchées ; la version PC sert à l'étape 2. Première fois : 5 à 15 minutes.

## 2. Données PC

```sh
# copie des deux CD dans data/ (le CD2 par-dessus le CD1)
python3 src/tools/emi_iso.py extract data "CD1.iso" "CD2.iso"
# dossier du jeu : liens vers data/Monkey4/MonkeyData et local.m4b
src/tools/prep_pc.sh "$PWD/data" "$PWD/emi_pc"
# mise à jour officielle 1.1 de votre langue, puis extraction de ses fichiers à côté du jeu
cp /chemin/vers/MonkeyUpdate_XXX.exe emi_pc/
EMI_DIRECT="$PWD/emi_pc" EMI_DUMP_UPDATE="$PWD/emi_pc" scummvm_null/build/scummvm
# corrections des scripts d'EMI fournies par ScummVM
cp scummvm_null/src/dists/engine-data/monkey4-patch.m4b emi_pc/
# musique : MP3 -> ADPCM pour la puce son (écrit Textures/dcmus)
python3 src/tools/emi_music.py emi_pc
# cinématiques : Bink -> MPEG-1 en quatre tailles (écrit Movies/*.mpg ; c'est long)
src/tools/emi_mpeg.sh emi_pc/Movies all
```

Si le jeu est déjà installé, vous pouvez donner à `prep_pc.sh` le dossier qui contient `Monkey4/` au lieu
d'extraire les CD.

## 3. Données PS2 (conseillé)

```sh
# son des cinématiques : un fichier .dca par vidéo, à côté des vidéos PC
python3 src/tools/emi_pss.py dca "Escape from Monkey Island PS2.iso" emi_pc/Movies
```

Copiez ensuite au moins `ARTALL.M4B`, `ARTMEL.M4B`, `ARTMON.M4B` et `LOCAL.M4B` de la racine du disque PS2 dans
`data_ps2/` (vous pouvez aussi copier tout le disque). La compilation trouve seule `data_ps2/` et une image
`*PS2*.iso` posée dans `EMI-DC/` ; `EMI_PS2_DIR=<iso ou dossier>` et `EMI_PS2_LOCAL=<LOCAL.M4B>` remplacent cette
recherche, `EMI_PS2_DIR=0` la désactive. Sans données PS2, le jeu fonctionne quand même : cinématiques muettes,
décors, polices et écrans du PC.

## 4. Compilation du disque Dreamcast

```sh
cd src
dc/emi/build.sh
```

Le script compile `emi.elf`, prépare le contenu du disque (archives regroupées, textures VQ, scripts Dreamcast) et
écrit `emi.cdi` (environ 1,5 Go). La première compilation est longue (ScummVM entier et conversion des données) ;
les suivantes ne refont que ce qui a changé.

Où vont les fichiers :
- dépôt sur un disque Windows sous WSL (`/mnt/c`, `/mnt/e`…) : fichiers de travail et `emi.cdi` dans
  `~/emi-dc-build` (beaucoup plus rapide) ; sinon dans `dc/emi/`. `EMI_WORK=<dossier>` et `EMI_CDI=<fichier>` pour
  choisir un autre endroit ;
- `EMI_CDI_COPY=<fichier>` copie en plus l'image terminée ailleurs (par exemple sur votre disque Windows) ;
- `ISO=<dossier>` écrit aussi `emi.iso` (même contenu) dans ce dossier.

Options utiles :
- `EMI_DATA=<dossier>` : dossier du jeu s'il n'est pas `EMI-DC/emi_pc` ;
- `EMI_DEV=1` : disque d'essai plus petit (sans la musique haute qualité ni les fichiers Windows), plus vite écrit ;
- `EMI_SHADOWS=1` : ombres des personnages activées au démarrage (L + R + haut les coupe ou les remet en jeu) ;
- `EMI_LOG_LIVE=1` : journal envoyé au fil de l'eau sur le port série (sinon gardé en mémoire et envoyé avec L + R + Y) ;
- l'en-tête de `dc/emi/build.sh` liste les autres.

## 5. Jouer

- **Flycast** : ouvrir `emi.cdi`.
- **Vraie Dreamcast** : l'image est trop grosse pour un CD-R. Utilisez un émulateur de lecteur (GDEMU, MODE…) avec le
  `.cdi`, ou le chargeur d'ISO de DreamShell avec `emi.iso`.
- Un VMU est nécessaire pour sauvegarder (environ 48 blocs par partie). L'écran de démarrage prévient s'il manque de
  la place.

Commandes : stick ou croix pour se déplacer, A utiliser/parler, B prendre, X examiner, Y inventaire, R courir,
L objet suivant, Start menu. L'aide du jeu (Start > Aide) les montre toutes.

---

## Contenu du dépôt

- `dc/emi/` : script de compilation Dreamcast et code du portage (couche KOS, sauvegardes VMU, lecteur MPEG,
  mémoire, son) ;
- `dc/gfx_pvr/` : rendu PowerVR du moteur `grim` ;
- `dc/lua/dc_menu.lua` : menus Dreamcast et corrections du jeu, ajoutés à `monkey4-patch.m4b` ;
- `patches/scummvm-emi-dreamcast.patch` : toutes les modifications de ScummVM, en un seul patch sur le commit `502dc22` ;
- `tools/` : préparation des sources de ScummVM et conversion des données (archives, musique, vidéos, textures,
  éléments PS2).

## Licence

GPL v3 ou ultérieure (voir [LICENSE](LICENSE)), comme ScummVM, dont provient l'essentiel du code du moteur.
Le code tiers de `dc/third_party/` garde sa propre licence : pl_mpeg (MIT, Dominic Szablewski), sh4zam (MIT),
minimp3 (CC0) et le SDK LZMA (domaine public, Igor Pavlov).
