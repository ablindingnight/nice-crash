// The host's math.h, with M_PI a float as in MSL's (the Wii's) math.h; MinGW's is a double, so `M_PI * x` would be
// worked out in double on the PC. The decomp writes pi, 2 pi and the degree factor with M_PI (DegToRad in mathutil.h
// too). A wrapper, not an include in port_prefix.h: there, every C++ unit would get libc++'s float overloads of sin,
// cos, atan2 and fmod, and 34 units that call the double ones (as the Wii does) would switch to float.
#include_next <math.h>
#undef M_PI
#define M_PI 3.141592653589793f
#ifdef __cplusplus
static_assert(sizeof(M_PI) == 4, "M_PI is a float, as in MSL");
#else
_Static_assert(sizeof(M_PI) == 4, "M_PI is a float, as in MSL");
#endif
