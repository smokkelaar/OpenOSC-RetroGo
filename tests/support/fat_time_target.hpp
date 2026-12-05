#pragma once
// Keep MinGW's host ABI declarations intact before selecting the embedded
// FatFs configuration. No ARM instructions or peripheral code are compiled.
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef __arm__
#define __arm__ 1
#endif
