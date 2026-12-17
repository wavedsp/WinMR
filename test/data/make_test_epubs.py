"""Writes the small EPUB fixtures used by epub_test.cpp and ui_test.ps1.

    python test/data/make_test_epubs.py

book.epub     EPUB 3 with a nav document: two chapters in a subfolder,
              headings, emphasis, lists, a quote, a code block, a table,
              a PNG picture, links within the book and to the web, a page
              break marker, a nested table of contents with a heading
              entry that has no link, and font obfuscation in
              encryption.xml (which does not stop the book from opening)
legacy.epub   EPUB 2 with only an NCX, a DOCTYPE, HTML entities such as
              &nbsp; that XML does not know, Windows-1252 text, upper case
              tags and file names spelled in a different case
converted.epub  a book as converters such as Calibre write it: the NCX lists
              only its two volumes, each volume has a contents page of
              links, and chapter titles are styled paragraphs
styled.epub   a book with no table of contents and no headings, whose
              chapter titles are styled paragraphs
fonts.epub    a book whose CSS sets some text in other fonts (Georgia and
              Courier New, which Windows always has): @font-face, classes,
              the font shorthand, a style attribute and rules to ignore
drm.epub      a book whose chapter is encrypted with AES (DRM)
damaged.epub  the first half of book.epub

Only the Python standard library is needed.
"""

import os
import struct
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))

CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles>
    <rootfile full-path="{}" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>
"""


def png(width, height, rgb):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    rows = b"".join(b"\0" + bytes(rgb) * width for _ in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def write(name, files):
    path = os.path.join(HERE, name)
    with zipfile.ZipFile(path, "w") as archive:
        # The mimetype comes first and is stored, as the EPUB rules ask.
        archive.writestr(zipfile.ZipInfo("mimetype"), "application/epub+zip", zipfile.ZIP_STORED)
        for file_name, data in files:
            archive.writestr(zipfile.ZipInfo(file_name), data, zipfile.ZIP_DEFLATED)
    return path


BOOK_OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="id">winmr-test-book</dc:identifier>
    <dc:title>The Test Book</dc:title>
    <dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="one" href="text/one.xhtml" media-type="application/xhtml+xml"/>
    <item id="two" href="text/two%20part.xhtml" media-type="application/xhtml+xml"/>
    <item id="square" href="images/square.png" media-type="image/png"/>
    <item id="css" href="style.css" media-type="text/css"/>
    <item id="font" href="fonts/hidden.otf" media-type="font/otf"/>
  </manifest>
  <spine>
    <itemref idref="one"/>
    <itemref idref="two"/>
  </spine>
</package>
"""

BOOK_NAV = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head>
<body>
  <nav epub:type="landmarks"><ol><li><a href="text/one.xhtml">Not the contents</a></li></ol></nav>
  <nav epub:type="toc" id="toc">
    <h1>Contents</h1>
    <ol>
      <li><a href="text/one.xhtml">Chapter One</a>
        <ol>
          <li><a href="text/one.xhtml#lists">Lists <em>and</em> Quotes</a></li>
          <li><a href="text/one.xhtml#code">Code</a></li>
        </ol>
      </li>
      <li><span>Part Two</span>
        <ol>
          <li><a href="text/two%20part.xhtml#start">Chapter Two</a></li>
          <li><a href="text/two%20part.xhtml#table">A Table</a></li>
        </ol>
      </li>
    </ol>
  </nav>
</body>
</html>
"""

BOOK_ONE = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>One</title><link rel="stylesheet" href="../style.css"/>
<style>p { color: red; }</style><script>var hidden = "<p>no</p>";</script></head>
<body>
  <h1>Chapter One</h1>
  <p>Plain text with <em>emphasis</em>, <strong>strong words</strong> and a
  <a href="https://example.com/">web link</a>. Stars * and_underscores stay text.</p>
  <p>Go to <a href="two%20part.xhtml#table">the table</a> or
  <a href="#code">the code</a>.<span epub:type="pagebreak" id="page7">7</span></p>
  <h2 id="lists">Lists and Quotes</h2>
  <ul><li>First item</li><li>Second item<ol><li>Nested one</li><li>Nested two</li></ol></li></ul>
  <blockquote><p>A quoted line.</p><p>Another <i>quoted</i> line.</p></blockquote>
  <p>1984. was a year, not a list.</p>
  <h2 id="code">Code</h2>
  <pre><code>int main() {
    return 0;
}</code></pre>
  <p>Inline <code>x &lt; y</code> code.<br/>After a break.</p>
  <figure><img src="../images/square.png" alt="A blue square"/></figure>
  <p><img src="https://example.com/remote.png" alt="remote"/>Remote pictures are not fetched.</p>
  <p>A rare <img class="gaiji" src="../images/square.png" alt="" style="width:0.8em;margin:0"/> glyph.</p>
</body>
</html>
"""

BOOK_TWO = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><title>Two</title></head>
<body>
  <section id="start">
    <h1>Chapter Two</h1>
    <p>Back to <a href="one.xhtml#lists">the lists</a>.</p>
    <h2 id="table">A Table</h2>
    <table>
      <tr><th>Name</th><th>Value</th></tr>
      <tr><td>alpha</td><td>1 | 2</td></tr>
      <tr><td><b>beta</b></td><td>3</td></tr>
    </table>
    <p>The end.</p>
  </section>
</body>
</html>
"""

FONT_ENCRYPTION = """<?xml version="1.0" encoding="UTF-8"?>
<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:enc="http://www.w3.org/2001/04/xmlenc#">
  <enc:EncryptedData>
    <enc:EncryptionMethod Algorithm="http://www.idpf.org/2008/embedding"/>
    <enc:CipherData><enc:CipherReference URI="OEBPS/fonts/hidden.otf"/></enc:CipherData>
  </enc:EncryptedData>
</encryption>
"""

LEGACY_OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:opf="http://www.idpf.org/2007/opf">
    <dc:title>Old  Book</dc:title>
    <dc:identifier id="id">winmr-legacy</dc:identifier>
  </metadata>
  <manifest>
    <item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
    <item id="c1" href="Chapter1.html" media-type="application/xhtml+xml"/>
    <item id="c2" href="chapter2.html" media-type="application/xhtml+xml"/>
  </manifest>
  <spine toc="ncx">
    <itemref idref="c1"/>
    <itemref idref="c2"/>
  </spine>
</package>
"""

LEGACY_NCX = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE ncx PUBLIC "-//NISO//DTD ncx 2005-1//EN" "http://www.daisy.org/z3986/2005/ncx-2005-1.dtd">
<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
  <docTitle><text>Old Book</text></docTitle>
  <navMap>
    <navPoint id="n1" playOrder="1">
      <navLabel><text>Beginning</text></navLabel>
      <content src="chapter1.html"/>
      <navPoint id="n2" playOrder="2">
        <navLabel><text>Middle &amp; More</text></navLabel>
        <content src="chapter1.html#middle"/>
      </navPoint>
    </navPoint>
    <navPoint id="n3" playOrder="3">
      <navLabel><text>Ending</text></navLabel>
      <content src="chapter2.html"/>
    </navPoint>
  </navMap>
</ncx>
"""

LEGACY_ONE = ("""<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.1//EN" "http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd">
<HTML><HEAD><TITLE>One</TITLE></HEAD>
<BODY>
<H1>Beginning</H1>
<P>Caf\xe9 &nbsp;&mdash; &copy; 2001 &ldquo;quoted&rdquo;
<P>An unclosed paragraph, then a <BR> break.
<H2><A NAME="middle"></A>Middle &amp; More</H2>
<P>Unknown &bogus; entity stays.</P>
</BODY></HTML>
""").encode("cp1252")

LEGACY_TWO = b"""<html><body><h1>Ending</h1><p>Last words.</p></body></html>"""

def page(body):
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<html xmlns="http://www.w3.org/1999/xhtml">'
            '<head><title>t</title></head><body>' + body + '</body></html>')


def chapter(name, title, text):
    return (name, page(f'<p class="title" id="top"><span class="bold">{title}</span></p><p>{text}</p>'))


def package(items, toc=True):
    manifest = "".join(f'<item id="i{i}" href="{name}" media-type="application/xhtml+xml"/>'
                       for i, name in enumerate(items))
    spine = "".join(f'<itemref idref="i{i}"/>' for i in range(len(items)))
    return ('<?xml version="1.0" encoding="UTF-8"?><package xmlns="http://www.idpf.org/2007/opf" version="2.0" '
            'unique-identifier="id"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
            '<dc:title>Converted</dc:title><dc:identifier id="id">winmr-converted</dc:identifier></metadata>'
            '<manifest>' + ('<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>' if toc else '')
            + manifest + '</manifest><spine' + (' toc="ncx"' if toc else '') + '>' + spine + '</spine></package>')


CONVERTED_NCX = """<?xml version="1.0" encoding="UTF-8"?>
<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><navMap>
  <navPoint id="v1"><navLabel><text>卷一　晚清</text></navLabel><content src="vol1.html#top"/></navPoint>
  <navPoint id="v2"><navLabel><text>卷二　共和</text></navLabel><content src="vol2.html#top"/></navPoint>
</navMap></ncx>
"""


def contents_page(name, links):
    return (name, page('<p><span class="bold">目录</span></p>' + "".join(
        f'<p><a href="{target}#top"><span>{title}</span></a></p>' for target, title in links)))


CONVERTED = [
    ("vol1.html", page('<p id="top">卷一　晚清</p>')),
    contents_page("toc1.html", [("pre.html", "自序"), ("ch1.html", "第一章　开始"), ("ch2.html", "第二章　继续")]),
    chapter("pre.html", "自序", "这是序言。"),
    chapter("ch1.html", "第一章　开始", '正文，见<a href="ch3.html#top">第三章</a>。'),
    chapter("ch2.html", "第二章　继续", "正文。"),
    ("vol2.html", page('<p id="top">卷二　共和</p>')),
    contents_page("toc2.html", [("ch3.html", "第三章　转折"), ("ch4.html", "第四章　结局"), ("after.html", "后记")]),
    chapter("ch3.html", "第三章　转折", "正文。"),
    chapter("ch4.html", "第四章　结局", "他走了。　　她留下。 　　<em>天黑　　了</em>，一　人。"),
    chapter("after.html", "后记", "完。"),
]

STYLED = [
    ("one.html", page('<p class="part">Part One</p><p class="t"><b>Chapter 1</b></p><p>It begins.</p>'
                      '<p>Chapter 3 was written later.</p>')),
    ("two.html", page('<p class="t">Chapter 2: The Road</p><p>It goes on.</p>')),
]

FONTS_CSS = """/* .kt { font-family: Impact } is only a comment */
@font-face { font-family: "kt"; src: local("No Such Font"), local("Georgia"), url(../fonts/kt.ttf); }
body, p { font-family: "Segoe UI", serif; }
.kt { font-family: "kt", serif; }
.note { font: italic 0.9em/1.2 'Courier New', monospace; }
.missing { font-family: "No Such Font"; }
div .deep, p:first-child { font-family: Georgia; }
@media screen { .plain { font-family: "Courier New"; } }
h1 { font-family: Georgia; }
"""

FONTS_OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Fonts</dc:title>
    <dc:identifier id="id">winmr-fonts</dc:identifier></metadata>
  <manifest>
    <item id="css" href="styles/book.css" media-type="text/css"/>
    <item id="one" href="text/one.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine><itemref idref="one"/></spine>
</package>
"""

FONTS_ONE = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><head><title>One</title>
<link href="../styles/book.css" rel="stylesheet" type="text/css"/></head><body>
<h1 class="kt">Title</h1>
<p class="plain deep">Plain words.</p>
<p class="kt">Quoted <span class="note">aside</span> words.</p>
<p>Inline <span class="kt">styled</span> and <span style="font-family: 'Courier New' !important">typed</span>.</p>
<div class="kt"><p>Body again.</p></div>
<p class="missing">Missing font.</p>
<p class="kt">- not a list</p>
</body></html>
"""

DRM_ENCRYPTION = """<?xml version="1.0" encoding="UTF-8"?>
<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:enc="http://www.w3.org/2001/04/xmlenc#">
  <enc:EncryptedData>
    <enc:EncryptionMethod Algorithm="http://www.w3.org/2001/04/xmlenc#aes128-cbc"/>
    <enc:CipherData><enc:CipherReference URI="OEBPS/text/one.xhtml"/></enc:CipherData>
  </enc:EncryptedData>
</encryption>
"""


def main():
    book = write("book.epub", [
        ("META-INF/container.xml", CONTAINER.format("OEBPS/content.opf")),
        ("META-INF/encryption.xml", FONT_ENCRYPTION),
        ("OEBPS/content.opf", BOOK_OPF),
        ("OEBPS/nav.xhtml", BOOK_NAV),
        ("OEBPS/text/one.xhtml", BOOK_ONE),
        ("OEBPS/text/two part.xhtml", BOOK_TWO),
        ("OEBPS/images/square.png", png(40, 30, (40, 90, 220))),
        ("OEBPS/style.css", "p { color: red; }"),
        ("OEBPS/fonts/hidden.otf", bytes(range(64))),
    ])
    write("legacy.epub", [
        ("META-INF/container.xml", CONTAINER.format("content.opf")),
        ("content.opf", LEGACY_OPF),
        ("toc.ncx", LEGACY_NCX),
        ("chapter1.html", LEGACY_ONE),
        ("chapter2.html", LEGACY_TWO),
    ])
    write("converted.epub", [
        ("META-INF/container.xml", CONTAINER.format("content.opf")),
        ("content.opf", package([name for name, _ in CONVERTED])),
        ("toc.ncx", CONVERTED_NCX),
    ] + CONVERTED)
    write("styled.epub", [
        ("META-INF/container.xml", CONTAINER.format("content.opf")),
        ("content.opf", package([name for name, _ in STYLED], toc=False)),
    ] + STYLED)
    write("fonts.epub", [
        ("META-INF/container.xml", CONTAINER.format("OEBPS/content.opf")),
        ("OEBPS/content.opf", FONTS_OPF),
        ("OEBPS/styles/book.css", FONTS_CSS),
        ("OEBPS/text/one.xhtml", FONTS_ONE),
    ])
    write("drm.epub", [
        ("META-INF/container.xml", CONTAINER.format("OEBPS/content.opf")),
        ("META-INF/encryption.xml", DRM_ENCRYPTION),
        ("OEBPS/content.opf", BOOK_OPF),
        ("OEBPS/text/one.xhtml", bytes(range(256)) * 2),
    ])
    with open(book, "rb") as source:
        data = source.read()
    with open(os.path.join(HERE, "damaged.epub"), "wb") as damaged:
        damaged.write(data[:len(data) // 2])


if __name__ == "__main__":
    main()
