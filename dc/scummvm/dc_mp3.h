/* Decodeur MP3 du port Dreamcast (minimp3, domaine public CC0) a la place de libmad (USE_MAD absent) :
   flux ScummVM avec recherche (seek) par index des trames deja vues. Utilise par MP3Track (musique d'EMI). */
#ifndef DC_MP3_H
#define DC_MP3_H
#include "audio/audiostream.h"
#include "common/stream.h"
#include "common/types.h"

Audio::SeekableAudioStream *dcMakeMP3Stream(Common::SeekableReadStream *in, DisposeAfterUse::Flag dispose);
// Point de retour de boucle de la musique : ses donnees sont gardees en memoire au premier passage, pour que les
// retours en boucle (dans le fil audio) ne lisent pas le disque. Sans effet sur un autre flux.
void dcMp3SetLoopHint(Audio::SeekableAudioStream *s, const Audio::Timestamp &loopStart);
#endif
