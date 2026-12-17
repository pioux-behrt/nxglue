// The port skeleton (shape port-skeleton, 12-07): the game's movies (nn::movie MediaData, Extractor, Decoder) are
// sys-host's movie HLE (syshost_movie.h, CONTRACTS sys-host 4.14), bound by core/rt's binder. The port's choices are
// nxglue.profile [hos] values (MOVIE_*). mk/nxglue-port.mk compiles it from the SDK bundle (src/port/) when NXGLUE_USE
// has sys-host-movie; a port file runtime/movie.c replaces it. SPDX-License-Identifier: MIT
#include "hle.h"
#include "nxglue_rt_movie.h"
