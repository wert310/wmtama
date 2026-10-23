/*
 * wmtama - A Tamagotchi dockapp based on TamaLIB
 *
 * Copyright (C) 2021 Jean-Christophe Rona <jc@rona.fr> (TamaTool state format)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
#ifndef _STATE_H_
#define _STATE_H_

/* Both return 0 on success. The file format is the one used by TamaTool
 * (plus the display memory, that TamaTool ignores), so its save files can
 * be loaded by wmtama and vice versa.
 */
int state_save(const char *path);
int state_load(const char *path);

#endif /* _STATE_H_ */
