// PDFio is compiled with _open=winmr_pdfio_open, so its file names are UTF-8
// (as WinMR passes them) instead of the ANSI code page.
#undef _open
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>
#include <stdlib.h>

int __cdecl winmr_pdfio_open(const char *path, int flags, ...)
{
  int mode = 0;
  if (flags & _O_CREAT)
  {
    va_list args;
    va_start(args, flags);
    mode = va_arg(args, int);
    va_end(args);
  }
  int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  if (length <= 0)
    return _open(path, flags, mode);
  wchar_t *wide = (wchar_t *)malloc((size_t)length * sizeof(wchar_t));
  if (!wide)
    return -1;
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, length);
  int fd = _wopen(wide, flags, mode);
  free(wide);
  return fd;
}
