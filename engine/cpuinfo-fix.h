// cpuinfo expects this macro from the Windows headers, but mingw only defines it for C++.
#pragma once
#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
