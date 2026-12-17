// seam selftest: a core file that names SDL (must be refused)
int inputhost__probe(void);
int inputhost__probe(void) { int SDL_Init = 0; return SDL_Init; }
