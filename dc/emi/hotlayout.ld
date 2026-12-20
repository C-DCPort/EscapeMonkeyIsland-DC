/* Ordre des fonctions chaudes dans .text (ld >= 2.43 : --section-ordering-file, voir Makefile, EMI_HOTLAYOUT).
   Le cache d'instructions du SH4 fait 8 Ko en correspondance directe : deux fonctions distantes d'un multiple
   de 8 Ko s'evincent mutuellement. Les fonctions appelees a chaque image dans le bar SCUMM (profil log 017,
   echantillons entre parentheses) sont regroupees, dans l'ordre du pipeline : animation, rendu, Lua, libc.
   Les attentes (genwait_wait, thd_poll, cdrom_*) ne sont pas du calcul et restent a leur place.
   Le code de demarrage de KOS doit rester en tete (point d'entree 0x8c010000) : build.sh le verifie. */
.text : {
  *_kos_startup.o(.text)

  /* animation des squelettes */
  *(.text._ZN4Grim8Skeleton10commitAnimEv .text._ZN4Grim8Skeleton10commitAnimEv.*)                       /* 140 */
  *(.text._ZN4Grim8Skeleton12dcAnimateNowEv .text._ZN4Grim8Skeleton12dcAnimateNowEv.*)                   /* 92 */
  *(.text._ZN4Grim17AnimationStateEmi7animateEv .text._ZN4Grim17AnimationStateEmi7animateEv.*)           /* 120 */
  *(.text._ZN4Grim17AnimationStateEmi14computeWeightsEv .text._ZN4Grim17AnimationStateEmi14computeWeightsEv.*) /* 81 */
  *(.text._ZNK4Math10Quaternion9slerpQuatERKS0_f .text._ZNK4Math10Quaternion9slerpQuatERKS0_f.*)         /* 55 */
  *(.text._ZN4Math10QuaternionaSERKS0_)                                                                   /* 46 */
  *(.text._ZL6dcQMulRKN4Math10QuaternionES2_)                                                             /* 42 */
  *(.text._ZN4Grim7Costume7animateEv)                                                                     /* 12 */
  *(.text._ZNK4Grim5Actor16getFinalMatrixDCEv .text._ZNK4Grim5Actor16getFinalMatrixDCEv.*)               /* 10 */

  /* rendu des modeles */
  *(.text._ZN4Grim6GfxPVR14startActorDrawEPKNS_5ActorE .text._ZN4Grim6GfxPVR14startActorDrawEPKNS_5ActorE.*) /* 17 */
  *(.text._ZN4Grim8EMIModel4drawEv .text._ZN4Grim8EMIModel4drawEv.*)                                     /* 8 */
  *(.text._ZN4Grim8EMIModel14updateLightingERKN4Math6MatrixILi4ELi4EEE .text._ZN4Grim8EMIModel14updateLightingERKN4Math6MatrixILi4ELi4EEE.*) /* 332 */
  *(.text._ZN4Grim8EMIModel18prepareForRenderDCEv .text._ZN4Grim8EMIModel18prepareForRenderDCEv.*)       /* 477 */
  *(.text._ZN4Grim6GfxPVR16drawEMIModelFaceEPKNS_8EMIModelEPKNS_11EMIMeshFaceE .text._ZN4Grim6GfxPVR16drawEMIModelFaceEPKNS_8EMIModelEPKNS_11EMIMeshFaceE.*) /* 1095 */
  *(.text._ZN9PvrHalKos10directVertERK10PvrRawVertb)
  *(.text._ZN9PvrHalKos7recSlotEv)                                                                        /* 11 */
  *(.text._ZN4Math10MatrixBaseILi3ELi1EE10differenceERKNS_6MatrixILi3ELi1EEES5_)                          /* 24 */
  *(.text._ZN4Math10MatrixTypeILi3ELi1EEC2Ev)                                                             /* 20 */
  *(.text._ZN4Math6MatrixILi4ELi4EEC2Ev)                                                                  /* 14 */
  *(.text._ZNK4Math6MatrixILi4ELi4EE9transformEPNS0_ILi3ELi1EEEb)                                         /* 14 */
  *(.text._ZN4Math6MatrixILi3ELi1EE12crossProductERKS1_S3_)                                               /* 10 */
  *(.text._ZN4Math4AABB9transformERKNS_6MatrixILi4ELi4EEE)                                                /* 10 */

  /* Lua */
  *(.text._ZN4Grim12luaV_executeEPNS_8lua_TaskE .text._ZN4Grim12luaV_executeEPNS_8lua_TaskE.*)           /* 113 */
  *(.text._ZN4Grim9luaD_callEll)                                                                          /* 10 */
  *(.text._ZN4Grim13luaV_gettableEv)                                                                      /* 10 */
  *(.text._ZN4Grim13luaO_equalObjEPNS_7TObjectES1_)                                                       /* 15 */
  *(.text._ZN4Grim7presentEPNS_4HashEPNS_7TObjectE)                                                       /* 17 */

  /* libc / KOS appeles souvent */
  *(.text.memcmp)                                                                                         /* 41 */
  *(.text.mutex_unlock)                                                                                   /* 39 */
  *(.text.__dreamcast_get_ticks)                                                                          /* 28 */
  *(.text.malloc .text.free .text.mALLOc .text.fREe)                                                      /* 45 */
}
