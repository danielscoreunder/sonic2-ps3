// no touch screen on PS3
#pragma once
typedef struct { int reportNum; struct { int x, y; } report[6]; } SceTouchData;
#define SCE_TOUCH_PORT_FRONT 0
inline int sceTouchPeek(int, SceTouchData *d, int) { d->reportNum = 0; return 0; }
