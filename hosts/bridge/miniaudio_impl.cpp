#ifdef _MSC_VER
    #pragma warning(push, 0)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wall"
    #pragma GCC diagnostic ignored "-Wextra"
    #pragma GCC diagnostic ignored "-Wpedantic"
#endif

#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#ifdef _MSC_VER
    #pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif
