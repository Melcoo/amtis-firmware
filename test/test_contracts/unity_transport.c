#include <stdio.h>

#include "unity_config.h"

void unityOutputStart(unsigned long baudrate) { (void)baudrate; }
void unityOutputChar(unsigned int c) { putchar((int)c); }
void unityOutputFlush(void) { fflush(stdout); }
void unityOutputComplete(void) { fflush(stdout); }
