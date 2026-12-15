#include "image/pdf_clean.hpp"

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFWriter.hh>

#include <exception>
#include <stdexcept>
#include <vector>

namespace imagepp::image {

namespace {

// remove `key` from a dictionary (or a stream's dictionary); counts what was there
void drop(QPDFObjectHandle o, const char *key, std::size_t &removed) {
    if (o.isStream()) o = o.getDict();
    if (!o.isDictionary() || !o.hasKey(key)) return;
    o.removeKey(key);
    removed++;
}

bool isName(QPDFObjectHandle o, const char *name) { return o.isName() && o.getName() == name; }

// an action that does something by itself (scripts, launching programs, sending data)
bool dangerousAction(QPDFObjectHandle a) {
    if (!a.isDictionary()) return false;
    auto s = a.getKey("/S");
    return isName(s, "/JavaScript") || isName(s, "/Launch") || isName(s, "/ImportData") || isName(s, "/SubmitForm") ||
           isName(s, "/Rendition") || isName(s, "/Sound") || isName(s, "/Movie");
}

}  // namespace

PdfCleaned cleanPdf(std::string_view bytes) {
    try {
        QPDF pdf;
        pdf.setSuppressWarnings(true);
        pdf.setAttemptRecovery(false);  // a broken file is refused, not guessed at
        pdf.processMemoryFile("upload.pdf", bytes.data(), bytes.size());

        std::size_t removed = 0;
        QPDFObjectHandle trailer = pdf.getTrailer();
        drop(trailer, "/Info", removed);

        QPDFObjectHandle root = pdf.getRoot();
        for (const char *k : {"/Metadata", "/OpenAction", "/AA", "/PieceInfo", "/SpiderInfo", "/Perms"}) drop(root, k, removed);
        QPDFObjectHandle names = root.getKey("/Names");
        if (names.isDictionary()) {
            drop(names, "/JavaScript", removed);
            drop(names, "/EmbeddedFiles", removed);
        }
        QPDFObjectHandle form = root.getKey("/AcroForm");
        if (form.isDictionary()) drop(form, "/XFA", removed);  // XFA forms can carry scripts

        for (QPDFObjectHandle page : pdf.getAllPages()) {
            for (const char *k : {"/Metadata", "/AA", "/Thumb", "/PieceInfo"}) drop(page, k, removed);
            QPDFObjectHandle annots = page.getKey("/Annots");
            if (!annots.isArray()) continue;
            std::vector<QPDFObjectHandle> keep;
            for (QPDFObjectHandle a : annots.getArrayAsVector()) {
                if (!a.isDictionary()) continue;
                if (isName(a.getKey("/Subtype"), "/FileAttachment")) {
                    removed++;
                    continue;
                }
                drop(a, "/AA", removed);
                if (dangerousAction(a.getKey("/A"))) drop(a, "/A", removed);
                keep.push_back(a);
            }
            page.replaceKey("/Annots", QPDFObjectHandle::newArray(keep));
        }

        // XMP and private data hanging off any other object (images, fonts, form fields ...)
        for (QPDFObjectHandle o : pdf.getAllObjects()) {
            for (const char *k : {"/Metadata", "/PieceInfo", "/AA"}) drop(o, k, removed);
        }

        QPDFWriter w(pdf);
        w.setOutputMemory();
        w.setPreserveEncryption(false);
        w.setDeterministicID(true);  // no random /ID; nothing about the upload's origin
        w.write();
        auto buffer = w.getBufferSharedPointer();
        std::string out(reinterpret_cast<const char *>(buffer->getBuffer()), buffer->getSize());
        if (out.size() < 8 || out.compare(0, 5, "%PDF-") != 0) throw std::runtime_error("qpdf wrote no PDF");
        return PdfCleaned{std::move(out), removed};
    } catch (const std::runtime_error &e) {
        throw std::runtime_error(std::string("PDF could not be cleaned: ") + e.what());
    } catch (const std::exception &e) {
        throw std::runtime_error(std::string("PDF could not be cleaned: ") + e.what());
    }
}

}  // namespace imagepp::image
