"""Writes private.pdf: like pages.pdf (2 pages, red / blue rectangle) but full of things an upload must
lose: an /Info dictionary (Author, Creator, Producer, Title), an XMP /Metadata stream, an /OpenAction
and a /Names /JavaScript script, an embedded file, a page /AA action, a FileAttachment annotation and
a link whose action is JavaScript. Synthetic, no libraries needed."""
xmp = ('<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
       '<rdf:Description xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:creator>Secret Author</dc:creator>'
       '</rdf:Description></rdf:RDF></x:xmpmeta>')
js = "app.alert('secret-script')"
objs = [
    "<< /Type /Catalog /Pages 2 0 R /Metadata 7 0 R /OpenAction 8 0 R /Names << /JavaScript 9 0 R /EmbeddedFiles 10 0 R >> >>",
    "<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>",
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Contents 4 0 R /AA << /O 8 0 R >> /Annots [12 0 R 13 0 R] >>",
    None,  # 4: content page 1
    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 300] /Contents 6 0 R >>",
    None,  # 6: content page 2
    None,  # 7: XMP
    "<< /S /JavaScript /JS (%s) >>" % js,
    "<< /Names [(start) 8 0 R] >>",
    "<< /Names [(secret.txt) 11 0 R] >>",
    "<< /Type /Filespec /F (secret.txt) /EF << /F 14 0 R >> >>",
    "<< /Type /Annot /Subtype /FileAttachment /Rect [10 10 30 30] /FS 11 0 R >>",
    "<< /Type /Annot /Subtype /Link /Rect [40 10 90 30] /Border [0 0 0] /A 8 0 R >>",
    None,  # 14: embedded file
    "<< /Author (Secret Author) /Creator (SecretCreator 9.9) /Producer (SecretProducer) /Title (Secret Title) >>",
]
def stream(data, extra=""):
    return "<< /Length %d%s >>\nstream\n%s\nendstream" % (len(data), extra, data)
objs[3] = stream("1 0 0 rg 20 20 260 160 re f")
objs[5] = stream("0 0 1 rg 20 20 160 260 re f")
objs[6] = stream(xmp, " /Type /Metadata /Subtype /XML")
objs[13] = stream("secret attachment contents", " /Type /EmbeddedFile")
out, offsets = b"%PDF-1.4\n", []
for n, o in enumerate(objs, 1):
    offsets.append(len(out))
    out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode())
xref = len(out)
out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for off in offsets:
    out += b"%010d 00000 n \n" % off
out += b"trailer\n<< /Size %d /Root 1 0 R /Info %d 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, len(objs), xref)
open("private.pdf", "wb").write(out)
