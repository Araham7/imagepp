#pragma once
/* cleanPdf (0.12.0): what is stored for an uploaded PDF when STRIP_METADATA=true.

   Removed (with libqpdf, then the file is written again):
     - the document information dictionary (/Info: Author, Creator, Producer, Title, Subject,
       Keywords, dates) and every XMP /Metadata stream (document, pages, images, fonts)
     - /PieceInfo (application private data) and page /Thumb thumbnails
     - actions that run on their own: /OpenAction, /AA (document, pages, annotations, form fields),
       annotation /A actions of type JavaScript / Launch / ImportData / SubmitForm, the /Names
       /JavaScript tree, and embedded files (/Names /EmbeddedFiles, FileAttachment annotations)
     - encryption without a user password is dropped (the content was readable anyway)
   Kept: every page, its content, fonts, images and links, so pages look the same.
   Only objects still reachable from the document are written, so removed data is really gone.

   Throws std::runtime_error when the PDF cannot be read or written (e.g. a user password): the upload
   is then refused, never stored uncleaned.                                                         */

#include <cstddef>
#include <string>
#include <string_view>

namespace imagepp::image {

struct PdfCleaned {
    std::string bytes;
    std::size_t removed = 0;  // number of entries / objects removed
};

PdfCleaned cleanPdf(std::string_view bytes);

}  // namespace imagepp::image
