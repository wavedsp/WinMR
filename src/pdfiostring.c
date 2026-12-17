/************************************************************************
 *
 *  WinMR - PDFio String Objects
 *
 *  FILE:      pdfiostring.c
 *
 *  PURPOSE:   Reads a string that is an object of its own ("5176 0 obj
 *             (Title) endobj"), which PDFio's public API cannot do: it
 *             resolves indirect dictionaries and arrays only. Many PDF
 *             writers store every bookmark title this way.
 *
 *             Built into the PDFio library, so it may use PDFio's object
 *             loader; pdfoutline.cpp calls it.
 *
 *  Update:    2026.12 Created for WinMR
 *
 ************************************************************************/

#include "pdfio-private.h"

// The bytes of a string object, or NULL (length 0) if the object is not a
// string. Literal strings come as text, hex strings as their raw bytes;
// either way they stay owned by the file.
const unsigned char *winmr_pdfio_obj_string(pdfio_obj_t *obj, size_t *length) {
  *length = 0;
  if (!obj) return NULL;
  if (obj->value.type == PDFIO_VALTYPE_NONE && !_pdfioObjLoad(obj)) return NULL;
  if (obj->value.type == PDFIO_VALTYPE_STRING && obj->value.value.string) {
    *length = strlen(obj->value.value.string);
    return (const unsigned char *)obj->value.value.string;
  }
  if (obj->value.type == PDFIO_VALTYPE_BINARY && obj->value.value.binary.data) {
    *length = obj->value.value.binary.datalen;
    return obj->value.value.binary.data;
  }
  return NULL;
}
