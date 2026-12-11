#ifndef SINE_H
#define SINE_H

// 256-entry sine table, values in [-1000, 1000].
// sine[i] = sin(2*pi*i/256) * 1000
extern const short sine[256];

#endif
