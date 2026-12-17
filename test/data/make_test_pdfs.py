"""Writes the small PDF fixtures used by pdf_test.cpp and ui_test.ps1.

    python test/data/make_test_pdfs.py

pages.pdf     five pages of different sizes; each has "Page N", a frame and a
              blue 100 x 100 point square whose lower left corner is at (36, 36)
password.pdf  one page, RC4 40-bit encrypted with the user password "secret"
damaged.pdf   a PDF header followed by bytes that are not a PDF
bookmarks.pdf the five pages of pages.pdf with an outline that uses every
              kind of target WinMR resolves (see OUTLINE_EXPECTED in
              pdf_test.cpp): explicit, GoTo action, name tree, old /Dests,
              a page number, none; UTF-16 and PDFDocEncoding titles; a
              title and a named destination stored as string objects of
              their own; and a /Next loop back to the first bookmark

No third-party packages are needed: the files are written object by object,
and the encryption follows the standard security handler, revision 2.
"""

import hashlib
import os

HERE = os.path.dirname(os.path.abspath(__file__))
PADDING = bytes.fromhex(
    "28BF4E5E4E758A4164004E56FFFA01082E2E00B6D0683E802F0CA9FE6453697A")
SIZES = [(612, 792), (595, 842), (792, 612), (300, 400), (612, 1008)]


def rc4(key, data):
    state = list(range(256))
    j = 0
    for i in range(256):
        j = (j + state[i] + key[i % len(key)]) % 256
        state[i], state[j] = state[j], state[i]
    out = bytearray()
    i = j = 0
    for byte in data:
        i = (i + 1) % 256
        j = (j + state[i]) % 256
        state[i], state[j] = state[j], state[i]
        out.append(byte ^ state[(state[i] + state[j]) % 256])
    return bytes(out)


def page_content(number, width, height):
    return (
        "q 0.2 0.4 0.8 rg 36 36 100 100 re f Q\n"
        "q 0 0 0 RG 4 w 10 10 {w} {h} re S Q\n"
        "BT /F1 40 Tf 60 {y} Td (Page {n}) Tj ET\n"
    ).format(w=width - 20, h=height - 20, y=height - 100, n=number).encode("ascii")


def utf16_hex(text):
    return "<FEFF" + text.encode("utf-16-be").hex().upper() + ">"


def write_pdf(path, sizes, encrypt_password=None, outline=False):
    file_id = hashlib.md5(os.path.basename(path).encode()).digest()
    key = None
    encrypt_entries = b""
    if encrypt_password is not None:
        permissions = -44
        user = (encrypt_password.encode("latin-1") + PADDING)[:32]
        owner_key = hashlib.md5(user).digest()[:5]   # owner password = user password
        owner = rc4(owner_key, user)
        digest = hashlib.md5(user + owner + permissions.to_bytes(4, "little", signed=True) + file_id).digest()
        key = digest[:5]
        user_entry = rc4(key, PADDING)
        encrypt_entries = (
            "<< /Filter /Standard /V 1 /R 2 /O <{o}> /U <{u}> /P {p} >>"
        ).format(o=owner.hex(), u=user_entry.hex(), p=permissions).encode("ascii")

    objects = []   # (number, body bytes); streams are encrypted per object

    def add(body):
        objects.append(body)
        return len(objects)

    def stream(number, data):
        if key is not None:
            object_key = hashlib.md5(key + number.to_bytes(3, "little") + b"\0\0").digest()[:10]
            data = rc4(object_key, data)
        return b"<< /Length %d >>\nstream\n" % len(data) + data + b"\nendstream"

    catalog = add(None)
    pages = add(None)
    font = add(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    kids = []
    for index, (width, height) in enumerate(sizes, start=1):
        content = add(None)
        objects[content - 1] = stream(content, page_content(index, width, height))
        page = add((
            "<< /Type /Page /Parent {parent} 0 R /MediaBox [0 0 {w} {h}] "
            "/Resources << /Font << /F1 {font} 0 R >> >> /Contents {content} 0 R >>"
        ).format(parent=pages, w=width, h=height, font=font, content=content).encode("ascii"))
        kids.append(page)
    extra = ""
    if outline:
        root = add(None)
        items = [add(None) for _ in range(6)]
        names = add(("<< /Names [(sec11) [%d 0 R /XYZ 0 0 0]] >>" % kids[2]).encode("ascii"))
        definition = add(("<< /D [%d 0 R /Fit] >>" % kids[3]).encode("ascii"))
        appendix_title = add(b"(Appendix)")
        section_dest = add(b"(sec11)")
        intro, chapter, section, terms, appendix, none = items
        bodies = {
            root: "/Type /Outlines /First %d 0 R /Last %d 0 R /Count 6" % (intro, none),
            intro: "/Title (Introduction) /Parent %d 0 R /Next %d 0 R /Dest [%d 0 R /Fit]" % (root, chapter, kids[0]),
            chapter: "/Title %s /Parent %d 0 R /Prev %d 0 R /Next %d 0 R /First %d 0 R /Last %d 0 R /Count 2 "
                     "/A << /S /GoTo /D [%d 0 R /XYZ 0 842 0] >>" % (
                         utf16_hex("Kapitel 1 \u2013 \u00dcber \u4e2d\u6587"), root, intro, appendix, section, terms, kids[1]),
            section: "/Title (Section 1.1) /Parent %d 0 R /Next %d 0 R /Dest %d 0 R" % (chapter, terms, section_dest),
            terms: "/Title (De\\223nition\\nof   terms) /Parent %d 0 R /Prev %d 0 R /Dest /def" % (chapter, section),
            appendix: "/Title %d 0 R /Parent %d 0 R /Prev %d 0 R /Next %d 0 R /Dest [4 /Fit]" % (appendix_title, root, chapter, none),
            none: "/Title (No target) /Parent %d 0 R /Prev %d 0 R /Next %d 0 R" % (root, appendix, intro),
        }
        for number, body in bodies.items():
            objects[number - 1] = ("<< " + body + " >>").encode("ascii")
        extra = " /Outlines %d 0 R /Names << /Dests %d 0 R >> /Dests << /def %d 0 R >>" % (root, names, definition)
    objects[catalog - 1] = b"<< /Type /Catalog /Pages %d 0 R%s >>" % (pages, extra.encode("ascii"))
    objects[pages - 1] = ("<< /Type /Pages /Kids [%s] /Count %d >>" % (
        " ".join("%d 0 R" % kid for kid in kids), len(kids))).encode("ascii")
    encrypt = add(encrypt_entries) if key is not None else None

    output = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = []
    for number, body in enumerate(objects, start=1):
        offsets.append(len(output))
        output += b"%d 0 obj\n" % number + body + b"\nendobj\n"
    xref = len(output)
    output += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    for offset in offsets:
        output += b"%010d 00000 n \n" % offset
    trailer = "<< /Size {size} /Root {root} 0 R /ID [<{id}> <{id}>]".format(
        size=len(objects) + 1, root=catalog, id=file_id.hex())
    if encrypt is not None:
        trailer += " /Encrypt %d 0 R" % encrypt
    output += b"trailer\n" + trailer.encode("ascii") + b" >>\nstartxref\n%d\n%%%%EOF\n" % xref
    with open(path, "wb") as handle:
        handle.write(output)


def main():
    write_pdf(os.path.join(HERE, "pages.pdf"), SIZES)
    write_pdf(os.path.join(HERE, "password.pdf"), SIZES[:1], encrypt_password="secret")
    write_pdf(os.path.join(HERE, "bookmarks.pdf"), SIZES, outline=True)
    with open(os.path.join(HERE, "damaged.pdf"), "wb") as handle:
        handle.write(b"%PDF-1.7\n" + bytes((i * 37 + 11) % 256 for i in range(2048)) + b"\n%%EOF\n")


if __name__ == "__main__":
    main()
