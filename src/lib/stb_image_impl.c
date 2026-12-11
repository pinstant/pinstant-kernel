// stb_image_impl.c - the one translation unit holding stb_image (v2.34, Sean
// Barrett, public domain / MIT, see stb_image.h). PNG only, from memory.
// This wrapper: GPL-2.0 (this project).
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"
