#pragma once

// WinMR Version Information
// The one place the version is set: change these three numbers. The About
// dialog, the file properties, CMake's project(VERSION), the manifest and the
// tests all read them from here.

#define WINMR_VERSION_MAJOR 1
#define WINMR_VERSION_MINOR 5
#define WINMR_VERSION_PATCH 0

#define WINMR_VERSION_TEXT_(major, minor, patch) #major "." #minor "." #patch
#define WINMR_VERSION_TEXT(major, minor, patch) WINMR_VERSION_TEXT_(major, minor, patch)
#define WINMR_VERSION_STRING WINMR_VERSION_TEXT(WINMR_VERSION_MAJOR, WINMR_VERSION_MINOR, WINMR_VERSION_PATCH)
#define WINMR_VERSION_WSTRING L"" WINMR_VERSION_STRING
